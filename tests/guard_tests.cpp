#include <windows.h>

// The window guard (src/companion/window_guard.h) against every way Windows
// offers to show, restore or move a window, from the window's own thread, from
// another thread and from another process, and against each order apps install their
// own window procedure in. No companion hook runs here: the guard must do it alone,
// and the test's app calls the procedure hooks itself where Windhawk would. Test windows live on a private desktop, with a
// stand-in snapshot, as in restore_tests.cpp.
static HANDLE WINAPI OpenTestAliveEvent(DWORD, BOOL, LPCWSTR) {
  return CreateEventW(nullptr, TRUE, FALSE, nullptr);
}
#define OpenEventW OpenTestAliveEvent
#include "../src/companion/multiwm-companion.cpp"
#undef OpenEventW
#include <atomic>
#include <cstdio>

static int g_checks = 0;
static int g_failures = 0;
static void Check(bool passed, const char* caller, const char* description) {
  ++g_checks;
  if (passed) return;
  ++g_failures;
  std::fprintf(stderr, "FAILED: %s: %s\n", caller, description);
}

// Where the app asks for its window: never the tile.
constexpr RECT kAppRect{250, 220, 890, 640};
constexpr int kAppWidth = kAppRect.right - kAppRect.left;
constexpr int kAppHeight = kAppRect.bottom - kAppRect.top;

static BOOL MoveToAppRect(HWND hwnd, UINT flags) {
  return SetWindowPos(hwnd, nullptr, kAppRect.left, kAppRect.top, kAppWidth, kAppHeight,
                      SWP_NOZORDER | SWP_NOACTIVATE | flags);
}

static BOOL PlaceAtAppRect(HWND hwnd, UINT showCommand) {
  WINDOWPLACEMENT placement{sizeof(placement)};
  GetWindowPlacement(hwnd, &placement);
  placement.showCmd = showCommand;
  placement.rcNormalPosition = kAppRect;
  return SetWindowPlacement(hwnd, &placement);
}

static BOOL DeferToAppRect(HWND hwnd, UINT flags) {
  HDWP batch = BeginDeferWindowPos(1);
  batch = DeferWindowPos(batch, hwnd, nullptr, kAppRect.left, kAppRect.top, kAppWidth, kAppHeight,
                         SWP_NOZORDER | SWP_NOACTIVATE | flags);
  return batch && EndDeferWindowPos(batch);
}

static BOOL MoveLayered(HWND hwnd) {
  SetWindowLongPtrW(hwnd, GWL_EXSTYLE, GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
  const HDC screen = GetDC(nullptr);
  const HDC memory = CreateCompatibleDC(screen);
  BITMAPINFO info{};
  info.bmiHeader = {sizeof(BITMAPINFOHEADER), kAppWidth, kAppHeight, 1, 32};
  void* bits = nullptr;
  const HBITMAP bitmap = CreateDIBSection(memory, &info, 0, &bits, nullptr, 0);
  const HGDIOBJ previous = SelectObject(memory, bitmap);
  POINT position{kAppRect.left, kAppRect.top}, source{};
  SIZE size{kAppWidth, kAppHeight};
  BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, 0};
  const BOOL moved = UpdateLayeredWindow(hwnd, screen, &position, &size, memory, &source, 0, &blend, ULW_ALPHA);
  SelectObject(memory, previous);
  DeleteObject(bitmap);
  DeleteDC(memory);
  ReleaseDC(nullptr, screen);
  return moved;
}

enum class From { Hidden, Minimized, Maximized, Shown };
enum class Expect {
  Tile,   // The first visible frame is the tile (from Shown: the hold keeps it).
  App,    // The app's frame passes: no WM_WINDOWPOSCHANGING tells of the move.
  Stays,  // Nothing moves the window: only its visible bit changes.
};
struct Operation {
  const char* name;
  From from;
  Expect expect;
  BOOL (*run)(HWND);
};
static const Operation kOperations[] = {
    {"hidden: ShowWindow", From::Hidden, Expect::Tile, [](HWND h) { ShowWindow(h, SW_SHOWNA); return BOOL{TRUE}; }},
    {"hidden: ShowWindowAsync", From::Hidden, Expect::Tile, [](HWND h) { return ShowWindowAsync(h, SW_SHOWNOACTIVATE); }},
    {"hidden: SetWindowPos", From::Hidden, Expect::Tile, [](HWND h) { return MoveToAppRect(h, SWP_SHOWWINDOW); }},
    {"hidden: SetWindowPos async", From::Hidden, Expect::Tile,
     [](HWND h) { return MoveToAppRect(h, SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS); }},
    {"hidden: SetWindowPos without WM_WINDOWPOSCHANGING", From::Hidden, Expect::App,
     [](HWND h) { return MoveToAppRect(h, SWP_SHOWWINDOW | SWP_NOSENDCHANGING); }},
    {"hidden: SetWindowPlacement", From::Hidden, Expect::Tile, [](HWND h) { return PlaceAtAppRect(h, SW_SHOWNOACTIVATE); }},
    {"hidden: DeferWindowPos", From::Hidden, Expect::Tile, [](HWND h) { return DeferToAppRect(h, SWP_SHOWWINDOW); }},
    // From another process it shows the window but reports failure.
    {"hidden: AnimateWindow", From::Hidden, Expect::Tile,
     [](HWND h) { AnimateWindow(h, 60, AW_SLIDE | AW_HOR_POSITIVE); return BOOL{TRUE}; }},
    {"hidden: SetWindowLongPtr +WS_VISIBLE", From::Hidden, Expect::Stays,
     [](HWND h) { return BOOL{SetWindowLongPtrW(h, GWL_STYLE, GetWindowLongPtrW(h, GWL_STYLE) | WS_VISIBLE) != 0}; }},
    {"hidden: WM_SETREDRAW", From::Hidden, Expect::Stays,
     [](HWND h) { SendMessageW(h, WM_SETREDRAW, TRUE, 0); return BOOL{TRUE}; }},
    {"minimized: ShowWindow", From::Minimized, Expect::Tile, [](HWND h) { ShowWindow(h, SW_SHOWNOACTIVATE); return BOOL{TRUE}; }},
    {"minimized: ShowWindowAsync", From::Minimized, Expect::Tile, [](HWND h) { return ShowWindowAsync(h, SW_SHOWNOACTIVATE); }},
    {"minimized: SetWindowPlacement", From::Minimized, Expect::Tile, [](HWND h) { return PlaceAtAppRect(h, SW_SHOWNOACTIVATE); }},
    {"minimized: OpenIcon", From::Minimized, Expect::Tile, [](HWND h) { return OpenIcon(h); }},
    {"minimized: SwitchToThisWindow", From::Minimized, Expect::Tile,
     [](HWND h) { SwitchToThisWindow(h, TRUE); return BOOL{TRUE}; }},
    {"minimized: SC_RESTORE", From::Minimized, Expect::Tile, [](HWND h) { return PostMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0); }},
    {"maximized: ShowWindow", From::Maximized, Expect::Tile, [](HWND h) { ShowWindow(h, SW_SHOWNOACTIVATE); return BOOL{TRUE}; }},
    {"maximized: SC_RESTORE", From::Maximized, Expect::Tile, [](HWND h) { return PostMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0); }},
    {"held: SetWindowPos", From::Shown, Expect::Tile, [](HWND h) { return MoveToAppRect(h, 0); }},
    {"held: SetWindowPos async", From::Shown, Expect::Tile, [](HWND h) { return MoveToAppRect(h, SWP_ASYNCWINDOWPOS); }},
    {"held: SetWindowPos without WM_WINDOWPOSCHANGING", From::Shown, Expect::App,
     [](HWND h) { return MoveToAppRect(h, SWP_NOSENDCHANGING); }},
    {"held: MoveWindow", From::Shown, Expect::Tile,
     [](HWND h) { return MoveWindow(h, kAppRect.left, kAppRect.top, kAppWidth, kAppHeight, TRUE); }},
    {"held: SetWindowPlacement", From::Shown, Expect::Tile, [](HWND h) { return PlaceAtAppRect(h, SW_SHOWNOACTIVATE); }},
    {"held: DeferWindowPos", From::Shown, Expect::Tile, [](HWND h) { return DeferToAppRect(h, 0); }},
    {"held: TileWindows", From::Shown, Expect::Tile,
     [](HWND h) { return BOOL{TileWindows(nullptr, MDITILE_HORIZONTAL, &kAppRect, 1, &h) != 0}; }},
    {"held: UpdateLayeredWindow", From::Shown, Expect::App, MoveLayered},
};

// The window's first visible, restored frame, read as its messages arrive.
static bool g_sawVisible = false;
static RECT g_firstVisible{};
// What the app does while it handles WM_APP.
static void (*g_onAppMessage)(HWND) = nullptr;

// When the app installs its procedure: with its class, or over the class's own once
// the window exists, taking the one before it from the call that sets it (Firefox)
// or by reading it first (SDL).
enum class Installs { WithClass, BySetting, AfterReading };
static Installs g_appInstalls = Installs::WithClass;
static WNDPROC g_beforeApp = DefWindowProcW;

// As Firefox: neither WM_WINDOWPOS message reaches DefWindowProc.
static LRESULT CALLBACK AppProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_WINDOWPOSCHANGED) {
    if (!g_sawVisible && IsWindowVisible(hwnd) && !IsIconic(hwnd) && !IsZoomed(hwnd)) {
      g_sawVisible = true;
      GetWindowRect(hwnd, &g_firstVisible);
    }
    return 0;
  }
  if (message == WM_WINDOWPOSCHANGING) return 0;
  if (message == WM_APP && g_onAppMessage) {
    g_onAppMessage(hwnd);
    return 0;
  }
  return CallWindowProcW(g_beforeApp, hwnd, message, wparam, lparam);
}

static WNDPROC ReadProcedure(HWND hwnd) {
  return reinterpret_cast<WNDPROC>(Companion::GetWindowLongPtrWHook(hwnd, GWLP_WNDPROC));
}

static WNDPROC InstallProcedure(HWND hwnd, WNDPROC procedure) {
  return reinterpret_cast<WNDPROC>(
      Companion::SetWindowLongPtrWHook(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(procedure)));
}

static bool PumpUntil(auto&& done, DWORD timeoutMs = 5000) {
  const ULONGLONG deadline = GetTickCount64() + timeoutMs;
  for (;;) {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    if (done()) return true;
    if (GetTickCount64() >= deadline) return false;
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
  }
}

// Lets everything already on its way to this thread's windows arrive.
static void PumpFor(DWORD ms) {
  PumpUntil([] { return false; }, ms);
}

// Runs operations from another thread or process: both get a thread message
// with the operation and the window, and answer on `g_operationDone`.
constexpr wchar_t kDriverArgument[] = L"driver";
static HANDLE g_operationDone = nullptr;

static void RunDriver(HANDLE done) {
  MSG message;
  PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);  // Creates the message queue.
  SetEvent(done);
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    if (message.message != WM_APP) continue;
    kOperations[message.wParam].run(reinterpret_cast<HWND>(message.lParam));
    SetEvent(done);
  }
}

static HDESK g_desktop = nullptr;

// A new thread starts on the process's desktop, unaware of DPI.
static void JoinTest() {
  SetThreadDesktop(g_desktop);
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

static DWORD WINAPI DriverThread(void*) {
  JoinTest();
  RunDriver(g_operationDone);
  return 0;
}

static CompanionAbi::SnapshotBody* g_body = nullptr;
static RECT g_tile{};  // Visible frame.

static RECT MarginsOf(HWND hwnd) {
  RECT window{}, frame{};
  GetWindowRect(hwnd, &window);
  if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = window;
  return SharedGeometry::FrameMargins(window, frame);
}

// A window as an app creates it, guarded as the companion's creation hook does.
static HWND MakeWindow() {
  const bool withClass = g_appInstalls == Installs::WithClass;
  g_beforeApp = DefWindowProcW;
  const HWND hwnd = CreateWindowExW(0, withClass ? L"MultiWMGuardTest" : L"MultiWMGuardTestPlain", L"Guard test",
                                    WS_OVERLAPPEDWINDOW, 100, 100, 600, 400, nullptr, nullptr, GetModuleHandleW(nullptr),
                                    nullptr);
  Companion::AttachWindowGuard(hwnd);
  if (g_appInstalls == Installs::BySetting) g_beforeApp = InstallProcedure(hwnd, AppProcedure);
  if (g_appInstalls == Installs::AfterReading) {
    g_beforeApp = ReadProcedure(hwnd);
    InstallProcedure(hwnd, AppProcedure);
  }
  g_sawVisible = false;
  return hwnd;
}

// Publishes `hwnd` as a member of this workspace; `suspended` with its restore tile.
static void Track(HWND hwnd, const RECT& margins, bool suspended) {
  auto& entry = g_body->trackedWindows[0];
  entry = {static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)), GetCurrentProcessId(), g_body->desktopId,
           g_body->workspaces[0].monitorRect, CompanionAbi::WindowTreatment::Tiled, margins, g_body->workspaces[0].dpi};
  g_body->trackedCount = 1;
  g_body->restoreWindows[0] = {entry.hwnd, entry.processId, 0, 1, g_tile};
  g_body->restoreWindowCount = suspended ? 1 : 0;
  ++g_body->generation;
}

static void Untrack() {
  g_body->trackedCount = g_body->restoreWindowCount = 0;
  ++g_body->generation;
}

static bool At(const RECT& actual, const RECT& expected) { return EqualRect(&actual, &expected) != FALSE; }

static RECT RectOf(HWND hwnd) {
  RECT rect{};
  GetWindowRect(hwnd, &rect);
  return rect;
}

static void CheckOperation(const Operation& operation, const char* caller, DWORD driverThread) {
  const HWND hwnd = MakeWindow();
  const RECT margins = MarginsOf(hwnd);
  const RECT tile = SharedGeometry::AddFrameMargins(g_tile, margins);
  const RECT created = RectOf(hwnd);
  if (operation.from == From::Shown) {
    ShowWindow(hwnd, SW_SHOWNA);  // New to MultiWM: the guard places and holds it.
    Check(At(RectOf(hwnd), tile) && Companion::FindHold(hwnd), caller, "a shown window is held at its tile");
  } else if (operation.from != From::Hidden) {
    // Shown and suspended before MultiWM publishes anything about it.
    g_body->flags &= ~CompanionAbi::kFlagRulesComplete;
    ++g_body->generation;
    ShowWindow(hwnd, SW_SHOWNA);
    ShowWindow(hwnd, operation.from == From::Minimized ? SW_SHOWMINNOACTIVE : SW_MAXIMIZE);
    g_body->flags |= CompanionAbi::kFlagRulesComplete;
    Track(hwnd, margins, true);
  }
  g_sawVisible = false;
  if (driverThread) {
    ResetEvent(g_operationDone);
    PostThreadMessageW(driverThread, WM_APP, static_cast<WPARAM>(&operation - kOperations), reinterpret_cast<LPARAM>(hwnd));
    Check(PumpUntil([] { return WaitForSingleObject(g_operationDone, 0) == WAIT_OBJECT_0; }), caller, "the call returns");
  } else {
    operation.run(hwnd);
  }
  auto finished = [&] {
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || IsZoomed(hwnd)) return false;
    return operation.from == From::Shown || g_sawVisible || operation.expect == Expect::Stays;
  };
  Check(PumpUntil(finished, 2000), caller, operation.name);
  PumpFor(30);
  const RECT expected = operation.expect == Expect::Tile ? tile : operation.expect == Expect::App ? kAppRect : created;
  const RECT now = RectOf(hwnd);
  const bool firstOk = operation.from == From::Shown || operation.expect == Expect::Stays || At(g_firstVisible, expected);
  if (!firstOk || !At(now, expected)) {
    std::fprintf(stderr, "  first (%ld,%ld,%ld,%ld) now (%ld,%ld,%ld,%ld) expected (%ld,%ld,%ld,%ld)\n",
                 g_firstVisible.left, g_firstVisible.top, g_firstVisible.right, g_firstVisible.bottom, now.left, now.top,
                 now.right, now.bottom, expected.left, expected.top, expected.right, expected.bottom);
  }
  Check(firstOk && At(now, expected), caller, operation.name);
  // However it was shown, the app moving itself just after must not show either.
  if (operation.expect == Expect::Tile) {
    MoveToAppRect(hwnd, 0);
    Check(At(RectOf(hwnd), tile), caller, "after it, the app's own move is held");
  }
  DestroyWindow(hwnd);
  Untrack();
}

static HWND ShowNewWindow() {
  const HWND hwnd = MakeWindow();
  ShowWindow(hwnd, SW_SHOWNA);
  return hwnd;
}

// What ends a hold and what doesn't, whoever asks.
static void CheckHolds() {
  const HWND hwnd = ShowNewWindow();
  const RECT margins = MarginsOf(hwnd);
  const RECT tile = SharedGeometry::AddFrameMargins(g_tile, margins);

  // An app moves itself while it handles a message another thread sent: a tray
  // click from Explorer, or a second instance activating the first.
  g_onAppMessage = [](HWND window) { MoveToAppRect(window, 0); };
  HANDLE sender = CreateThread(nullptr, 0, [](void* window) -> DWORD {
    JoinTest();
    for (int i = 0; i < 2; ++i) SendMessageW(static_cast<HWND>(window), WM_APP, 0, 0);
    return 0;
  }, hwnd, 0, nullptr);
  PumpUntil([&] { return WaitForSingleObject(sender, 0) == WAIT_OBJECT_0; });
  CloseHandle(sender);
  g_onAppMessage = nullptr;
  Check(At(RectOf(hwnd), tile) && Companion::FindHold(hwnd), "holds", "a move made while handling another thread's message is held");

  // A second window placed on the same thread leaves the first one held.
  const HWND second = ShowNewWindow();
  MoveToAppRect(hwnd, 0);
  MoveToAppRect(second, 0);
  Check(At(RectOf(hwnd), tile) && At(RectOf(second), tile), "holds", "two windows on one thread are both held");
  DestroyWindow(second);
  Check(!Companion::FindHold(second) && Companion::FindHold(hwnd), "holds", "destroying one window leaves the other's hold");

  // Batches: the app's request is judged as the batch is applied, so one queued
  // while held moves the window once the hold is over.
  HDWP batch = BeginDeferWindowPos(1);
  batch = DeferWindowPos(batch, hwnd, nullptr, kAppRect.left, kAppRect.top, kAppWidth, kAppHeight,
                         SWP_NOZORDER | SWP_NOACTIVATE);
  Companion::EndHold(hwnd);
  EndDeferWindowPos(batch);
  Check(At(RectOf(hwnd), kAppRect), "holds", "a batch queued during the hold and applied after it isn't lost");
  DestroyWindow(hwnd);

  // MultiWM's own placement moves the hold with it, on a window it has taken.
  const HWND taken = ShowNewWindow();
  Track(taken, margins, false);
  // Its published lease is still the one for the tile before.
  g_body->trackedWindows[0].leaseUntilTick = GetTickCount64() + 60000;
  g_body->trackedWindows[0].leaseFrame = SharedGeometry::RemoveFrameMargins(tile, margins);
  ++g_body->generation;
  RECT other = tile;
  OffsetRect(&other, 60, 40);
  HANDLE multiwm = CreateThread(nullptr, 0, [](void* window) -> DWORD {
    JoinTest();
    const RECT rect = RectOf(static_cast<HWND>(window));
    SetWindowPos(static_cast<HWND>(window), nullptr, rect.left + 60, rect.top + 40, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOSENDCHANGING);
    return 0;
  }, taken, 0, nullptr);
  PumpUntil([&] { return WaitForSingleObject(multiwm, 0) == WAIT_OBJECT_0; });
  CloseHandle(multiwm);
  Check(At(RectOf(taken), other), "holds", "MultiWM's own placement passes");
  MoveToAppRect(taken, 0);
  Check(At(RectOf(taken), other), "holds", "after it, the app is held where MultiWM put the window");

  // Only a drag is the user's. Windows announces it with WM_ENTERSIZEMOVE.
  SendMessageW(taken, WM_ENTERSIZEMOVE, 0, 0);
  MoveToAppRect(taken, 0);
  SendMessageW(taken, WM_EXITSIZEMOVE, 0, 0);
  Check(At(RectOf(taken), kAppRect), "holds", "a drag moves the window and ends the hold");
  // Dragging a maximized window loose restores it: that is no restore to a tile.
  ShowWindow(taken, SW_MAXIMIZE);
  Track(taken, margins, true);
  SendMessageW(taken, WM_ENTERSIZEMOVE, 0, 0);
  PlaceAtAppRect(taken, SW_SHOWNOACTIVATE);
  SendMessageW(taken, WM_EXITSIZEMOVE, 0, 0);
  Check(At(RectOf(taken), kAppRect) && !Companion::FindHold(taken), "holds", "a window dragged out of maximized stays with the drag");
  DestroyWindow(taken);
  Untrack();

  // Minimizing, maximizing and hiding end a hold and are never rewritten.
  for (const int command : {SW_SHOWMINNOACTIVE, SW_MAXIMIZE, SW_HIDE}) {
    const HWND window = ShowNewWindow();
    ShowWindow(window, command);
    Check(!Companion::FindHold(window) &&
              (command == SW_HIDE ? !IsWindowVisible(window) : command == SW_MAXIMIZE ? IsZoomed(window) : IsIconic(window)),
          "holds", "minimize, maximize and hide pass and end the hold");
    DestroyWindow(window);
  }

  // Unloading leaves the window working without the guard.
  const HWND detached = ShowNewWindow();
  Companion::DetachWindowGuards();
  MoveToAppRect(detached, 0);
  Check(At(RectOf(detached), kAppRect), "holds", "a detached guard no longer steers the window");
  Check(!Companion::AttachWindowGuard(detached), "holds", "no guard goes on once the mod unloads");
  DestroyWindow(detached);
  Companion::g_guardsStopped = false;
}

static WNDPROC RawProcedure(HWND hwnd) {
  return reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
}

// As an app that isn't Unicode: keeps the title it is sent.
static std::string g_ansiTitle;
static LRESULT CALLBACK AnsiProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_SETTEXT) g_ansiTitle = reinterpret_cast<const char*>(lparam);
  return CallWindowProcA(g_beforeApp, hwnd, message, wparam, lparam);
}

// As apps that tidy up: takes its procedure off as the window goes, if it is still
// the one installed.
static bool g_sawOwnAtDestroy = false;
static LRESULT CALLBACK TidyProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_NCDESTROY) {
    g_sawOwnAtDestroy = ReadProcedure(hwnd) == TidyProcedure;
    InstallProcedure(hwnd, g_beforeApp);
  }
  return CallWindowProcW(g_beforeApp, hwnd, message, wparam, lparam);
}

static WNDPROC g_beforeIntruder = nullptr;
static int g_intruderCalls = 0;
static LRESULT CALLBACK IntruderProcedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  ++g_intruderCalls;
  return CallWindowProcW(g_beforeIntruder, hwnd, message, wparam, lparam);
}

// The guard stays in front, and an app sees its window as if there were none.
static void CheckProcedures() {
  g_appInstalls = Installs::BySetting;
  HWND hwnd = MakeWindow();
  Check(g_beforeApp == DefWindowProcW, "procedures", "setting returns the app's own previous procedure");
  Check(ReadProcedure(hwnd) == AppProcedure, "procedures", "reading returns the app's procedure");
  Check(RawProcedure(hwnd) == Companion::WindowGuard, "procedures", "the guard is in front");
  Check(InstallProcedure(hwnd, Companion::WindowGuard) == AppProcedure && ReadProcedure(hwnd) == AppProcedure,
        "procedures", "the guard is never put below itself");
  Check(InstallProcedure(hwnd, g_beforeApp) == AppProcedure && ReadProcedure(hwnd) == DefWindowProcW, "procedures",
        "an app can take its procedure off again");
  SetLastError(0);
  Check(!Companion::SetWindowLongPtrWHook(nullptr, GWLP_WNDPROC, 1) && GetLastError() == ERROR_INVALID_WINDOW_HANDLE,
        "procedures", "a call on no window fails as Windows makes it fail");

  // Another thread of the app sets it.
  HANDLE setter = CreateThread(nullptr, 0, [](void* window) -> DWORD {
    return InstallProcedure(static_cast<HWND>(window), AppProcedure) == DefWindowProcW;
  }, hwnd, 0, nullptr);
  WaitForSingleObject(setter, 5000);
  DWORD setOk = 0;
  GetExitCodeThread(setter, &setOk);
  CloseHandle(setter);
  Check(setOk == TRUE && ReadProcedure(hwnd) == AppProcedure && RawProcedure(hwnd) == Companion::WindowGuard,
        "procedures", "another thread can set it");
  DestroyWindow(hwnd);

  // A procedure set with the A call makes the window an ANSI one, guard or not.
  hwnd = MakeWindow();
  const HWND bare = CreateWindowExW(0, L"MultiWMGuardTestPlain", L"", WS_OVERLAPPEDWINDOW, 0, 0, 200, 200, nullptr, nullptr,
                                    GetModuleHandleW(nullptr), nullptr);
  InstallProcedure(hwnd, DefWindowProcW);
  const auto ansi = reinterpret_cast<LONG_PTR>(AnsiProcedure);
  const LONG_PTR beforeGuarded = Companion::SetWindowLongPtrAHook(hwnd, GWLP_WNDPROC, ansi);
  const LONG_PTR beforeBare = SetWindowLongPtrA(bare, GWLP_WNDPROC, ansi);
  g_beforeApp = reinterpret_cast<WNDPROC>(beforeGuarded);
  Check(beforeGuarded == beforeBare && !IsWindowUnicode(hwnd) && !IsWindowUnicode(bare), "procedures",
        "an ANSI procedure gets the same previous one, on an ANSI window");
  Check(Companion::GetWindowLongPtrAHook(hwnd, GWLP_WNDPROC) == ansi &&
            Companion::GetWindowLongPtrWHook(hwnd, GWLP_WNDPROC) == GetWindowLongPtrW(bare, GWLP_WNDPROC),
        "procedures", "the A and W calls read it as they do without the guard");
  SetWindowTextW(hwnd, L"Unicode title");
  wchar_t title[32]{};
  GetWindowTextW(hwnd, title, ARRAYSIZE(title));
  Check(g_ansiTitle == "Unicode title" && !wcscmp(title, L"Unicode title"), "procedures", "text reaches an ANSI app as ANSI");
  ShowWindow(hwnd, SW_SHOWNA);
  Check(At(RectOf(hwnd), SharedGeometry::AddFrameMargins(g_tile, MarginsOf(hwnd))), "procedures", "an ANSI window is placed");
  DestroyWindow(bare);
  DestroyWindow(hwnd);

  hwnd = MakeWindow();
  g_beforeApp = DefWindowProcW;
  InstallProcedure(hwnd, TidyProcedure);
  DestroyWindow(hwnd);
  Check(g_sawOwnAtDestroy && !Companion::FindGuardedWindow(hwnd), "procedures", "an app finds its own procedure as the window goes");

  // One that gets past the hooks ends up in front. The guard still works below it,
  // and unloading leaves it passing messages on.
  hwnd = MakeWindow();
  g_beforeIntruder =
      reinterpret_cast<WNDPROC>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(IntruderProcedure)));
  Check(ReadProcedure(hwnd) == IntruderProcedure, "procedures", "one that got past the hooks is read as it is");
  const RECT tile = SharedGeometry::AddFrameMargins(g_tile, MarginsOf(hwnd));
  ShowWindow(hwnd, SW_SHOWNA);
  Check(At(RectOf(hwnd), tile), "procedures", "the guard works below one that got past the hooks");
  Companion::DetachWindowGuards();
  g_intruderCalls = 0;
  MoveToAppRect(hwnd, 0);
  Check(g_intruderCalls > 0 && At(RectOf(hwnd), kAppRect), "procedures", "a guard that can't come off passes messages on");
  DestroyWindow(hwnd);
  Companion::g_guardsStopped = false;
  Companion::g_guardedWindows.clear();
}

static DWORD WINAPI RunGuardTests(void* parameter) {
  g_desktop = static_cast<HDESK>(parameter);
  if (!SetThreadDesktop(g_desktop)) return 1;
  Companion::PhysicalCoordinatesScope physical;
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = AppProcedure;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = L"MultiWMGuardTest";
  if (!RegisterClassW(&windowClass)) return 2;
  WNDCLASSW plainClass = windowClass;
  plainClass.lpfnWndProc = DefWindowProcW;
  plainClass.lpszClassName = L"MultiWMGuardTestPlain";
  if (!RegisterClassW(&plainClass)) return 2;

  auto section = std::make_unique<CompanionAbi::SnapshotSection>();
  section->magic = CompanionAbi::kMagic;
  section->abiMajor = CompanionAbi::kAbiMajor;
  Companion::g_reader.view = section.get();
  Companion::g_reader.body = std::make_unique<CompanionAbi::SnapshotBody>();
  g_body = &section->body;
  g_body->desktopId = GUID{0xC001};
  g_body->flags = CompanionAbi::kFlagRunning | CompanionAbi::kFlagAutomaticMode | CompanionAbi::kFlagRulesComplete |
                  CompanionAbi::kFlagTrackedComplete;
  g_body->holdMs = 60000;
  g_body->workspaceCount = 1;
  auto& workspace = g_body->workspaces[0];
  MONITORINFO info{sizeof(info)};
  if (!GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &info)) return 3;
  workspace.monitorRect = info.rcMonitor;
  workspace.workArea = info.rcWork;
  UINT dpi = 0;
  {
    const HWND probe = CreateWindowExW(0, windowClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 100, 100, 600, 400, nullptr,
                                       nullptr, windowClass.hInstance, nullptr);
    dpi = GetDpiForWindow(probe);
    DestroyWindow(probe);
  }
  workspace.dpi = dpi;
  g_tile = {info.rcWork.left + 330, info.rcWork.top + 90, info.rcWork.left + 1030, info.rcWork.top + 610};
  workspace.hasTiledFrame = 1;
  workspace.tiledFrame = g_tile;
  ++g_body->generation;

  constexpr Installs kOrders[] = {Installs::WithClass, Installs::BySetting, Installs::AfterReading};
  for (const Installs order : kOrders) {
    g_appInstalls = order;
    for (const Operation& operation : kOperations) CheckOperation(operation, "own thread", 0);
  }

  g_operationDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD threadId = 0;
  const HANDLE thread = CreateThread(nullptr, 0, DriverThread, nullptr, 0, &threadId);
  WaitForSingleObject(g_operationDone, 5000);
  for (const Installs order : kOrders) {
    g_appInstalls = order;
    for (const Operation& operation : kOperations) CheckOperation(operation, "own process", threadId);
  }
  PostThreadMessageW(threadId, WM_QUIT, 0, 0);
  WaitForSingleObject(thread, 5000);
  CloseHandle(thread);

  // Another process, killed with this one whatever happens.
  const HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  SetHandleInformation(g_operationDone, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
  ResetEvent(g_operationDone);
  wchar_t executable[MAX_PATH], command[MAX_PATH + 40], desktop[80];
  GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
  swprintf(command, ARRAYSIZE(command), L"\"%ls\" %ls %llu", executable, kDriverArgument,
           static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_operationDone)));
  DWORD needed = 0;
  GetUserObjectInformationW(g_desktop, UOI_NAME, desktop, sizeof(desktop), &needed);
  // Isolated from installed mods, as isolated_runner.cpp isolates this process.
  SIZE_T attributeBytes = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
  std::vector<unsigned char> attributes(attributeBytes);
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.StartupInfo.lpDesktop = desktop;
  startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
  DWORD64 policy = PROCESS_CREATION_MITIGATION_POLICY_BLOCK_NON_MICROSOFT_BINARIES_ALWAYS_ON;
  PROCESS_INFORMATION driver{};
  if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &attributeBytes) ||
      !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &policy,
                                 sizeof(policy), nullptr, nullptr) ||
      !CreateProcessW(executable, command, nullptr, nullptr, TRUE,
                      CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                      &startup.StartupInfo, &driver)) {
    return 4;
  }
  AssignProcessToJobObject(job, driver.hProcess);
  ResumeThread(driver.hThread);
  if (WaitForSingleObject(g_operationDone, 10000) != WAIT_OBJECT_0) return 5;
  for (const Installs order : kOrders) {
    g_appInstalls = order;
    for (const Operation& operation : kOperations) CheckOperation(operation, "other process", driver.dwThreadId);
  }
  CloseHandle(job);
  CloseHandle(driver.hThread);
  CloseHandle(driver.hProcess);

  for (const Installs order : kOrders) {
    g_appInstalls = order;
    CheckHolds();
  }
  CheckProcedures();
  Companion::g_reader.view = nullptr;
  Companion::g_reader.body.reset();
  if (g_failures) return 6;
  std::printf("Passed %d window guard checks.\n", g_checks);
  return 0;
}

int main(int argc, char** argv) {
  if (argc == 3) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RunDriver(reinterpret_cast<HANDLE>(static_cast<uintptr_t>(std::strtoull(argv[2], nullptr, 10))));
    return 0;
  }
  wchar_t name[80];
  swprintf(name, ARRAYSIZE(name), L"MultiWMGuardTests_%lu", GetCurrentProcessId());
  const HDESK desktop = CreateDesktopW(name, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  if (!desktop) return 10;
  const HANDLE worker = CreateThread(nullptr, 0, RunGuardTests, desktop, 0, nullptr);
  if (!worker) return 11;
  if (WaitForSingleObject(worker, 120000) != WAIT_OBJECT_0) {
    std::fprintf(stderr, "FAILED: the guard tests timed out\n");
    return 12;
  }
  DWORD result = 0;
  GetExitCodeThread(worker, &result);
  CloseHandle(worker);
  CloseDesktop(desktop);
  return static_cast<int>(result);
}
