#include <windows.h>

// Use an unnamed event and a test-owned snapshot. Never open or overwrite a
// running MultiWM instance's named objects, or install hooks in other apps.
static bool testPublisherAlive = false;
static HANDLE WINAPI OpenTestAliveEvent(DWORD, BOOL, LPCWSTR) {
  return testPublisherAlive ? CreateEventW(nullptr, TRUE, FALSE, nullptr) : nullptr;
}
static STARTUPINFOW testStartup{sizeof(testStartup)};
static void WINAPI ReadTestStartupInfo(LPSTARTUPINFOW startup) { *startup = testStartup; }
#include <dwmapi.h>
// A cloak only the shell can set, as on a window of another virtual desktop.
static DWORD testCloak = 0;
static bool testNoFrame = false;  // DWM has no frame for the window yet.
static HRESULT WINAPI ReadTestWindowAttribute(HWND hwnd, DWORD attribute, PVOID value, DWORD size) {
  if (attribute == DWMWA_EXTENDED_FRAME_BOUNDS && testNoFrame) return E_FAIL;
  if (attribute != DWMWA_CLOAKED || !testCloak) return DwmGetWindowAttribute(hwnd, attribute, value, size);
  *static_cast<DWORD*>(value) = testCloak;
  return S_OK;
}
#define OpenEventW OpenTestAliveEvent
#define GetStartupInfoW ReadTestStartupInfo
#define DwmGetWindowAttribute ReadTestWindowAttribute
#include "../src/companion/multiwm-companion.cpp"
#undef OpenEventW
#undef GetStartupInfoW
#undef DwmGetWindowAttribute
#include <cstdio>

struct PositionCall {
  HWND hwnd;
  HWND after;
  int x, y, width, height;
  UINT flags;
};
// A rule that matches windows of `hwnd`'s class.
static CompanionAbi::SnapshotRule ClassRule(WindowRuleTreatment treatment, HWND hwnd) {
  wchar_t className[256]{};
  GetClassNameW(hwnd, className, ARRAYSIZE(className));
  CompanionAbi::SnapshotRule rule;
  rule.treatment = treatment;
  rule.matchGroups.emplace_back();
  rule.matchGroups.back().windowClass.values = {className};
  return rule;
}

static std::vector<PositionCall> positionCalls;
static std::vector<WINDOWPLACEMENT> placementCalls;
static std::vector<PositionCall> deferredCalls;
static std::vector<int> showCommands;
static std::vector<int> asyncCommands;
static HDWP receivedBatch;
static HDWP returnedBatch;
static BOOL nativeResult = FALSE;
static const wchar_t* retitleDuringPosition = nullptr;
// How far the app itself shifts each move in its WM_WINDOWPOSCHANGING.
static int appShift = 0;

static struct {
  unsigned count;
  HWND hwnd;
  DWORD attribute;
  LPCVOID value;
  DWORD size;
} borderWrite;

static HRESULT WINAPI RecordBorderWrite(HWND hwnd, DWORD attribute, LPCVOID value, DWORD size) {
  borderWrite = {borderWrite.count + 1, hwnd, attribute, value, size};
  return E_FAIL;
}

// SetWindowPos as Windows runs it, up to the move itself: the window is told
// first, and may change the move.
static BOOL WINAPI RecordPosition(HWND hwnd, HWND after, int x, int y, int width, int height, UINT flags) {
  WINDOWPOS position{hwnd, after, x, y, width, height, flags};
  SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&position));
  positionCalls.push_back({hwnd, position.hwndInsertAfter, position.x, position.y, position.cx, position.cy,
                           position.flags});
  if (retitleDuringPosition) {
    const auto* title = std::exchange(retitleDuringPosition, nullptr);
    SendMessageW(hwnd, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title));
  }
  return nativeResult;
}
static BOOL WINAPI RecordPlacement(HWND, const WINDOWPLACEMENT* placement) {
  placementCalls.push_back(*placement);
  return nativeResult;
}

static HDWP WINAPI RecordDeferred(HDWP batch, HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
  receivedBatch = batch;
  deferredCalls.push_back({hwnd, after, x, y, cx, cy, flags});
  return returnedBatch;
}

static BOOL WINAPI RecordShow(HWND, int command) {
  showCommands.push_back(command);
  return nativeResult;
}

static BOOL WINAPI RecordAsync(HWND, int command) {
  asyncCommands.push_back(command);
  return nativeResult;
}

struct WindowLimits {
  POINT minimum{100, 100};
  POINT maximum{2000, 2000};
  int probes = 0;
  bool destroyDuringProbe = false;
  const wchar_t* retitleDuringProbe = nullptr;
};

static LRESULT CALLBACK TestWindowProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCCREATE) {
    const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lparam);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
  }
  auto* limits = reinterpret_cast<WindowLimits*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  // Kept from DefWindowProc, as Firefox does.
  if (message == WM_WINDOWPOSCHANGING) {
    reinterpret_cast<WINDOWPOS*>(lparam)->x += appShift;
    return 0;
  }
  if (message == WM_GETMINMAXINFO && limits) {
    ++limits->probes;
    auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
    info->ptMinTrackSize = limits->minimum;
    info->ptMaxTrackSize = limits->maximum;
    if (limits->retitleDuringProbe) {
      const auto* title = std::exchange(limits->retitleDuringProbe, nullptr);
      SendMessageW(hwnd, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title));
    }
    if (limits->destroyDuringProbe) DestroyWindow(hwnd);
    return 0;
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

int main() {
  int checks = 0;
  auto check = [&](bool passed, const char* description) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", description); std::exit(1); }
    ++checks;
  };
  Companion::PhysicalCoordinatesScope physical;
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = TestWindowProcedure;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = L"MultiWMCompanionTest";
  check(RegisterClassW(&windowClass) != 0, "register test class");
  WindowLimits limits;
  const HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"Companion test", WS_OVERLAPPEDWINDOW,
                                    100, 100, 800, 600, nullptr, nullptr, windowClass.hInstance, &limits);
  check(hwnd != nullptr, "create test-owned hidden window");
  {
    Companion::WindowFacts published;
    published.entry.treatment = CompanionAbi::WindowTreatment::Tiled;
    Companion::WindowFacts relearned = published;
    relearned.entry.floatingFrame = {1, 2, 3, 4};
    relearned.entry.floatingDpi = 96;
    relearned.entry.hasAppFrame = 1;
    check(relearned == published, "a held window's facts ignore the floating-arrival data MultiWM relearns");
    relearned.entry.leaseFrame = {1, 2, 3, 4};
    check(!(relearned == published), "a held window's facts still compare its lease");
  }
  {
    Companion::LoadMinimumSizeSettings();
    check(Companion::g_minimumSizeOptIn, "a missing list mode defaults to opt-in");
    auto minimumTrackSizeOverridden = [&] {
      MINMAXINFO reply{};
      SendMessageW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&reply));
      check(reply.ptMaxTrackSize.x == limits.maximum.x && reply.ptMaxTrackSize.y == limits.maximum.y,
            "minimum-size settings preserve the application's maximum");
      return reply.ptMinTrackSize.x == 1 && reply.ptMinTrackSize.y == 1;
    };
    auto attach = [&] { Companion::AttachWindowGuard(hwnd); };
    attach();
    check(!minimumTrackSizeOverridden(), "the default empty opt-in list disables the override");
    Companion::DetachWindowGuards();
    Companion::g_minimumSizeOptIn = false;
    attach();
    check(minimumTrackSizeOverridden(), "an empty opt-out list overrides every eligible window");
    Companion::DetachWindowGuards();

    Companion::g_minimumSizeOptIn = true;
    auto& match = Companion::g_minimumSizeMatches.emplace_back();
    std::wstring process = Companion::CurrentProcessName(hwnd);
    if (process.ends_with(L".exe")) process.resize(process.size() - 4);
    match.process.values = {process};
    match.windowClass.values = {L"different-class"};
    attach();
    check(!minimumTrackSizeOverridden(), "opt-in keeps the minimum when the class does not match");
    Companion::DetachWindowGuards();
    match.windowClass.values = {L"multiwmcompaniontest"};
    attach();
    check(minimumTrackSizeOverridden(), "opt-in matches the executable stem and ignores class case");
    // Windows clamps the app's own resize of a captioned window to the system
    // minimum whatever it replies, so the companion predicts that. MultiWM's
    // own placements skip the clamp and take the 1×1 reply as it is.
    const UINT testDpi = GetDpiForWindow(hwnd);
    const auto frame = Companion::QueryFrameLimits(hwnd, testDpi, {});
    const auto systemMinimum = SharedGeometry::DefaultTrackingLimits(testDpi).minimum;
    check(frame && frame->minWidth == systemMinimum.x && frame->minHeight == systemMinimum.y,
          "the companion predicts the system minimum the app's own resize is clamped to");
    Companion::DetachWindowGuards();
    check(!minimumTrackSizeOverridden(), "detaching restores the native reply");

    Companion::g_minimumSizeOptIn = false;
    match.windowClass.values.clear();
    attach();
    check(!minimumTrackSizeOverridden(), "opt-out keeps the minimum for an app-wide match");
    Companion::DetachWindowGuards();
    match.windowClass.values = {L"different-class"};
    attach();
    check(minimumTrackSizeOverridden(), "opt-out removes the minimum for a nonmatching window");
    Companion::DetachWindowGuards();
    Companion::g_minimumSizeMatches.clear();
    Companion::g_minimumSizeOptIn = true;
  }
  limits.probes = 0;
  check(Companion::AttachWindowGuard(hwnd), "the guard goes on a resizable top-level window");
  Companion::g_unhookedSetWindowPos = RecordPosition;
  // The companion's own moves use the public SetWindowPos; record them the same way.
  Companion::g_setWindowPosForOwnMoves = RecordPosition;
  Companion::g_unhookedSetWindowPlacement = RecordPlacement;
  Companion::g_unhookedDeferWindowPos = RecordDeferred;
  Companion::g_unhookedShowWindow = RecordShow;
  Companion::g_unhookedShowWindowAsync = RecordAsync;

  auto section = std::make_unique<CompanionAbi::SnapshotSection>();
  section->magic = CompanionAbi::kMagic;
  section->abiMajor = CompanionAbi::kAbiMajor;
  auto& body = section->body;
  body.desktopId = GUID{0xC001};
  constexpr uint32_t completeFlags = CompanionAbi::kFlagRunning | CompanionAbi::kFlagAutomaticMode |
                                      CompanionAbi::kFlagRulesComplete | CompanionAbi::kFlagTrackedComplete;
  body.flags = completeFlags;
  body.workspaceCount = 1;
  auto& workspace = body.workspaces[0];
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  check(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitorInfo) != FALSE,
        "read test window's monitor");
  workspace.monitorRect = monitorInfo.rcMonitor;
  workspace.workArea = monitorInfo.rcWork;
  workspace.dpi = GetDpiForWindow(hwnd);
  workspace.hasTiledFrame = 1;
  // A slot in the work area's top-left corner: a window that must grow keeps
  // that corner (it is on the boundary), one that is capped is centred.
  workspace.tiledFrame = {monitorInfo.rcWork.left, monitorInfo.rcWork.top,
                           monitorInfo.rcWork.left + 500, monitorInfo.rcWork.top + 400};
  Companion::g_reader.view = section.get();
  Companion::g_reader.body = std::make_unique<CompanionAbi::SnapshotBody>();
  constexpr UINT showFlags = SWP_SHOWWINDOW | SWP_NOZORDER | SWP_NOACTIVATE;

  {
    Companion::g_unhookedDwmSetWindowAttribute = RecordBorderWrite;
    section->writerPid = GetCurrentProcessId() + 1;
    constexpr uint32_t borderFlags = CompanionAbi::kFlagRunning | CompanionAbi::kFlagBorderColors;
    body.flags = borderFlags;  // Border protection applies in Manual mode too.
    const COLORREF color = RGB(1, 2, 3);
    auto passesThrough = [&](DWORD attribute) {
      const unsigned previousCalls = borderWrite.count;
      return Companion::DwmSetWindowAttributeHook(hwnd, attribute, &color, sizeof(color)) == E_FAIL &&
             borderWrite.count == previousCalls + 1 && borderWrite.hwnd == hwnd && borderWrite.attribute == attribute &&
             borderWrite.value == &color && borderWrite.size == sizeof(color);
    };
    check(passesThrough(DWMWA_BORDER_COLOR), "border writes pass through without a live writer");
    testPublisherAlive = true;
    check(passesThrough(DWMWA_CAPTION_COLOR), "other DWM attributes pass through with border colors on");

    const unsigned callsBeforeBlockedWrites = borderWrite.count;
    check(Companion::DwmSetWindowAttributeHook(hwnd, DWMWA_BORDER_COLOR, &color, sizeof(color)) == S_OK &&
              borderWrite.count == callsBeforeBlockedWrites,
          "the hook reports success without applying the app's border color");
    const HWND popup = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_POPUP, 0, 0, 200, 100,
                                      nullptr, nullptr, windowClass.hInstance, nullptr);
    const unsigned callsBeforePopup = borderWrite.count;
    check(popup && Companion::DwmSetWindowAttributeHook(popup, DWMWA_BORDER_COLOR, &color, sizeof(color)) == E_FAIL &&
              borderWrite.count == callsBeforePopup + 1 && borderWrite.hwnd == popup,
          "a bare popup, whose border MultiWM doesn't color, keeps its own border write");
    DestroyWindow(popup);

    // Writer changes invalidate the reader's cached copy even at the same generation.
    section->writerPid = GetCurrentProcessId();
    check(passesThrough(DWMWA_BORDER_COLOR), "the snapshot writer can set its own border color");
    section->writerPid = GetCurrentProcessId() + 1;
    body.flags = CompanionAbi::kFlagBorderColors;
    ++body.generation;
    check(passesThrough(DWMWA_BORDER_COLOR), "border writes pass through when MultiWM is stopped");
    body.flags = CompanionAbi::kFlagRunning;
    ++body.generation;
    check(passesThrough(DWMWA_BORDER_COLOR), "border writes pass through when colors are off");
    body.flags = completeFlags;
    ++body.generation;
    testPublisherAlive = false;
  }

  // With no live publisher, an original failure and every argument survive.
  check(!Companion::SetWindowPosHook(hwnd, HWND_TOPMOST, 210, 220, 710, 510, showFlags),
        "no hint preserves SetWindowPos failure");
  check(positionCalls.size() == 1 && positionCalls[0].x == 210 && positionCalls[0].y == 220 &&
            positionCalls[0].width == 710 && positionCalls[0].height == 510 &&
            positionCalls[0].after == HWND_TOPMOST && positionCalls[0].flags == showFlags,
        "no hint preserves a single positioning call and all arguments");
  check(limits.probes == 0, "no hint does not execute an extra minimum-size query");
  WINDOWPLACEMENT placement{sizeof(placement)};
  placement.flags = WPF_SETMINPOSITION;
  placement.showCmd = SW_SHOWNORMAL;
  placement.ptMinPosition = {20, 30};
  placement.ptMaxPosition = {40, 50};
  placement.rcNormalPosition = {210, 220, 920, 730};
  const WINDOWPLACEMENT original = placement;
  check(!Companion::SetWindowPlacementHook(hwnd, &placement), "no hint preserves placement failure");
  check(placementCalls.size() == 1 && std::memcmp(&placementCalls[0], &original, sizeof(original)) == 0,
        "no hint passes through the original placement, including show command");

  testPublisherAlive = true;
  // Known, Manual-mode and rule-excluded windows also pass through untouched.
  for (int policy = 0; policy < 3; ++policy) {
    body.flags = policy == 0 ? completeFlags & ~CompanionAbi::kFlagAutomaticMode : completeFlags;
    body.trackedCount = policy == 1 ? 1 : 0;
    body.trackedWindows[0] = {.hwnd = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd))};
    std::vector<CompanionAbi::SnapshotRule> rules;
    if (policy == 2) rules.push_back(ClassRule(WindowRuleTreatment::Exclude, hwnd));
    bool complete = false;
    body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
    // Each fixture change is a new publish, as MultiWM's would be; the reader
    // reuses its copy while the generation is unchanged.
    ++body.generation;
    positionCalls.clear();
    Companion::EndHold(hwnd);
    Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
    check(positionCalls.size() == 1 && positionCalls[0].x == 210 && positionCalls[0].width == 710 &&
              positionCalls[0].flags == showFlags && limits.probes == 0,
          "ineligible windows keep the app's geometry and flags");
  }
  body.flags = completeFlags;
  body.trackedCount = 0;
  body.rulesBytes = 0;
  ++body.generation;

  // Restoring a hidden, unknown window is an eligible show. Startup defaults
  // are classified without changing the command passed to the original API.
  for (int command : {SW_SHOWNORMAL, SW_RESTORE, SW_SHOWDEFAULT}) {
    positionCalls.clear();
    showCommands.clear();
    check(!Companion::ShowWindowHook(hwnd, command), "show preserves the original return value");
    check(positionCalls.size() == 1 && showCommands == std::vector<int>{command},
          "restored show receives one hint and retains its original command");
  }
  testStartup.dwFlags = STARTF_USESHOWWINDOW;
  for (WORD command : {static_cast<WORD>(SW_SHOWMINIMIZED), static_cast<WORD>(SW_SHOWMAXIMIZED),
                       static_cast<WORD>(SW_HIDE)}) {
    testStartup.wShowWindow = command;
    positionCalls.clear();
    showCommands.clear();
    Companion::ShowWindowHook(hwnd, SW_SHOWDEFAULT);
    check(positionCalls.empty() && showCommands == std::vector<int>{SW_SHOWDEFAULT},
          "non-restored startup default is passed through without a hint");
  }
  testStartup.wShowWindow = SW_SHOWNORMAL;
  positionCalls.clear();
  showCommands.clear();
  Companion::ShowWindowHook(hwnd, SW_SHOWDEFAULT);
  check(positionCalls.size() == 1 && showCommands == std::vector<int>{SW_SHOWDEFAULT},
        "restored startup default receives a hint");
  testStartup.dwFlags = 0;
  positionCalls.clear();
  asyncCommands.clear();
  check(!Companion::ShowWindowAsyncHook(hwnd, SW_RESTORE), "async show retains the original return value");
  check(positionCalls.size() == 1 && asyncCommands == std::vector<int>{SW_RESTORE},
        "owning-thread async show receives one hint");

  // A queued request from another thread must not synchronously move or probe
  // the owner's window. The owner waits instead of processing sent messages.
  positionCalls.clear();
  asyncCommands.clear();
  limits.probes = 0;
  HANDLE caller = CreateThread(nullptr, 0, [](void* parameter) -> DWORD {
    Companion::ShowWindowAsyncHook(static_cast<HWND>(parameter), SW_RESTORE);
    return 0;
  }, hwnd, 0, nullptr);
  check(caller && WaitForSingleObject(caller, 2000) == WAIT_OBJECT_0, "cross-thread async show remains nonblocking");
  CloseHandle(caller);
  check(positionCalls.empty() && limits.probes == 0 && asyncCommands == std::vector<int>{SW_RESTORE},
        "cross-thread async show passes through without placement or probing");

  // Explorer's virtual-desktop switchers get no hint and no size probe, whether
  // told by the window's class or by the class a visible creation names.
  for (const wchar_t* switcherClass : Companion::kDesktopSwitcherClasses) {
    WNDCLASSW switcherWindowClass = windowClass;
    switcherWindowClass.lpszClassName = switcherClass;
    check(RegisterClassW(&switcherWindowClass) != 0, "register a desktop switcher class");
    WindowLimits switcherLimits;
    const HWND switcher = CreateWindowExW(0, switcherClass, L"", WS_OVERLAPPEDWINDOW, 100, 100, 800, 600, nullptr,
                                          nullptr, windowClass.hInstance, &switcherLimits);
    check(switcher != nullptr, "create a hidden desktop switcher");
    switcherLimits.probes = 0;
    positionCalls.clear();
    showCommands.clear();
    Companion::ShowWindowHook(switcher, SW_SHOWNORMAL);
    Companion::SetWindowPosHook(switcher, nullptr, 210, 220, 710, 510, showFlags);
    check(positionCalls.size() == 1 && positionCalls[0].x == 210 && positionCalls[0].width == 710 &&
              showCommands == std::vector<int>{SW_SHOWNORMAL} && switcherLimits.probes == 0,
          "a desktop switcher's show passes through without placement or probing");
    DestroyWindow(switcher);
    UnregisterClassW(switcherClass, windowClass.hInstance);
    // The class argument alone decides, so an otherwise eligible window is left alone.
    positionCalls.clear();
    limits.probes = 0;
    Companion::FollowCreation(hwnd, WS_OVERLAPPEDWINDOW | WS_VISIBLE, nullptr, switcherClass);
    check(positionCalls.empty() && limits.probes == 0, "a visible creation naming a switcher class is passed over");
  }
  positionCalls.clear();
  Companion::FollowCreation(hwnd, WS_OVERLAPPEDWINDOW | WS_VISIBLE, nullptr, windowClass.lpszClassName);
  check(positionCalls.size() == 1, "a visible creation of another class is still placed");

  RECT current{}, currentFrame{};
  GetWindowRect(hwnd, &current);
  if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &currentFrame, sizeof(currentFrame))) ||
      currentFrame.right <= currentFrame.left || currentFrame.bottom <= currentFrame.top) currentFrame = current;
  const RECT testMargins{currentFrame.left - current.left, currentFrame.top - current.top,
                         current.right - currentFrame.right, current.bottom - currentFrame.bottom};
  {
    const RECT savedTile = workspace.tiledFrame;
    const BOOL savedResult = nativeResult;
    nativeResult = TRUE;
    workspace.tiledFrame = currentFrame;
    ++body.generation;
    positionCalls.clear();
    showCommands.clear();
    Companion::ShowWindowHook(hwnd, SW_SHOWNOACTIVATE);
    check(positionCalls.empty() && showCommands == std::vector<int>{SW_SHOWNOACTIVATE},
          "a window already in its tile shows without a companion positioning call");
    check(Companion::FindHold(hwnd) && EqualRect(&Companion::FindHold(hwnd)->windowRect, &current),
          "an already tiled window is still held at its exact frame");
    Companion::EndHold(hwnd);

    OffsetRect(&workspace.tiledFrame, 40, 30);
    ++body.generation;
    Companion::ShowWindowHook(hwnd, SW_SHOWNOACTIVATE);
    RECT movedFrame = current;
    OffsetRect(&movedFrame, 40, 30);
    check(positionCalls.size() == 1 && positionCalls[0].x == movedFrame.left &&
              positionCalls[0].y == movedFrame.top && (positionCalls[0].flags & SWP_NOSIZE),
          "moving to a tile of the same size uses a move-only positioning call");
    check(Companion::FindHold(hwnd) && EqualRect(&Companion::FindHold(hwnd)->windowRect, &movedFrame),
          "a move-only placement is still held at its exact frame");
    Companion::EndHold(hwnd);

    workspace.tiledFrame.right += 20;
    ++body.generation;
    positionCalls.clear();
    Companion::ShowWindowHook(hwnd, SW_SHOWNOACTIVATE);
    check(positionCalls.size() == 1 && !(positionCalls[0].flags & SWP_NOSIZE) &&
              positionCalls[0].width == Companion::Width(current) + 20,
          "a tile with a different size still resizes the window");
    Companion::EndHold(hwnd);
    workspace.tiledFrame = savedTile;
    nativeResult = savedResult;
    ++body.generation;
  }

  // A real hint rewrites the original call. A minimum grows the window from the
  // slot's corner on the work-area boundary; a maximum centres it in the slot,
  // as MultiWM's planner will. The app's other arguments and flags survive.
  const LONG hintedLeft = workspace.tiledFrame.left - testMargins.left;
  const LONG hintedTop = workspace.tiledFrame.top - testMargins.top;
  for (bool enforceMinimum : {true, false}) {
    limits.minimum = enforceMinimum ? POINT{700, 600} : POINT{100, 100};
    limits.maximum = enforceMinimum ? POINT{2000, 2000} : POINT{400, 300};
    positionCalls.clear();
    Companion::EndHold(hwnd);
    check(!Companion::SetWindowPosHook(hwnd, HWND_TOPMOST, 210, 220, 710, 510, showFlags | SWP_NOSIZE),
          "hint preserves the original native failure");
    check(positionCalls.size() == 1, "hint makes exactly one native positioning call");
    const auto& call = positionCalls[0];
    // Capped: the visible frame (window size minus borders) is centred in the 500x400 slot.
    const LONG cappedFrameWidth = 400 - testMargins.left - testMargins.right;
    const LONG cappedFrameHeight = 300 - testMargins.top - testMargins.bottom;
    const LONG expectedX = enforceMinimum ? hintedLeft : hintedLeft + (500 - cappedFrameWidth) / 2;
    const LONG expectedY = enforceMinimum ? hintedTop : hintedTop + (400 - cappedFrameHeight) / 2;
    check(call.x == expectedX && call.y == expectedY &&
              call.width == (enforceMinimum ? 700 : 400) && call.height == (enforceMinimum ? 600 : 300) &&
              call.after == HWND_TOPMOST && call.flags == showFlags,
          "hint applies size limits as MultiWM will, in one native call");
  }

  // A Make master rule promotes the new window before it is first placed: it
  // goes to the master tile MultiWM published, and gets no hint without one.
  {
    std::vector<CompanionAbi::SnapshotRule> rules{ClassRule(WindowRuleTreatment::MakeMaster, hwnd)};
    bool complete = false;
    body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
    check(complete, "encode the Make master rule");
    limits.minimum = {100, 100};
    limits.maximum = {2000, 2000};
    workspace.masterFrame = workspace.tiledFrame;
    OffsetRect(&workspace.masterFrame, 40, 30);
    for (const bool published : {true, false}) {
      workspace.hasMasterFrame = published ? 1 : 0;
      ++body.generation;
      positionCalls.clear();
      Companion::EndHold(hwnd);
      Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
      const RECT& master = workspace.masterFrame;
      check(positionCalls.size() == 1 &&
                (published ? positionCalls[0].x == master.left - testMargins.left &&
                                 positionCalls[0].y == master.top - testMargins.top &&
                                 positionCalls[0].width == Companion::Width(master) + testMargins.left + testMargins.right
                           : positionCalls[0].x == 210 && positionCalls[0].width == 710),
            "a Make master rule places a new window in the published master tile, only when there is one");
    }
    workspace.hasMasterFrame = 0;
    body.rulesBytes = 0;
    ++body.generation;
  }

  // Overflow floats: a window MultiWM won't tile goes where overflow centres it
  // (the published floating frame), only while overflow centres rather than routes.
  {
    using Companion::Width;
    using Companion::Height;
    const RECT& work = monitorInfo.rcWork;
    // MultiWM publishes the default floating size centred in the work area.
    const RECT floatFrame = SharedGeometry::CenteredClampedIn(work, 600, 400);
    workspace.floatingFrame = floatFrame;
    workspace.hasFloatingFrame = 1;
    limits.minimum = {100, 100};
    limits.maximum = {2000, 2000};
    // A hinted window is centred in the work area at its fitted size and kept
    // inside it (SharedGeometry::FitFloatingPlacementToLimits).
    auto hinted = [&](const char* description, bool expectHint, LONG expectedWidth, LONG expectedHeight) {
      ++body.generation;
      positionCalls.clear();
      Companion::EndHold(hwnd);
      Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
      check(positionCalls.size() == 1, description);
      const auto& call = positionCalls[0];
      if (expectHint) {
        const RECT visible = SharedGeometry::MoveInsideArea(
            SharedGeometry::CenteredIn(work, expectedWidth - testMargins.left - testMargins.right,
                                       expectedHeight - testMargins.top - testMargins.bottom),
            work);
        check(call.x == visible.left - testMargins.left && call.y == visible.top - testMargins.top &&
                  call.width == expectedWidth && call.height == expectedHeight && call.flags == showFlags,
              description);
      } else {
        check(call.x == 210 && call.y == 220 && call.width == 710 && call.height == 510, description);
      }
    };
    const LONG floatWidth = Width(floatFrame) + testMargins.left + testMargins.right;
    const LONG floatHeight = Height(floatFrame) + testMargins.top + testMargins.bottom;

    // The window limit is reached (or no slot fits a minimal window).
    workspace.hasTiledFrame = 0;
    workspace.newWindowFloats = 1;
    body.flags = completeFlags | CompanionAbi::kFlagOverflowCentersFloat;
    hinted("an overflow float goes to the centred floating frame", true, floatWidth, floatHeight);
    body.flags = completeFlags;
    hinted("overflow that routes the window gives no hint", false, 0, 0);
    workspace.newWindowFloats = 0;
    body.flags = completeFlags | CompanionAbi::kFlagOverflowCentersFloat;
    hinted("no slot and no predicted float gives no hint", false, 0, 0);

    // A minimum wider than the work area: MultiWM floats the window, centred at
    // its minimum height and starting at the work area's left edge.
    workspace.hasTiledFrame = 1;
    limits.minimum = {Width(work) + 200, 600};
    hinted("a minimum wider than the work area is floated, centred, from the left edge", true, Width(work) + 200,
           std::max<LONG>(600, floatHeight));
    body.flags = completeFlags;
    hinted("a minimum wider than the work area gives no hint while overflow routes", false, 0, 0);

    body.bspWorkspaces = 1;
    hinted("BSP, like the other layouts, gives no hint for a window larger than the work area while overflow routes",
           false, 0, 0);
    limits.minimum = {700, 600};
    hinted("BSP defers a too-small tile to the full layout planner", false, 0, 0);
    workspace.hasTiledFrame = 0;
    workspace.newWindowFloats = 1;
    hinted("a BSP window that goes to overflow gets no hint while overflow routes", false, 0, 0);
    body.flags = completeFlags | CompanionAbi::kFlagOverflowCentersFloat;
    limits.minimum = {100, 100};
    hinted("a BSP overflow float centres the window when overflow doesn't route", true, floatWidth, floatHeight);
    body.flags = completeFlags;
    body.bspWorkspaces = 0;
    workspace.hasTiledFrame = 1;
    workspace.newWindowFloats = 0;

    // BSP arrival tiles: the window takes the first of MultiWM's tries whose
    // published splits fit its minimum, at the rectangle MultiWM's planner
    // gives it, and floats when none does.
    body.bspWorkspaces = 1;
    limits.maximum = {100000, 100000};
    CompanionAbi::BspArrivalTiles& arrivals = body.bspArrivals[0];
    arrivals = {};
    arrivals.othersSettled = 1;
    // The right half, the bottom half, then the whole work area.
    auto halfSplit = [](bool alongX, bool adaptive) {
      return SharedSplits::BspPathSplit{0.5, 1, 1, static_cast<uint8_t>(alongX), 0, static_cast<uint8_t>(adaptive), 0, 0};
    };
    arrivals.count = 3;
    arrivals.tiles[0].pathLength = 1;
    arrivals.tiles[0].path[0] = halfSplit(true, false);
    arrivals.tiles[1].pathLength = 1;
    arrivals.tiles[1].path[0] = halfSplit(false, false);
    arrivals.tiles[2].pathLength = 0;
    const LONG halfWidth = SharedSplits::SplitLeadingSpan(Width(work), 0.5);
    const LONG halfHeight = SharedSplits::SplitLeadingSpan(Height(work), 0.5);
    const RECT rightHalf{work.left + halfWidth, work.top, work.right, work.bottom};
    const RECT bottomHalf{work.left, work.top + halfHeight, work.right, work.bottom};
    const LONG marginsWidth = testMargins.left + testMargins.right;
    const LONG marginsHeight = testMargins.top + testMargins.bottom;
    auto tiledAt = [&](const char* description, const RECT& tile) {
      ++body.generation;
      positionCalls.clear();
      Companion::EndHold(hwnd);
      Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
      check(positionCalls.size() == 1 && positionCalls[0].x == tile.left - testMargins.left &&
                positionCalls[0].y == tile.top - testMargins.top &&
                positionCalls[0].width == Width(tile) + testMargins.left + testMargins.right &&
                positionCalls[0].height == Height(tile) + testMargins.top + testMargins.bottom,
            description);
    };
    const LONG wide = Width(work) * 3 / 4;
    const LONG tall = Height(work) * 3 / 4;
    limits.minimum = {300, 200};
    tiledAt("a BSP arrival that fits takes the tile MultiWM splits first", rightHalf);
    limits.minimum = {wide, 200};
    tiledAt("too wide for the first tile, it takes the turned split", bottomHalf);
    limits.minimum = {wide, tall};
    tiledAt("too tall for that too, it takes the next tile", work);
    limits.minimum = {Width(work) + 200, 500};
    hinted("a BSP arrival no tile fits gets no hint while overflow routes", false, 0, 0);
    body.flags = completeFlags | CompanionAbi::kFlagOverflowCentersFloat;
    hinted("a BSP arrival no tile fits is centred when overflow floats it", true, Width(work) + 200,
           std::max<LONG>(500, floatHeight));
    body.flags = completeFlags;
    arrivals.truncated = 1;
    limits.minimum = {wide, tall};
    tiledAt("a truncated list still places a window that fits a published tile", work);
    limits.minimum = {Width(work) + 200, 500};
    body.flags = completeFlags | CompanionAbi::kFlagOverflowCentersFloat;
    hinted("one that fits none of a truncated list gets no hint", false, 0, 0);
    body.flags = completeFlags;
    arrivals.truncated = 0;
    arrivals.othersSettled = 0;
    limits.minimum = {wide, 200};
    hinted("while another arrival settles, only the first tile is certain", false, 0, 0);
    arrivals.othersSettled = 1;
    // An adaptive split moves just far enough, as MultiWM's planner moves it.
    arrivals.tiles[0].path[0] = halfSplit(true, true);
    arrivals.adaptiveDeviation = 0.4;
    const LONG grown = Width(work) / 2 + 100;
    limits.minimum = {grown + marginsWidth, 200};
    tiledAt("an adaptive divider gives the window exactly its minimum width",
            RECT{work.right - grown, work.top, work.right, work.bottom});
    limits.minimum = {300, marginsHeight + Height(work) / 4};
    limits.maximum = {400, 100000};
    tiledAt("a capped window is centred in its tile",
            RECT{rightHalf.left + (Width(rightHalf) - (400 - marginsWidth)) / 2, work.top,
                 rightHalf.left + (Width(rightHalf) - (400 - marginsWidth)) / 2 + 400 - marginsWidth, work.bottom});
    limits.maximum = {2000, 2000};
    arrivals = {};
    body.bspWorkspaces = 0;

    limits.minimum = {100, 100};
    workspace.hasFloatingFrame = 0;
    workspace.floatingFrame = {};
    ++body.generation;
  }

  // Rule-floated windows are centred at their own size (RuleFloatedCenter),
  // unless a rule's Floating Size names another size.
  {
    using Companion::Width;
    using Companion::Height;
    const RECT& work = monitorInfo.rcWork;
    auto rules = std::make_shared<std::vector<CompanionAbi::SnapshotRule>>(
        1, ClassRule(WindowRuleTreatment::AlwaysFloating, hwnd));
    Companion::HintInputs inputs;
    inputs.flags = completeFlags;
    inputs.workspace = workspace;
    inputs.rules = rules;
    const RECT frame{work.left + 10, work.top + 10, work.left + 410, work.top + 310};
    auto predict = [&](Companion::TargetKind* kind) {
      std::optional<SharedGeometry::FloatingPlacement> floating;
      const char* reason = nullptr;
      return Companion::PredictFrame(hwnd, frame, inputs, kind, &floating, &reason);
    };
    const POINT workCenter = SharedGeometry::RectCenter(work);
    Companion::TargetKind kind{};
    auto predicted = predict(&kind);
    check(predicted && kind == Companion::TargetKind::KeepSize && Width(*predicted) == 400 &&
              Height(*predicted) == 300 && SharedGeometry::RectCenter(*predicted).x == workCenter.x,
          "a rule-floated window is centred at its own size");

    CompanionAbi::SnapshotRule sizeRule = ClassRule(WindowRuleTreatment::FloatingPlacementOverride, hwnd);
    sizeRule.preserveFloatingSize = false;
    sizeRule.floatingSizeDip = {489, 384};
    rules->push_back(sizeRule);
    predicted = predict(&kind);
    const RECT expected = SharedGeometry::ClampToArea(
        SharedGeometry::CenteredIn(work, SharedGeometry::ScaleDip(489, workspace.dpi),
                                   SharedGeometry::ScaleDip(384, workspace.dpi)),
        work);
    check(predicted && kind == Companion::TargetKind::Float && EqualRect(&*predicted, &expected),
          "a Floating Size sizes a rule-floated window");

    rules->back().preserveFloatingSize = true;
    predicted = predict(&kind);
    check(predicted && kind == Companion::TargetKind::KeepSize && Width(*predicted) == 400,
          "a Floating Size of \"App\" keeps a rule-floated window's own size");

    rules->back().preserveFloatingSize = false;
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~WS_SIZEBOX);
    predicted = predict(&kind);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    check(predicted && kind == Companion::TargetKind::KeepSize && Width(*predicted) == 400,
          "a window that can't resize keeps its size despite a size rule");

    // A Float on focus can run as MultiWM admits a window that came to the
    // front first, so a window it matches gets no hint.
    CompanionAbi::SnapshotRule focusFloat = ClassRule(WindowRuleTreatment::DefaultToFloating, hwnd);
    focusFloat.events = kRuleOnFocus;
    *rules = {focusFloat};
    Companion::NoHint noHint{};
    std::optional<SharedGeometry::FloatingPlacement> floating;
    const char* reason = nullptr;
    check(!Companion::PredictFrame(hwnd, frame, inputs, &kind, &floating, &reason, &noHint) &&
              noHint == Companion::NoHint::Undecided,
          "a focus rule that may float the window leaves it undecided");
  }

  // Holding: after the companion places a window at its show, the app's own
  // moves are held at that frame until MultiWM takes the window over (its
  // snapshot entry changes, or its own SWP_NOSENDCHANGING placement arrives).
  // These run with holdMs zero; the hold after the takeover is checked last.
  // UWP launches reuse a spare ApplicationFrameWindow shown, cloaked, long
  // before; the launch sets its empty title, which places and holds it.
  {
    WNDCLASSW frameClass = windowClass;
    frameClass.lpszClassName = L"ApplicationFrameWindow";
    check(RegisterClassW(&frameClass) != 0, "register a UWP frame class");
    auto makeFrame = [&](const wchar_t* title) {
      const HWND frame = CreateWindowExW(0, frameClass.lpszClassName, title, WS_OVERLAPPEDWINDOW, 100, 100, 800,
                                         600, nullptr, nullptr, frameClass.hInstance, &limits);
      BOOL cloak = TRUE;
      check(frame && SUCCEEDED(DwmSetWindowAttribute(frame, DWMWA_CLOAK, &cloak, sizeof(cloak))),
            "create a cloaked UWP frame");
      ShowWindow(frame, SW_SHOWNOACTIVATE);
      check(IsWindowVisible(frame) && Companion::AttachWindowGuard(frame), "the spare frame is shown while cloaked");
      return frame;
    };
    const BOOL savedResult = nativeResult;
    nativeResult = TRUE;  // The companion's own placement succeeds, so the hold starts.
    constexpr UINT moveFlags = SWP_NOZORDER | SWP_NOACTIVATE;
    // The app's own move, as Windows announces it.
    auto appMove = [&](HWND window, UINT flags = moveFlags) {
      WINDOWPOS position{window, nullptr, 900, 900, 600, 500, flags};
      SendMessageW(window, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&position));
      return position;
    };
    auto unchanged = [](const WINDOWPOS& position) {
      return position.x == 900 && position.y == 900 && position.cx == 600 && position.cy == 500;
    };
    const RECT& slot = workspace.tiledFrame;
    auto heldAt = [&](const WINDOWPOS& position, const RECT& margins) {
      return position.x == slot.left - margins.left && position.y == slot.top - margins.top &&
             position.cx == Companion::Width(slot) + margins.left + margins.right &&
             position.cy == Companion::Height(slot) + margins.top + margins.bottom &&
             !(position.flags & (SWP_NOMOVE | SWP_NOSIZE));
    };

    const HWND spare = makeFrame(L"");
    RECT window{}, visible{};
    GetWindowRect(spare, &window);
    if (FAILED(DwmGetWindowAttribute(spare, DWMWA_EXTENDED_FRAME_BOUNDS, &visible, sizeof(visible)))) visible = window;
    const RECT margins{visible.left - window.left, visible.top - window.top, window.right - visible.right,
                       window.bottom - visible.bottom};
    ++body.generation;

    check(unchanged(appMove(spare)), "a spare frame no app has taken keeps its moves");
    positionCalls.clear();
    SendMessageW(spare, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"Microsoft Store"));
    check(positionCalls.size() == 1 && positionCalls[0].x == slot.left - margins.left &&
              positionCalls[0].y == slot.top - margins.top,
          "taking a spare frame places it at the current slot");
    check(heldAt(appMove(spare), margins), "ApplicationFrameHost's move to the saved position is held at the slot");
    WINDOWPOS zOrder{spare, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE};
    SendMessageW(spare, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&zOrder));
    check(zOrder.x == 0 && zOrder.cx == 0 && zOrder.flags == (SWP_NOMOVE | SWP_NOSIZE),
          "a z-order-only change is unchanged");
    positionCalls.clear();
    SendMessageW(spare, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"Microsoft Store - Home"));
    check(positionCalls.empty(), "later title changes don't place the frame");
    check(heldAt(appMove(spare), margins), "an unrelated republish keeps the frame held");
    ++body.generation;
    check(heldAt(appMove(spare), margins), "a new generation alone doesn't end the hold");

    // MultiWM takes the frame (it uncloaked and was admitted): its entry appears.
    body.trackedCount = 1;
    body.trackedWindows[0] = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(spare)), GetCurrentProcessId(),
                              GUID{1}, workspace.monitorRect, CompanionAbi::WindowTreatment::Tiled, {}, 0};
    ++body.generation;
    check(unchanged(appMove(spare)), "once MultiWM tracks the frame, its moves are its own again");
    check(unchanged(appMove(spare)), "the hold stays ended");
    body.trackedCount = 0;
    body.trackedWindows[0] = {};
    ++body.generation;
    DestroyWindow(spare);

    // Modern Winver: a spare frame shown on a Floating workspace gets the default
    // floating size, as no title rule can match it yet. A launch then titles it,
    // and a rule keeps the app's size: that is the size ApplicationFrameHost asks
    // for next, not the spare's. With Always Float, or a Floating Size of "App" alone.
    for (const bool alwaysFloat : {true, false}) {
      const auto savedWorkspace = workspace;
      const RECT& work = monitorInfo.rcWork;
      workspace.floatingLayout = 1;
      workspace.hasFloatingFrame = 1;
      workspace.floatingFrame = SharedGeometry::CenteredIn(work, 1000, 700);
      CompanionAbi::SnapshotRule appSize;
      appSize.treatment = WindowRuleTreatment::FloatingPlacementOverride;
      appSize.preserveFloatingSize = true;
      appSize.matchGroups.emplace_back();
      appSize.matchGroups.back().title.values = {L"Modern Winver"};
      std::vector<CompanionAbi::SnapshotRule> rules{appSize};
      if (alwaysFloat) {
        rules.push_back(appSize);
        rules.back().treatment = WindowRuleTreatment::AlwaysFloating;
      }
      bool complete = false;
      body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
      check(complete, "encode the app-size rules");
      ++body.generation;

      const HWND winver = CreateWindowExW(0, frameClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 100, 100, 800, 600,
                                          nullptr, nullptr, frameClass.hInstance, &limits);
      BOOL cloak = TRUE;
      check(winver && SUCCEEDED(DwmSetWindowAttribute(winver, DWMWA_CLOAK, &cloak, sizeof(cloak))),
            "create a cloaked spare frame");
      // The fixture records the companion's placement: make it land.
      positionCalls.clear();
      Companion::ShowWindowHook(winver, SW_SHOWNOACTIVATE);
      check(positionCalls.size() == 1 && !(positionCalls[0].flags & SWP_NOSIZE), "the spare gets the default size");
      SetWindowPos(winver, nullptr, positionCalls[0].x, positionCalls[0].y, positionCalls[0].width,
                   positionCalls[0].height, SWP_NOZORDER | SWP_NOACTIVATE);
      ShowWindow(winver, SW_SHOWNOACTIVATE);
      RECT spareRect{};
      GetWindowRect(winver, &spareRect);
      const RECT borders = SharedGeometry::FrameMargins(spareRect, Companion::FrameOf(winver, spareRect));
      SendMessageW(winver, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"Modern Winver"));
      check(Companion::FindHold(winver) && Companion::FindHold(winver)->appSize, "the launched frame is held at the app's size");

      auto centredAt = [&](const WINDOWPOS& position, int cx, int cy) {
        const RECT frame = SharedGeometry::RemoveFrameMargins(
            {position.x, position.y, position.x + position.cx, position.y + position.cy}, borders);
        const POINT center = SharedGeometry::RectCenter(frame);
        const POINT expected = SharedGeometry::RectCenter(workspace.workArea);
        return position.cx == cx && position.cy == cy && std::abs(center.x - expected.x) <= 1 &&
               std::abs(center.y - expected.y) <= 1 && !(position.flags & (SWP_NOMOVE | SWP_NOSIZE));
      };
      check(centredAt(appMove(winver), 600, 500), "the app's size passes, centred");
      const auto appFrame = AppFrame::Read(winver);
      check(appFrame && Companion::Width(appFrame->sample.frame) == 600 - borders.left - borders.right,
            "the intercepted resize publishes the app size for MultiWM");
      SetWindowPos(winver, nullptr, 0, 0, 500, 400, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      WINDOWPOS moveOnly{winver, nullptr, 5, 5, 0, 0, moveFlags | SWP_NOSIZE};
      SendMessageW(winver, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&moveOnly));
      const bool preservedNoSize = (moveOnly.flags & SWP_NOSIZE) != 0;
      moveOnly.flags &= ~SWP_NOSIZE;
      check(preservedNoSize && centredAt(moveOnly, 500, 400), "its later move alone keeps the live app size");

      // After MultiWM takes it, for as long as its lease runs, the same. The
      // call is steered as made and again as it arrives, before it lands.
      const RECT landed = Companion::FindHold(winver)->windowRect;
      SetWindowPos(winver, nullptr, landed.left, landed.top, Companion::Width(landed), Companion::Height(landed),
                   SWP_NOZORDER | SWP_NOACTIVATE);
      const auto savedHoldMs = body.holdMs;
      body.holdMs = 5000;
      body.trackedCount = 1;
      body.trackedWindows[0] = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(winver)), GetCurrentProcessId(),
                                GUID{1}, workspace.monitorRect, CompanionAbi::WindowTreatment::Floating, {}, 0,
                                GetTickCount64() + 5000, 1};
      ++body.generation;
      positionCalls.clear();
      Companion::SetWindowPosHook(winver, nullptr, 40, 40, 640, 520, moveFlags);
      check(positionCalls.size() == 1, "a late resize is one call");
      WINDOWPOS arriving{winver, nullptr, positionCalls[0].x, positionCalls[0].y, positionCalls[0].width,
                         positionCalls[0].height, positionCalls[0].flags};
      SendMessageW(winver, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&arriving));
      const RECT asked{40, 40, 680, 560};
      check(centredAt(arriving, 640, 520) && EqualRect(&Companion::FindHold(winver)->appRect, &asked),
            "a resize after MultiWM takes the window passes too, centred");
      // MultiWM grows the frame during its lease. A later app move or resize
      // must hold the grown frame, even though the companion predicted App.
      const RECT grownFrame{300, 200, 1100, 900};
      SetWindowPos(winver, nullptr, grownFrame.left, grownFrame.top, 800, 700, moveFlags | SWP_NOSENDCHANGING);
      WINDOWPOS grown{winver, nullptr, grownFrame.left, grownFrame.top, 800, 700, moveFlags | SWP_NOSENDCHANGING};
      SendMessageW(winver, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&grown));
      auto holdsGrown = [&](const WINDOWPOS& pos) {
        return pos.x == grownFrame.left && pos.y == grownFrame.top && pos.cx == 800 && pos.cy == 700;
      };
      // The native placement arrives before MultiWM publishes its new lease.
      check(holdsGrown(appMove(winver)), "an app resize right after Grow, before MultiWM publishes it, is held too");
      body.trackedWindows[0].holdAppSize = 0;
      ++body.generation;
      WINDOWPOS moveAfterGrow{winver, nullptr, 5, 5, 0, 0, moveFlags | SWP_NOSIZE};
      SendMessageW(winver, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&moveAfterGrow));
      check(holdsGrown(moveAfterGrow), "an app move after Grow keeps MultiWM's chosen size");
      check(holdsGrown(appMove(winver)), "an app resize after Grow keeps MultiWM's chosen size");

      // The opposite takeover also follows the published policy. The fixed
      // frame's center here is deliberately different from the work area's.
      body.trackedWindows[0].holdAppSize = 1;
      ++body.generation;
      const WINDOWPOS appSized = appMove(winver);
      check(appSized.x == 400 && appSized.y == 300 && appSized.cx == 600 && appSized.cy == 500,
            "MultiWM can give an app control of the size after a fixed companion hold");
      WINDOWPOS moved{winver, nullptr, 310, 210, 0, 0, moveFlags | SWP_NOSIZE | SWP_NOSENDCHANGING};
      SendMessageW(winver, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&moved));
      check(Companion::FindHold(winver)->appSize.has_value(), "a placement that only moves the window leaves its size to the app");
      body.holdMs = savedHoldMs;
      body.trackedCount = 0;
      body.trackedWindows[0] = {};
      body.rulesBytes = 0;
      workspace = savedWorkspace;
      ++body.generation;
      Companion::EndHold(winver);
      DestroyWindow(winver);
    }

    const HWND titled = makeFrame(L"Settings");
    positionCalls.clear();
    SendMessageW(titled, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"Settings - Display"));
    check(positionCalls.empty(), "a titled cloaked frame's title change doesn't place it");
    check(unchanged(appMove(titled)), "a titled cloaked frame keeps its moves");
    DestroyWindow(titled);

    // WeChat: shown into its tile, then moves itself to its pre-hide position.
    auto showPlaced = [&] {
      positionCalls.clear();
      showCommands.clear();
      Companion::ShowWindowHook(hwnd, SW_SHOWNORMAL);
      check(positionCalls.size() == 1, "a shown window is placed and held");
    };
    showPlaced();
    check(heldAt(appMove(hwnd), testMargins), "the app's own move after its show is held at the tile");
    // MultiWM's own placement arrives (SWP_NOSENDCHANGING): the hold ends.
    WINDOWPOS multiwm{hwnd, nullptr, 1, 2, 3, 4, SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&multiwm));
    check(unchanged(appMove(hwnd)), "after MultiWM's own placement, the app's moves are its own");
    showPlaced();
    check(unchanged(appMove(hwnd, moveFlags | Companion::kSwpStateChanged)), "a maximize or minimize ends the hold");
    check(unchanged(appMove(hwnd)), "the hold stays ended after a state change");
    showPlaced();
    WINDOWPOS hide{hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_HIDEWINDOW};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&hide));
    check(hide.x == 0 && hide.cx == 0 && unchanged(appMove(hwnd)), "hiding the window ends the hold");

    // WinUI can initially look resizable, then switch to a fixed-size overlay.
    showPlaced();
    const LONG_PTR resizeStyle = GetWindowLongPtrW(hwnd, GWL_STYLE);
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle & ~WS_SIZEBOX);
    const bool fixedSizeMovePassed = unchanged(appMove(hwnd));
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
    check(fixedSizeMovePassed && unchanged(appMove(hwnd)), "losing the resize border releases the app's moves");

    // PowerToys' WinUI overlays: fixed-size when shown, the resize border back
    // by the next move. The show's verdict releases the window for good and
    // returns it, still hidden, to the frame it had before the companion moved it.
    RECT ownFrame{};
    {
      Companion::PhysicalCoordinatesScope physical;
      GetWindowRect(hwnd, &ownFrame);
    }
    showPlaced();
    positionCalls.clear();
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle & ~WS_SIZEBOX);
    Companion::ShowWindowHook(hwnd, SW_SHOWNORMAL);
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
    check(positionCalls.size() == 1 && positionCalls[0].x == ownFrame.left && positionCalls[0].y == ownFrame.top &&
              positionCalls[0].width == SharedGeometry::Width(ownFrame) &&
              positionCalls[0].height == SharedGeometry::Height(ownFrame),
          "a show that finds the window fixed-size returns it to its own frame");
    check(unchanged(appMove(hwnd)), "after that, the app's moves are its own even with the border back");

    showPlaced();
    const RECT& monitor = monitorInfo.rcMonitor;
    const int width = SharedGeometry::Width(monitor);
    const int height = SharedGeometry::Height(monitor);
    WINDOWPOS fullscreen{hwnd, nullptr, monitor.left, monitor.top, width, height, moveFlags};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&fullscreen));
    check(fullscreen.x == monitor.left && fullscreen.y == monitor.top &&
              fullscreen.cx == width && fullscreen.cy == height && fullscreen.flags == moveFlags &&
              unchanged(appMove(hwnd)),
          "a fullscreen request passes through and ends the hold");

    // Borderless fullscreen in two steps (move to the monitor's corner, then
    // size to it): each step is read against the app's last request, not the
    // held tile, so the second asks for the whole monitor and gets it.
    showPlaced();
    WINDOWPOS corner{hwnd, nullptr, monitor.left, monitor.top, 0, 0, moveFlags | SWP_NOSIZE};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&corner));
    check(heldAt(corner, testMargins), "the move to the monitor's corner is held");
    WINDOWPOS size{hwnd, nullptr, 0, 0, width, height, moveFlags | SWP_NOMOVE};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&size));
    check(size.x == monitor.left && size.y == monitor.top && size.cx == width && size.cy == height &&
              !(size.flags & (SWP_NOMOVE | SWP_NOSIZE)) && unchanged(appMove(hwnd)),
          "sizing to the monitor after the held move is fullscreen: the app's frame passes and the hold ends");

    // Size first, move second: the monitor-sized request is fullscreen already.
    showPlaced();
    WINDOWPOS sizeFirst{hwnd, nullptr, 0, 0, width, height, moveFlags | SWP_NOMOVE};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&sizeFirst));
    check(sizeFirst.cx == width && sizeFirst.cy == height && unchanged(appMove(hwnd)),
          "sizing to the monitor before moving there is fullscreen and ends the hold");

    // Requests the hold replaced aren't lost when the window turns out ineligible:
    // the release moves it to the app's last request, not its creation frame.
    auto releasedTo = [&](LONG x, LONG y, LONG w, LONG h) {
      return positionCalls.size() == 1 && positionCalls[0].x == x && positionCalls[0].y == y &&
             positionCalls[0].width == w && positionCalls[0].height == h;
    };
    showPlaced();
    check(heldAt(appMove(hwnd), testMargins), "the app's move is held");
    positionCalls.clear();
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle & ~WS_SIZEBOX);
    Companion::ShowWindowHook(hwnd, SW_SHOWNORMAL);
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
    check(releasedTo(900, 900, 600, 500), "a show that finds the window fixed-size moves it to the app's last request");

    // A style change alone moves nothing, so it releases the window itself.
    showPlaced();
    check(heldAt(appMove(hwnd), testMargins), "the app's move is held");
    positionCalls.clear();
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle & ~WS_SIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
    check(releasedTo(900, 900, 600, 500) && unchanged(appMove(hwnd)),
          "dropping the resize border releases the window to the app's last request");
    showPlaced();
    positionCalls.clear();
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle ^ WS_MINIMIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
    check(positionCalls.empty() && heldAt(appMove(hwnd), testMargins), "a style change that keeps it eligible keeps the hold");

    // A later show the snapshot can't place yet (here an incomplete snapshot, as
    // while another BSP arrival is unsettled) keeps the hold: MultiWM will still
    // tile the window, so going to the app's frame would only add a jump.
    showPlaced();
    check(heldAt(appMove(hwnd), testMargins), "the app's move is held");
    body.flags = completeFlags & ~CompanionAbi::kFlagRulesComplete;
    ++body.generation;
    positionCalls.clear();
    Companion::ShowWindowHook(hwnd, SW_SHOWNORMAL);
    check(positionCalls.empty(), "a show the snapshot can't place yet doesn't release the hold");
    positionCalls.clear();
    Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, SWP_SHOWWINDOW | moveFlags);
    check(positionCalls.size() == 1 && positionCalls[0].x == slot.left - testMargins.left &&
              positionCalls[0].y == slot.top - testMargins.top &&
              positionCalls[0].width == Companion::Width(slot) + testMargins.left + testMargins.right,
          "a positioned show the snapshot can't place yet stays at the held frame");
    check(heldAt(appMove(hwnd), testMargins), "the hold continues after an undecided show");
    // Once the window turns ineligible, the release honours the request the
    // undecided show made, not an older one.
    body.flags = completeFlags;
    ++body.generation;
    positionCalls.clear();
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle & ~WS_SIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
    check(positionCalls.size() == 1, "an ineligible window is released after an undecided show");

    // With Keep Windows in Place on (holdMs), MultiWM undoes the app's moves for
    // that long after it places the window, so the hold goes on as long, at
    // MultiWM's own frame, and those moves never show (LibreWolf, traced).
    auto track = [&](CompanionAbi::WindowTreatment treatment) {
      body.trackedCount = 1;
      body.trackedWindows[0] = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)), GetCurrentProcessId(),
                                GUID{1}, workspace.monitorRect, treatment, {}, 0};
      ++body.generation;
    };
    auto untrack = [&] {
      body.trackedCount = 0;
      body.trackedWindows[0] = {};
      ++body.generation;
    };
    // MultiWM's own placement arriving; `flags` NOMOVE | NOSIZE for z-order only.
    auto multiwmPlaces = [&](UINT flags = 0) {
      WINDOWPOS placed{hwnd, nullptr, 0, 0, 0, 0,
                       flags | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING};
      SendMessageW(hwnd, WM_WINDOWPOSCHANGED, 0, reinterpret_cast<LPARAM>(&placed));
    };
    auto heldAtRect = [](const WINDOWPOS& position, LONG x, LONG y, LONG w, LONG h) {
      return position.x == x && position.y == y && position.cx == w && position.cy == h &&
             !(position.flags & (SWP_NOMOVE | SWP_NOSIZE));
    };
    RECT before{};
    GetWindowRect(hwnd, &before);
    const WindowLimits savedLimits = limits;
    limits.minimum = {100, 100};
    limits.maximum = {4000, 4000};
    // The fixture records the companion's placements; this makes one land, as
    // a frame other than the held one is read as MultiWM's after the takeover.
    auto landHeld = [&] {
      Companion::PhysicalCoordinatesScope physical;
      const RECT held = Companion::FindHold(hwnd)->windowRect;
      SetWindowPos(hwnd, nullptr, held.left, held.top, Companion::Width(held), Companion::Height(held),
                   SWP_NOZORDER | SWP_NOACTIVATE);
      RECT now{};
      GetWindowRect(hwnd, &now);
      check(EqualRect(&now, &held) != FALSE, "the held frame lands");
    };
    body.holdMs = 5000;
    showPlaced();
    landHeld();
    track(CompanionAbi::WindowTreatment::Tiled);
    check(heldAt(appMove(hwnd), testMargins), "while MultiWM holds what it places, its taking the window keeps the hold");
    SetWindowPos(hwnd, nullptr, before.left + 50, before.top + 60, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    RECT moved{};
    {
      Companion::PhysicalCoordinatesScope physical;
      GetWindowRect(hwnd, &moved);
    }
    const auto heldAtMoved = [&](const WINDOWPOS& position) {
      return heldAtRect(position, moved.left, moved.top, Companion::Width(moved), Companion::Height(moved));
    };
    multiwmPlaces();
    check(heldAtMoved(appMove(hwnd)), "MultiWM's own placement moves the hold to where it put the window");
    multiwmPlaces(SWP_NOMOVE | SWP_NOSIZE);
    check(heldAtMoved(appMove(hwnd)), "an outside z-order change keeps the hold");
    body.holdMs = 100;
    ++body.generation;
    multiwmPlaces();
    check(heldAtMoved(appMove(hwnd)), "within holdMs of MultiWM's placement, the app's moves are held");
    Sleep(150);
    check(unchanged(appMove(hwnd)), "once holdMs has passed, the app's moves are its own");
    check(unchanged(appMove(hwnd)), "the hold stays ended after holdMs");

    // Once MultiWM has taken the window, the hold ends when MultiWM's own does:
    // its lease as published, not Keep Windows in Place counted from the takeover.
    auto trackLeased = [&](ULONGLONG leaseUntil) {
      body.trackedCount = 1;
      body.trackedWindows[0] = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)), GetCurrentProcessId(),
                                GUID{1}, workspace.monitorRect, CompanionAbi::WindowTreatment::Tiled, {}, 0,
                                leaseUntil};
      ++body.generation;
    };
    // A new show from where the window started, untracked, so it is placed again.
    auto reshow = [&] {
      untrack();
      Companion::EndHold(hwnd);
      SetWindowPos(hwnd, nullptr, before.left, before.top, Companion::Width(before), Companion::Height(before),
                   SWP_NOZORDER | SWP_NOACTIVATE);
      showPlaced();
    };
    body.holdMs = 5000;
    reshow();
    landHeld();
    trackLeased(GetTickCount64() + 100);
    check(heldAt(appMove(hwnd), testMargins), "while MultiWM's lease runs, the hold goes on");
    Sleep(150);
    check(unchanged(appMove(hwnd)), "the hold ends with MultiWM's lease, though Keep Windows in Place is longer");
    reshow();
    landHeld();
    trackLeased(GetTickCount64() + 5000);
    check(heldAt(appMove(hwnd), testMargins), "the hold goes on while a long lease runs");
    body.trackedWindows[0].leaseUntilTick = 0;
    ++body.generation;
    check(unchanged(appMove(hwnd)), "MultiWM's lease ending early ends the hold");

    // Before the takeover the hold lasts Keep Windows in Place at most, from the
    // companion's placement; a takeover seen later starts no hold of its own.
    body.holdMs = 100;
    reshow();
    Sleep(150);
    check(unchanged(appMove(hwnd)), "before the takeover, the hold lasts Keep Windows in Place at most");
    reshow();
    landHeld();
    Sleep(150);
    track(CompanionAbi::WindowTreatment::Tiled);
    check(unchanged(appMove(hwnd)), "a takeover first seen after Keep Windows in Place has passed starts no hold");
    // In Manual mode MultiWM takes no new window, so it lets go of one it hasn't.
    body.holdMs = 5000;
    reshow();
    body.flags = completeFlags & ~CompanionAbi::kFlagAutomaticMode;
    ++body.generation;
    check(unchanged(appMove(hwnd)), "in Manual mode, a window MultiWM hasn't taken is released");
    body.flags = completeFlags;
    ++body.generation;

    // An app may change the position in its own WM_WINDOWPOSCHANGING. The guard
    // acts after it.
    reshow();
    landHeld();
    {
      const RECT held = Companion::FindHold(hwnd)->windowRect;
      appShift = 37;
      const WINDOWPOS shifted = appMove(hwnd);
      appShift = 0;
      check(heldAtRect(shifted, held.left, held.top, Companion::Width(held), Companion::Height(held)),
            "an app's own change in WM_WINDOWPOSCHANGING is held too");
    }
    // A whole SetWindowPos call, before and after MultiWM moved the window.
    body.holdMs = 5000;
    reshow();
    landHeld();
    auto steeredCall = [&](LONG x, LONG y, LONG w, LONG h) {
      positionCalls.clear();
      Companion::SetWindowPosHook(hwnd, nullptr, 900, 900, 600, 500, moveFlags);
      return positionCalls.size() == 1 && positionCalls[0].x == x && positionCalls[0].y == y &&
             positionCalls[0].width == w && positionCalls[0].height == h;
    };
    const RECT heldFrame = Companion::FindHold(hwnd)->windowRect;
    check(steeredCall(heldFrame.left, heldFrame.top, Companion::Width(heldFrame), Companion::Height(heldFrame)),
          "a held window's own SetWindowPos is steered");
    track(CompanionAbi::WindowTreatment::Tiled);
    SetWindowPos(hwnd, nullptr, before.left + 50, before.top + 60, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    check(steeredCall(moved.left, moved.top, Companion::Width(moved), Companion::Height(moved)),
          "once taken, a window MultiWM moved is held where MultiWM put it");
    Companion::EndHold(hwnd);
    SetWindowPos(hwnd, nullptr, before.left, before.top, Companion::Width(before), Companion::Height(before),
                 SWP_NOZORDER | SWP_NOACTIVATE);
    limits = savedLimits;

    body.holdMs = 5000;
    untrack();
    showPlaced();
    track(CompanionAbi::WindowTreatment::Ignored);
    check(unchanged(appMove(hwnd)), "a window MultiWM takes but ignores is released at once");
    untrack();

    // A rule-floated window MultiWM only centres (appSize) is held there too, at
    // the size the app asks for.
    {
      std::vector<CompanionAbi::SnapshotRule> floatRules{ClassRule(WindowRuleTreatment::AlwaysFloating, hwnd)};
      bool complete = false;
      body.rulesBytes = CompanionAbi::SerializeRules(floatRules, body.rules, CompanionAbi::kRulesCapacity, &complete);
      check(complete, "encode the keep-size hold rule");
      ++body.generation;
      showPlaced();
      const PositionCall centred = positionCalls[0];
      WINDOWPOS shift{hwnd, nullptr, 900, 900, 0, 0, moveFlags | SWP_NOSIZE};
      SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&shift));
      const bool moveOnly = (shift.flags & SWP_NOSIZE) != 0;
      shift.flags &= ~SWP_NOSIZE;
      check(moveOnly && heldAtRect(shift, centred.x, centred.y, centred.width, centred.height),
            "a rule-floated window centred at its own size is held there");
      // MultiWM takes a fixed-size window a rule floats, so it is held too.
      Companion::EndHold(hwnd);
      SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle & ~WS_SIZEBOX);
      positionCalls.clear();
      Companion::ShowWindowHook(hwnd, SW_SHOWNORMAL);
      const bool heldAtShow = Companion::FindHold(hwnd);
      const WINDOWPOS moved = appMove(hwnd);
      const bool steered = Companion::FindHold(hwnd) && (moved.x != 900 || moved.y != 900);
      body.rulesBytes = 0;
      ++body.generation;
      const bool released = unchanged(appMove(hwnd));
      SetWindowLongPtrW(hwnd, GWL_STYLE, resizeStyle);
      check(heldAtShow && steered, "a fixed-size window a rule floats stays held when the app moves it");
      check(released, "without that rule, its missing resize border ends the hold");
    }

    // An app that sets its title just after its show: rules that match only then
    // apply from the frame the app asked for, until MultiWM takes the window.
    {
      wchar_t savedTitle[64]{};
      GetWindowTextW(hwnd, savedTitle, ARRAYSIZE(savedTitle));
      auto showUntitled = [&](WindowRuleTreatment treatment, bool withNestedTitle = false) {
        CompanionAbi::SnapshotRule late;
        late.treatment = treatment;
        late.matchGroups.emplace_back();
        late.matchGroups.back().title.values = {L"Late Title"};
        std::vector rules{late};
        if (withNestedTitle) {
          auto size = late;
          size.treatment = WindowRuleTreatment::FloatingPlacementOverride;
          size.preserveFloatingSize = false;
          size.floatingSizeDip = {600, 400};
          auto exclude = late;
          exclude.treatment = WindowRuleTreatment::Exclude;
          exclude.matchGroups.back().title.values = {L"Nested Exclude"};
          rules.push_back(size);
          rules.push_back(exclude);
        }
        bool complete = false;
        body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules,
                                                       CompanionAbi::kRulesCapacity, &complete);
        check(complete, "encode the late-title rule");
        ++body.generation;
        Companion::EndHold(hwnd);
        SetWindowTextW(hwnd, L"");
        showPlaced();
        check(heldAt(appMove(hwnd), testMargins), "before its title, it is held at the tile");
        positionCalls.clear();
      };
      auto setTitle = [&](const wchar_t* title) {
        SendMessageW(hwnd, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title));
      };
      showUntitled(WindowRuleTreatment::Tile);
      const ULONGLONG placedTick = Companion::FindHold(hwnd)->placedTick;
      setTitle(L"Late Title");
      check(positionCalls.empty() && Companion::FindHold(hwnd)->placedTick == placedTick,
            "a title change to the same tile keeps the original hold");
      showUntitled(WindowRuleTreatment::Tile);
      body.flags = completeFlags & ~CompanionAbi::kFlagRulesComplete;
      ++body.generation;
      setTitle(L"Late Title");
      check(positionCalls.empty() && Companion::FindHold(hwnd),
            "an incomplete snapshot keeps the hold across a title change");
      body.flags = completeFlags;
      ++body.generation;
      for (const bool whilePlacing : {false, true}) {
        showUntitled(WindowRuleTreatment::AlwaysFloating, true);
        if (whilePlacing) retitleDuringPosition = L"Nested Exclude";
        else limits.retitleDuringProbe = L"Nested Exclude";
        setTitle(L"Late Title");
        check(positionCalls.size() == (whilePlacing ? 2u : 1u) && positionCalls.back().x == 900 &&
                  positionCalls.back().y == 900 && !Companion::FindHold(hwnd),
              "an Exclude title set inside the size probe or the native move rolls back the hold");
      }
      showUntitled(WindowRuleTreatment::Exclude);
      setTitle(L"Loading");
      check(positionCalls.empty() && heldAt(appMove(hwnd), testMargins), "a title no rule is about changes nothing");
      setTitle(L"Late Title");
      check(releasedTo(900, 900, 600, 500) && unchanged(appMove(hwnd)),
            "a title that excludes it gives it the app's frame and ends the hold");

      showUntitled(WindowRuleTreatment::AlwaysFloating);
      setTitle(L"Late Title");
      const RECT appFrame = SharedGeometry::RemoveFrameMargins({900, 900, 1500, 1400}, testMargins);
      const RECT centred = SharedGeometry::AddFrameMargins(
          SharedGeometry::CenteredIn(workspace.workArea, Companion::Width(appFrame), Companion::Height(appFrame)),
          testMargins);
      check(releasedTo(centred.left, centred.top, 600, 500) && !(positionCalls[0].flags & SWP_NOSIZE) &&
                Companion::FindHold(hwnd) && Companion::FindHold(hwnd)->appSize,
            "a title that floats it centres it at the app's size, not the tile's");
      check(Companion::FindHold(hwnd)->appRect.left == 900 && Companion::FindHold(hwnd)->appRect.top == 900,
            "the app's own frame stays known");

      showUntitled(WindowRuleTreatment::Exclude);
      track(CompanionAbi::WindowTreatment::Tiled);
      setTitle(L"Late Title");
      check(positionCalls.empty(), "once MultiWM has taken the window, its title is MultiWM's to judge");
      untrack();

      Companion::EndHold(hwnd);
      SetWindowTextW(hwnd, savedTitle);
      body.rulesBytes = 0;
      ++body.generation;
    }
    body.holdMs = 0;
    ++body.generation;

    Companion::EndHold(hwnd);
    nativeResult = savedResult;
    ++body.generation;
  }

  // Process rules match on the executable's file name, read without a path limit.
  check(_wcsicmp(Companion::CurrentProcessName(nullptr).c_str(), L"companion_tests.exe") == 0,
        "the process name is the executable's file name");

  // The fitting rule itself, with literal numbers. A 1200x1000 work area.
  {
    const RECT area{0, 0, 1200, 1000};
    auto fit = [&](RECT slot, SharedGeometry::FrameLimits frameLimits) {
      return Companion::FitSlotToLimits(slot, area, frameLimits, true);
    };
    auto equals = [](const std::optional<RECT>& rect, RECT expected) {
      return rect && EqualRect(&*rect, &expected);
    };
    check(equals(fit({0, 0, 400, 1000}, {600, 1, 0, 0}), {0, 0, 600, 1000}),
          "growth keeps the edge on the work-area boundary (start)");
    check(equals(fit({800, 0, 1200, 1000}, {600, 1, 0, 0}), {600, 0, 1200, 1000}),
          "growth keeps the edge on the work-area boundary (end)");
    check(equals(fit({400, 0, 800, 1000}, {600, 1, 0, 0}), {300, 0, 900, 1000}),
          "growth between neighbours spreads from the centre");
    check(equals(fit({100, 0, 500, 1000}, {900, 1, 0, 0}), {0, 0, 900, 1000}),
          "growth never leaves the work area");
    check(!fit({0, 0, 400, 1000}, {1300, 1, 0, 0}), "a minimum wider than the work area gives no hint");
    check(equals(fit({400, 0, 800, 1000}, {1, 1, 200, 0}), {500, 0, 700, 1000}),
          "a capped width is centred, as MultiWM's planner does");
    check(equals(fit({0, 0, 600, 1000}, {1, 1, 0, 400}), {0, 300, 600, 700}),
          "a capped height is centred on the cross axis");
    check(equals(fit({0, 0, 600, 1000}, {1, 1, 600, 1000}), {0, 0, 600, 1000}),
          "limits the slot already satisfies change nothing");
  }

  // A DPI-unaware window reports its limits in its own 96-DPI units, unconverted
  // even to this per-monitor-aware scope. They must come back in physical pixels,
  // matching MultiWM's probe, or hints on a scaled display are too small.
  {
    WindowLimits unawareLimits;
    unawareLimits.minimum = {400, 300};
    unawareLimits.maximum = {800, 600};
    const DPI_AWARENESS_CONTEXT scope = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
    const HWND unaware = CreateWindowExW(0, windowClass.lpszClassName, L"Companion unaware test", WS_OVERLAPPEDWINDOW,
                                         100, 100, 800, 600, nullptr, nullptr, windowClass.hInstance, &unawareLimits);
    SetThreadDpiAwarenessContext(scope);
    check(unaware && GetDpiForWindow(unaware) == 96, "create hidden DPI-unaware window");
    RECT window{}, frame{};
    GetWindowRect(unaware, &window);
    if (FAILED(DwmGetWindowAttribute(unaware, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = window;
    const RECT unawareMargins{frame.left - window.left, frame.top - window.top,
                              window.right - frame.right, window.bottom - frame.bottom};
    const UINT monitorDpi = workspace.dpi;
    std::optional<SharedGeometry::FrameLimits> read;
    {
      Companion::PlacementScope placing;
      read = Companion::QueryFrameLimits(unaware, monitorDpi, unawareMargins);
    }
    const LONG decorationWidth = unawareMargins.left + unawareMargins.right;
    const LONG decorationHeight = unawareMargins.top + unawareMargins.bottom;
    check(read && read->minWidth == MulDiv(std::max(400, GetSystemMetricsForDpi(SM_CXMINTRACK, 96)),
                                           static_cast<int>(monitorDpi), 96) - decorationWidth &&
              read->minHeight == MulDiv(std::max(300, GetSystemMetricsForDpi(SM_CYMINTRACK, 96)),
                                        static_cast<int>(monitorDpi), 96) - decorationHeight &&
              read->maxWidth == MulDiv(800, static_cast<int>(monitorDpi), 96) - decorationWidth &&
              read->maxHeight == MulDiv(600, static_cast<int>(monitorDpi), 96) - decorationHeight,
          "an unaware window's limits are scaled to physical pixels");
    DestroyWindow(unaware);
  }

  // SetWindowPlacement and a deferred move go to Windows as the app made them,
  // whatever the snapshot says: the window is placed as Windows moves it
  // (guard_tests.cpp and restore_tests.cpp), so a batch keeps its timing.
  Companion::EndHold(hwnd);
  placementCalls.clear();
  nativeResult = TRUE;
  check(Companion::SetWindowPlacementHook(hwnd, &placement) && placementCalls.size() == 1 &&
            std::memcmp(&placementCalls[0], &original, sizeof(original)) == 0,
        "a saved placement and its result pass through");
  const HDWP batch = reinterpret_cast<HDWP>(0x1000);
  for (HDWP result : {static_cast<HDWP>(nullptr), reinterpret_cast<HDWP>(0x2000)}) {
    positionCalls.clear();
    deferredCalls.clear();
    returnedBatch = result;
    check(Companion::DeferWindowPosHook(batch, hwnd, HWND_TOPMOST, 210, 220, 710, 510, showFlags) == result &&
              positionCalls.empty() && deferredCalls.size() == 1 && receivedBatch == batch,
          "a deferred move is queued, not made, and keeps the returned batch or failure");
    const auto& queued = deferredCalls[0];
    check(queued.x == 210 && queued.y == 220 && queued.width == 710 && queued.height == 510 &&
              queued.after == HWND_TOPMOST && queued.flags == showFlags,
          "a deferred move keeps its arguments");
  }
  // Ownership chooses the operation. A missing local restore tile never turns
  // into admission; a tiled owner elsewhere uses the destination insertion tile.
  {
    const RECT borders{9, 0, 9, 9};
    RECT saved = workspace.tiledFrame;
    OffsetRect(&saved, 600, 0);
    limits.minimum = {100, 100};
    limits.maximum = {2000, 2000};
    body.trackedCount = 1;
    // A floating frame MultiWM published for the show (RestoreWindowHint).
    const RECT floatFrame{workspace.workArea.left + 50, workspace.workArea.top + 40, workspace.workArea.left + 690,
                          workspace.workArea.top + 520};
    using CompanionAbi::RestoreFrameKind;
    for (int scenario = 0; scenario < 23; ++scenario) {
      Companion::EndHold(hwnd);  // Each scenario starts unheld.
      auto& owner = body.trackedWindows[0];
      owner = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)), GetCurrentProcessId(),
               body.desktopId, workspace.monitorRect, CompanionAbi::WindowTreatment::Tiled, borders, workspace.dpi};
      body.restoreWindowCount = 1;
      body.restoreWindows[0] = {owner.hwnd, GetCurrentProcessId(), 0, 1, saved};
      body.rulesBytes = 0;
      workspace.floatingLayout = 0;
      workspace.hasTiledFrame = 1;
      workspace.newWindowFloats = 0;
      Companion::PlacementIntent intent = Companion::PlacementIntent::Restore;
      bool hintExpected = scenario < 4 || scenario == 9 || (scenario >= 13 && scenario <= 17) || scenario == 21;
      const RECT* target = scenario >= 13 ? &floatFrame : &saved;
      if (scenario >= 1 && scenario <= 11 && scenario != 4) {
        owner.desktopId = GUID{0xC002};
        intent = Companion::PlacementIntent::Arrival;
        target = &workspace.tiledFrame;
        body.restoreWindowCount = 0;
      }
      if (scenario == 2) { owner.desktopId = body.desktopId; OffsetRect(&owner.monitorRect, 4000, 0); }
      if (scenario == 3) {
        // Opening rules do not reclassify a retained tiled member on arrival.
        std::vector<CompanionAbi::SnapshotRule> rules{ClassRule(WindowRuleTreatment::DefaultToFloating, hwnd),
                                                      ClassRule(WindowRuleTreatment::InitialPlacement, hwnd)};
        bool complete = false;
        body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
        check(complete, "encode arrival rule fixture");
      }
      if (scenario == 4) body.restoreWindowCount = 0;
      if (scenario == 5) { owner.treatment = CompanionAbi::WindowTreatment::Floating; intent = Companion::PlacementIntent::KeepFloating; }
      if (scenario == 6) { ++owner.processId; intent = Companion::PlacementIntent::Unavailable; }
      if (scenario == 7) { owner.desktopId = {}; intent = Companion::PlacementIntent::Unavailable; }
      if (scenario == 8) { owner.treatment = CompanionAbi::WindowTreatment::Ignored; intent = Companion::PlacementIntent::Unavailable; }
      if (scenario == 9) owner.marginsDpi = 0;
      if (scenario == 10) workspace.floatingLayout = 1;
      if (scenario == 11) { workspace.hasTiledFrame = 0; workspace.newWindowFloats = 1; }
      if (scenario == 12) {
        // Always Float follows its match: a restore it now matches is floated.
        std::vector<CompanionAbi::SnapshotRule> rules{ClassRule(WindowRuleTreatment::AlwaysFloating, hwnd)};
        bool complete = false;
        body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
        check(complete, "encode restore rule fixture");
      }
      // MultiWM published where it places this show.
      auto& entry = body.restoreWindows[0];
      if (scenario >= 13) entry.frame = floatFrame, entry.frameKind = RestoreFrameKind::Floating;
      if (scenario == 13) { owner.treatment = CompanionAbi::WindowTreatment::Floating; intent = Companion::PlacementIntent::KeepFloating; }
      if (scenario == 14 || scenario == 17 || scenario >= 20) workspace.floatingLayout = 1;
      if (scenario == 15 || scenario == 18 || scenario == 19) {
        // A tiled window arriving on a Floating-layout workspace: placed from
        // its own data, its remembered frame centred where it was. Nothing is
        // published for it beyond its tracked entry.
        owner.desktopId = GUID{0xC002};
        intent = Companion::PlacementIntent::Arrival;
        workspace.floatingLayout = 1;
        body.restoreWindowCount = 0;
        owner.floatingArrival = scenario != 18;  // Else it keeps its frame.
        owner.canResize = scenario != 19;        // Else MultiWM places it.
        owner.floatingFrame = floatFrame;
        owner.floatingDpi = workspace.dpi;
      }
      if (scenario >= 20) {
        // A title change since MultiWM planned the frame can change its Floating
        // Size rule: no hint unless the rule matched now is the one it planned with.
        std::vector<CompanionAbi::SnapshotRule> rules{ClassRule(WindowRuleTreatment::FloatingPlacementOverride, hwnd)};
        rules.back().preserveFloatingSize = false;
        rules.back().floatingSizeDip = {500, 400};
        bool complete = false;
        body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
        check(complete, "encode Floating Size fixture");
        entry.sizeRule = scenario == 21 ? 1 : 0;
      }
      if (scenario == 16 || scenario == 22) {
        // The tile still is the restore; Always Float's frame comes beside it.
        std::vector<CompanionAbi::SnapshotRule> rules{ClassRule(WindowRuleTreatment::AlwaysFloating, hwnd)};
        bool complete = false;
        body.rulesBytes = CompanionAbi::SerializeRules(rules, body.rules, CompanionAbi::kRulesCapacity, &complete);
        check(complete, "encode Always Float restore fixture");
        entry.frame = saved;
        entry.frameKind = RestoreFrameKind::Tile;
        entry.hasAlwaysFloatFrame = 1;
        entry.alwaysFloatFrame = floatFrame;
        entry.alwaysFloatKind = RestoreFrameKind::Floating;
        // The rule floats it; planned while one did not, the frame isn't used.
        entry.startsFloating = scenario == 16;
        workspace.floatingLayout = 0;
      }
      // The app keeps its size: only its position is MultiWM's.
      RECT appSizeTarget{};
      if (scenario == 17) {
        entry.frameKind = RestoreFrameKind::FloatingAppSize;
        const RECT appFrame = SharedGeometry::RemoveFrameMargins({210, 220, 920, 730}, borders);
        appSizeTarget = SharedGeometry::CenteredRect(SharedGeometry::RectCenter(floatFrame), Companion::Width(appFrame),
                                                     Companion::Height(appFrame));
        target = &appSizeTarget;
      }
      ++body.generation;
      Companion::HintInputs inputs;
      check(Companion::ReadHintInputs(hwnd, workspace.monitorRect, &inputs) && inputs.tracked && inputs.intent == intent,
            "reader identifies restore, arrival, retained floating and unusable ownership");
      positionCalls.clear();
      limits.probes = 0;
      Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
      check(positionCalls.size() == 1, "known transition preserves one positioning call");
      const auto& call = positionCalls[0];
      // MultiWM never measured the window of scenario 9, so its own borders count.
      RECT live{};
      GetWindowRect(hwnd, &live);
      const RECT used = scenario == 9 ? Companion::BordersOf(hwnd, live) : borders;
      check(hintExpected ? call.x == target->left - used.left && call.y == target->top - used.top &&
                             call.width == Companion::Width(*target) + used.left + used.right
                         : call.x == 210 && call.y == 220 && call.width == 710 && limits.probes == 0,
            "only an applicable restore or tiled arrival rewrites the geometry");
    }
    workspace.floatingLayout = workspace.newWindowFloats = 0;
    workspace.hasTiledFrame = 1;
    body.trackedCount = body.restoreWindowCount = body.rulesBytes = 0;
    ++body.generation;
    Companion::EndHold(hwnd);  // The last scenario's hold would keep the window at its frame.
    section->abiMajor = CompanionAbi::kAbiMajor - 1;
    positionCalls.clear();
    limits.probes = 0;
    Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
    check(positionCalls.size() == 1 && positionCalls[0].x == 210 && positionCalls[0].width == 710 && limits.probes == 0,
          "an incompatible snapshot major passes through without probing or placing");
    section->abiMajor = CompanionAbi::kAbiMajor;
  }

  // Restoring uses the tile MultiWM published for this window, not the stale
  // normal rectangle. Only the message Windows sends as the window leaves its
  // minimized or maximized state is made here; restore_tests.cpp restores real ones.
  limits.minimum = {100, 100};
  body.trackedCount = 1;
  body.restoreWindowCount = 1;
  // Borders as MultiWM measured them while the window was restored. Deliberately
  // unlike any system-metric estimate, so the test proves they are what is used.
  const RECT measuredMargins{9, 0, 9, 9};
  RECT restoreTile = workspace.tiledFrame;
  OffsetRect(&restoreTile, 600, 0);
  body.trackedWindows[0] = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)), GetCurrentProcessId(),
                            body.desktopId, workspace.monitorRect, CompanionAbi::WindowTreatment::Tiled,
                            measuredMargins, workspace.dpi};
  body.restoreWindows[0] = {body.trackedWindows[0].hwnd, GetCurrentProcessId(), 0, 1, restoreTile};
  constexpr UINT restoreFlags = Companion::kSwpStateChanged | SWP_NOACTIVATE;
  const RECT appNormal{210, 220, 920, 730};
  // The window rectangle the restore ends at.
  auto restoredTo = [&] {
    ++body.generation;
    Companion::EndHold(hwnd);
    WINDOWPOS position{hwnd, nullptr, appNormal.left, appNormal.top, Companion::Width(appNormal),
                       Companion::Height(appNormal), restoreFlags};
    SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&position));
    check(position.flags == restoreFlags, "a restore keeps its flags");
    return RECT{position.x, position.y, position.x + position.cx, position.y + position.cy};
  };
  auto restoresTo = [&](const RECT& expected) {
    const RECT restored = restoredTo();
    return EqualRect(&restored, &expected) != FALSE;
  };
  check(restoresTo(SharedGeometry::AddFrameMargins(restoreTile, measuredMargins)) && Companion::FindHold(hwnd),
        "a restore goes to MultiWM's tile, inflated by its measured borders, and is held there");
  AppFrame::Forget(hwnd);
  restoredTo();
  check(!AppFrame::HasCompanionPlacement(hwnd), "a restore says nothing about the app's own size");

  // Never measured, or measured at another DPI, the window's own borders are used.
  for (UINT marginsDpi : {0u, workspace.dpi + 24}) {
    body.trackedWindows[0].marginsDpi = marginsDpi;
    RECT liveWindow{};
    GetWindowRect(hwnd, &liveWindow);
    check(restoresTo(SharedGeometry::AddFrameMargins(restoreTile, Companion::BordersOf(hwnd, liveWindow))) &&
              Companion::FindHold(hwnd),
          "without a measurement at this DPI a window is restored to its tile with its own borders");
  }
  body.trackedWindows[0].marginsDpi = 0;
  testNoFrame = true;
  check(restoresTo(appNormal) && !Companion::FindHold(hwnd), "without a frame from DWM its borders are unknown: no hint");
  testNoFrame = false;
  // Until the window itself is at the workspace's DPI, its borders are the old ones too.
  body.trackedWindows[0].marginsDpi = workspace.dpi;
  workspace.dpi += 24;
  check(restoresTo(appNormal) && !Companion::FindHold(hwnd), "a window still at another DPI gets no restore hint");
  workspace.dpi -= 24;
  AppFrame::Forget(hwnd);
  body.trackedWindows[0].marginsDpi = workspace.dpi;
  for (int missing = 0; missing < 3; ++missing) {
    body.trackedCount = missing == 2 ? 0 : 1;
    body.restoreWindows[0].processId = missing == 0 ? GetCurrentProcessId() + 1 : GetCurrentProcessId();
    // MultiWM publishes no tile when the restored layout would be unsatisfiable.
    body.restoreWindows[0].hasFrame = missing == 1 ? 0 : 1;
    check(restoresTo(appNormal), "wrong identity, no published tile and a window MultiWM doesn't know are left alone");
  }
  body.trackedCount = 1;
  // In the Floating layout MultiWM restores its floating frame, fitted to live limits.
  workspace.floatingLayout = 1;
  const RECT floatingRestore{workspace.workArea.left + 50, workspace.workArea.top + 40,
                             workspace.workArea.left + 690, workspace.workArea.top + 520};
  body.restoreWindows[0] = {body.trackedWindows[0].hwnd, GetCurrentProcessId(), 0, 1, floatingRestore,
                            CompanionAbi::RestoreFrameKind::Floating};
  check(restoresTo(SharedGeometry::AddFrameMargins(floatingRestore, measuredMargins)),
        "a Floating-layout restore uses MultiWM's floating frame");
  limits.minimum.x = 750;
  check(Companion::Width(restoredTo()) == 750, "a floating restore refits to a minimum raised since publication");
  limits.minimum.x = 100;
  // One that keeps the app's size is centred at it, as MultiWM will.
  body.restoreWindows[0].frameKind = CompanionAbi::RestoreFrameKind::FloatingAppSize;
  const RECT appFrame = SharedGeometry::RemoveFrameMargins(appNormal, measuredMargins);
  check(restoresTo(SharedGeometry::AddFrameMargins(
            SharedGeometry::CenteredRect(SharedGeometry::RectCenter(floatingRestore), Companion::Width(appFrame),
                                         Companion::Height(appFrame)),
            measuredMargins)),
        "a restore at the app's size is centred at that size");
  workspace.floatingLayout = 0;

  // A window minimized on another desktop. The shell keeps it cloaked while it
  // is restored there, and then switches to that desktop.
  {
    const GUID elsewhere{0xC002};
    BOOL cloak = TRUE;  // Keeps the test window off the screen.
    check(SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak))), "cloak the test window");
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    check(IsWindowVisible(hwnd), "a minimized window keeps WS_VISIBLE");
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    body.trackedWindows[0].desktopId = elsewhere;
    body.inactiveWorkspaceCount = 2;
    // The first is another desktop's workspace on the same monitor.
    body.inactiveWorkspaces[0] = {GUID{0xC003}, workspace.monitorRect, workspace.workArea, workspace.dpi};
    body.inactiveWorkspaces[1] = {elsewhere, workspace.monitorRect, workspace.workArea, workspace.dpi};
    body.restoreWindows[0] = {body.trackedWindows[0].hwnd, GetCurrentProcessId(), CompanionAbi::kMaxWorkspaces + 1, 1,
                              restoreTile};
    const RECT ownTile = SharedGeometry::AddFrameMargins(restoreTile, measuredMargins);
    const RECT arrivalTile = SharedGeometry::AddFrameMargins(workspace.tiledFrame, measuredMargins);
    testCloak = DWM_CLOAKED_SHELL;
    check(restoresTo(ownTile) && Companion::FindHold(hwnd),
          "a window restored on another desktop goes to its tile there, and is held");
    // The desktop switch republishes before MultiWM processes the restore.
    {
      const GUID previous = body.desktopId;
      body.desktopId = elsewhere;
      body.inactiveWorkspaceCount = 0;
      body.restoreWindows[0].workspaceIndex = 0;
      ++body.generation;
      testCloak = 0;
      WINDOWPOS move{hwnd, nullptr, 300, 310, 640, 480, SWP_NOZORDER | SWP_NOACTIVATE};
      SendMessageW(hwnd, WM_WINDOWPOSCHANGING, 0, reinterpret_cast<LPARAM>(&move));
      check(Companion::FindHold(hwnd) && move.x == ownTile.left && move.y == ownTile.top &&
                move.cx == Companion::Width(ownTile) && move.cy == Companion::Height(ownTile),
            "the hold outlasts the switch to its desktop");
      check(restoresTo(ownTile), "and with its desktop current the tile is the same");
      body.desktopId = previous;
      body.inactiveWorkspaceCount = 2;
      body.restoreWindows[0].workspaceIndex = CompanionAbi::kMaxWorkspaces + 1;
    }
    // Not cloaked by the shell: it comes to the current desktop instead (an app
    // that hid the window, showed it again, and only then restores it). The
    // test's own cloak is an app's, which says nothing about desktops.
    testCloak = 0;
    check(restoresTo(arrivalTile), "a window restored on the current desktop arrives in its next tile");
    testCloak = DWM_CLOAKED_SHELL;
    body.inactiveWorkspaces[1].bspLayout = 1;
    check(restoresTo(ownTile), "a BSP restore on another desktop uses its tile too");
    limits.minimum.x = Companion::Width(restoreTile) + 200;
    check(restoresTo(appNormal), "but isn't grown past it: that needs MultiWM's plan");
    limits.minimum.x = 100;
    body.inactiveWorkspaces[1].bspLayout = 0;
    // The current desktop's workspace never stands in for its own.
    body.restoreWindows[0].hasFrame = 0;
    check(restoresTo(appNormal), "no published tile there leaves the restore alone");
    body.restoreWindows[0].hasFrame = 1;
    OffsetRect(&body.inactiveWorkspaces[1].monitorRect, 4000, 0);
    check(restoresTo(appNormal), "nor does a workspace on another monitor count");
    OffsetRect(&body.inactiveWorkspaces[1].monitorRect, -4000, 0);
    body.inactiveWorkspaceCount = 1;
    check(restoresTo(appNormal), "nor another desktop's");
    body.inactiveWorkspaceCount = 2;
    // In the Floating layout there, its floating frame.
    body.inactiveWorkspaces[1].floatingLayout = 1;
    body.restoreWindows[0].frame = floatingRestore;
    body.restoreWindows[0].frameKind = CompanionAbi::RestoreFrameKind::Floating;
    check(restoresTo(SharedGeometry::AddFrameMargins(floatingRestore, measuredMargins)),
          "a Floating-layout restore on another desktop uses its floating frame");
    testCloak = 0;
    ShowWindow(hwnd, SW_HIDE);
    cloak = FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
    body.inactiveWorkspaceCount = 0;
    body.trackedWindows[0].desktopId = body.desktopId;
  }
  Companion::EndHold(hwnd);
  body.trackedCount = 0;
  body.restoreWindowCount = 0;
  ++body.generation;
  // The reader reuses its copy while MultiWM's generation and process ID are
  // unchanged, and copies again when either changes. A restarted MultiWM counts
  // generations from zero again, so the process ID must invalidate on its own.
  {
    Companion::HintInputs inputs;
    check(Companion::ReadHintInputs(hwnd, workspace.monitorRect, &inputs) && inputs.flags == completeFlags,
          "read the current snapshot");
    body.flags = 0;  // Changed without a new generation: not a publish.
    check(Companion::ReadHintInputs(hwnd, workspace.monitorRect, &inputs) && inputs.flags == completeFlags,
          "an unchanged generation reuses the cached copy");
    section->writerPid += 1;
    check(Companion::ReadHintInputs(hwnd, workspace.monitorRect, &inputs) && inputs.flags == 0,
          "a new writer process invalidates the cached copy");
    body.flags = completeFlags;
    ++body.generation;
  }

  limits.destroyDuringProbe = true;
  positionCalls.clear();
  Companion::SetWindowPosHook(hwnd, nullptr, 210, 220, 710, 510, showFlags);
  check(!IsWindow(hwnd) && positionCalls.size() == 1 && positionCalls[0].x == 210 && positionCalls[0].width == 710,
        "destroyed during minimum query: abandon the hint and retain the original call");
  check(!Companion::g_placing, "recursion guard is released after callbacks");
  Companion::g_reader.view = nullptr;  // The test body is heap memory, not a mapping.
  Companion::g_reader.body.reset();
  UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance);
  std::printf("Passed %d companion placement checks.\n", checks);
}
