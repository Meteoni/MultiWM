// Native window observations, eligibility and checked placement.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Platform::Windows {

bool GetWindowFrameRect(HWND hwnd, RECT* outRect) {
  if (!hwnd || !outRect) return false;
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, outRect, sizeof(*outRect)))) {
    return true;
  }
  return GetWindowRect(hwnd, outRect) != FALSE;
}

// True when `hwnd` still names a live window owned by `processId`.
// HWND values are recycled by Windows, so a handle saved earlier may now belong to
// a different window. Re-check after any call that can run other code (COM, shell,
// SendMessage) before acting on a saved handle. Pure query; never pumps messages.
static bool IsSameLiveWindow(HWND hwnd, DWORD processId) {
  DWORD livePid = 0;
  GetWindowThreadProcessId(hwnd, &livePid);
  return IsWindow(hwnd) && livePid == processId;
}

// One authoritative HWND -> physical-monitor observation for routing workspace
// ownership. Restored/maximized windows prefer the DWM frame so every caller uses
// the same monitor-boundary rule. Minimized windows deliberately fall back to
// MonitorFromWindow(), which Windows resolves from the pre-minimize rectangle.
static HMONITOR GetWindowPhysicalMonitor(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) return nullptr;

  if (!IsIconic(hwnd)) {
    RECT frame{};
    if (GetWindowFrameRect(hwnd, &frame) &&
        frame.right > frame.left && frame.bottom > frame.top) {
      HMONITOR monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONULL);
      if (monitor) return monitor;
    }
  }

  return MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
}

static inline long long WindowAreaOnWorkArea(HWND hwnd, const RECT& workArea) {
  RECT r{};
  if (!GetWindowFrameRect(hwnd, &r)) return 0;
  RECT inter{};
  if (!IntersectRect(&inter, &r, &workArea)) return 0;
  return Layout::RectAreaLL(inter);
}

// Win32 observation lives here, outside Model. These helpers translate live HWND
// properties/geometry into value objects consumed by Workspace and reconciliation.

// How long MultiWM waits for an app to answer a message it must answer
// synchronously: its size limits (ProbeWindowConstraints), or whether it is
// responsive at all before a placement (PlaceWindowChecked). An app that takes
// longer is treated as busy for now; MultiWM never blocks on it for longer.
constexpr UINT kAppResponseTimeoutMs = 40;


static void GetFrameDecorationSpan(
    HWND hwnd, LONG* outWidth, LONG* outHeight) {
  if (outWidth) *outWidth = 0;
  if (outHeight) *outHeight = 0;

  RECT windowRect{};
  RECT frame{};
  if (!hwnd ||
      !GetWindowRect(hwnd, &windowRect) ||
      FAILED(DwmGetWindowAttribute(
          hwnd, DWMWA_EXTENDED_FRAME_BOUNDS,
          &frame, sizeof(frame)))) {
    return;
  }

  const RECT margins = SharedGeometry::FrameMargins(windowRect, frame);
  if (outWidth) *outWidth = std::max<LONG>(0, margins.left + margins.right);
  if (outHeight) *outHeight = std::max<LONG>(0, margins.top + margins.bottom);
}

// --- Learning that a busy app answers again ----------------------------------
//
// A window that doesn't answer in time gets one WM_NULL through
// SendMessageCallback. The call returns at once; Windows calls back on this
// thread once the app has processed the message, however long that takes, and
// the callback posts WM_APP_WINDOW_ANSWERED so the WM thread retries what waited
// on the window (Placement::RetryAfterAnswer). Nothing runs while the app is
// busy, and an app Windows never marks hung is caught too. As Linux window
// managers' ping, but per window and only after a timeout. Callbacks arrive only
// while this thread retrieves messages, so none can outlive the WM thread.

// Answers one window's watch can retry before a placement goes through again.
// An app that answers each message, but always too slowly for a placement,
// would otherwise cost a timeout per answer forever.
inline constexpr unsigned kMaxAnswerRetries = 3;

static VOID CALLBACK OnWindowAnswered(HWND hwnd, UINT, ULONG_PTR, LRESULT) {
  PostThreadMessageW(GetCurrentThreadId(), WM_APP_WINDOW_ANSWERED, 0, reinterpret_cast<LPARAM>(hwnd));
}

// Watches for `hwnd`'s answer, which MultiWM just didn't get. Once per window
// until it answers, and not past kMaxAnswerRetries. WM thread only.
static void WatchForAnswer(HWND hwnd) {
  const DWORD wmThread = g_wm.threadId.load(std::memory_order_acquire);
  if (!hwnd || (wmThread && wmThread != GetCurrentThreadId()) ||
      GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
    return;
  }
  auto& lifecycle = g_wm.lifecycle;
  const auto retries = lifecycle.answerRetries.find(hwnd);
  if (retries != lifecycle.answerRetries.end() && retries->second >= kMaxAnswerRetries) return;
  if (!lifecycle.awaitingAnswer.insert(hwnd).second) return;
  if (!SendMessageCallbackW(hwnd, WM_NULL, 0, 0, OnWindowAnswered, 0)) lifecycle.awaitingAnswer.erase(hwnd);
}

// WM_GETMINMAXINFO can execute target-process window procedure code. Bound the
// synchronous query so a hung client cannot block the serialized WM actor. A
// failed probe remains unconstrained; a previously valid observation is retained
// by the evidence-merge path.
static WindowConstraints ProbeWindowConstraints(HWND hwnd) {
  ++Diagnostics::g_runtime.counters.constraintProbeAttempts;
  WindowConstraints constraints;

  if (!hwnd || !IsWindow(hwnd)) {
    constraints.lastProbeError = ERROR_INVALID_WINDOW_HANDLE;
    ++Diagnostics::g_runtime.counters.constraintProbeFailures;
    return constraints;
  }
  // A window of this thread gets the query as a direct call, which can't hang.
  if (GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId() && IsHungAppWindow(hwnd)) {
    constraints.lastProbeError = ERROR_TIMEOUT;
    ++Diagnostics::g_runtime.counters.constraintProbeTimeouts;
    WatchForAnswer(hwnd);
    return constraints;
  }

  HMONITOR monitor =
      MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  constraints.dpi = Platform::Monitors::GetMonitorEffectiveDpi(monitor);

  // The window answers in its own DPI units, and Windows does not convert the
  // reply for a sender with different awareness (measured: a DPI-unaware window
  // on a 200% monitor reports half its physical limits, to any sender). Offer
  // the defaults in the window's units too, as Windows does when it sends this
  // message, then scale everything to the monitor's physical pixels. For a
  // per-monitor-aware window both DPIs are equal and nothing is scaled.
  const UINT reportedWindowDpi = GetDpiForWindow(hwnd);
  const UINT windowDpi = reportedWindowDpi ? reportedWindowDpi : constraints.dpi;
  const SharedGeometry::TrackingDefaults defaults = SharedGeometry::DefaultTrackingLimits(windowDpi);
  MINMAXINFO mmi{};
  mmi.ptMinTrackSize = defaults.minimum;
  mmi.ptMaxTrackSize = defaults.maximum;

  DWORD_PTR result = 0;
  SetLastError(ERROR_SUCCESS);
  const LRESULT delivered =
      hwnd && IsWindow(hwnd)
          ? SendMessageTimeoutW(
                hwnd, WM_GETMINMAXINFO, 0,
                reinterpret_cast<LPARAM>(&mmi),
                SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                kAppResponseTimeoutMs, &result)
          : 0;
  if (!delivered) {
    DWORD error = GetLastError();
    if (error == ERROR_SUCCESS) error = ERROR_GEN_FAILURE;
    constraints.lastProbeError = error;
    if (error == ERROR_TIMEOUT) {
      ++Diagnostics::g_runtime.counters.constraintProbeTimeouts;
      WatchForAnswer(hwnd);
    } else {
      ++Diagnostics::g_runtime.counters.constraintProbeFailures;
    }
    return constraints;
  }

  constraints.valid = true;
  ++Diagnostics::g_runtime.counters.constraintProbeSuccesses;

  LONG decorationWidth = 0;
  LONG decorationHeight = 0;
  GetFrameDecorationSpan(
      hwnd, &decorationWidth, &decorationHeight);

  const auto frame = SharedGeometry::TrackingLimitsToFrame(
      mmi, defaults.minimum, defaults.maximum, windowDpi, constraints.dpi, decorationWidth, decorationHeight);
  constraints.minWidth = frame.minWidth;
  constraints.minHeight = frame.minHeight;
  constraints.maxWidth = frame.maxWidth;
  constraints.maxHeight = frame.maxHeight;

  return constraints;
}

// True when `hwnd`'s window rectangle is its monitor's size: how Chromium and
// similar apps look in fullscreen while Windows still reports them as restored.
// Size, not position (SharedGeometry::IsMonitorSized), so an app part-way
// through moving and sizing itself to its monitor is already fullscreen.
static bool CoversItsMonitor(HWND hwnd) {
  RECT windowRect{};
  if (!GetWindowRect(hwnd, &windowRect)) return false;
  HMONITOR monitor = MonitorFromRect(&windowRect, MONITOR_DEFAULTTONEAREST);
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  return monitor && GetMonitorInfoW(monitor, &monitorInfo) &&
         SharedGeometry::IsMonitorSized(windowRect, monitorInfo.rcMonitor);
}

// --- Ghost windows -------------------------------------------------------------
//
// About 5 s into an app's hang, DWM covers its window with a "ghost" (class Ghost,
// owned by dwm.exe) that the user can minimize, maximize, move or close. The app's
// own window doesn't change meanwhile: it still reads as visible and restored.
// When the app recovers, Windows destroys the ghost and copies its state to the
// window (measured on 26100: a ghost minimized while hung leaves the window
// restored until then). So while there is a ghost, the window's state is the
// ghost's. user32 exports the pairing by name; without the exports there is no
// ghost to follow and MultiWM behaves as before.

using GhostLookup = HWND(WINAPI*)(HWND);
struct GhostApi {
  GhostLookup ghostFromHung = nullptr;  // user32 GhostWindowFromHungWindow.
  GhostLookup hungFromGhost = nullptr;  // user32 HungWindowFromGhostWindow.
};

// The user32 exports, loaded once. Tests replace them.
static GhostApi& Ghosts() {
  static GhostApi api = [] {
    GhostApi loaded;
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
      loaded.ghostFromHung = reinterpret_cast<GhostLookup>(GetProcAddress(user32, "GhostWindowFromHungWindow"));
      loaded.hungFromGhost = reinterpret_cast<GhostLookup>(GetProcAddress(user32, "HungWindowFromGhostWindow"));
    }
    return loaded;
  }();
  return api;
}

// The ghost standing in for `hwnd` while its app is hung, or nullptr.
static HWND GhostWindowOf(HWND hwnd) {
  const GhostLookup lookup = Ghosts().ghostFromHung;
  const HWND ghost = lookup && hwnd ? lookup(hwnd) : nullptr;
  return ghost && ghost != hwnd && IsWindow(ghost) ? ghost : nullptr;
}

// The hung window `ghost` stands in for, or nullptr when it is no ghost.
static HWND HungWindowOfGhost(HWND ghost) {
  const GhostLookup lookup = Ghosts().hungFromGhost;
  const HWND hung = lookup && ghost ? lookup(ghost) : nullptr;
  return hung && hung != ghost && IsWindow(hung) ? hung : nullptr;
}

static bool GetDisplayedWindowFrameRect(HWND hwnd, RECT* frame) {
  const HWND ghost = GhostWindowOf(hwnd);
  return GetWindowFrameRect(ghost ? ghost : hwnd, frame);
}

// A ghost's state, read as GetPhysicalSuspensionReason reads a window's.
static SuspensionReason GhostSuspensionReason(HWND ghost) {
  if (IsIconic(ghost)) return SuspensionReason::Minimized;
  if (!IsWindowVisible(ghost)) return SuspensionReason::Hidden;
  return IsZoomed(ghost) || CoversItsMonitor(ghost) ? SuspensionReason::Maximized : SuspensionReason::None;
}

static SIZE GetRestoredGhostSize(HWND hwnd) {
  const HWND ghost = GhostWindowOf(hwnd);
  RECT frame{};
  if (!ghost || GhostSuspensionReason(ghost) != SuspensionReason::None ||
      !GetWindowFrameRect(ghost, &frame)) return {};
  const SIZE size{Layout::RectWidth(frame), Layout::RectHeight(frame)};
  return size.cx > 0 && size.cy > 0 ? size : SIZE{};
}

// MultiWM can't move a ghost: dwm.exe owns it and refuses SetWindowPos,
// MoveWindow, SetWindowPlacement and DeferWindowPos from other processes with
// ERROR_ACCESS_DENIED, even elevated, while messages still get through
// (measured on 26100). Only the ghost moves itself, when the user drags it.

static SuspensionReason GetPhysicalSuspensionReason(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) return SuspensionReason::None;
  if (IsIconic(hwnd)) return SuspensionReason::Minimized;
  // IsWindowVisible reads user-mode state; check it before the DWM cloak query so
  // the many invisible top-level HWNDs seen during EnumWindows skip that call.
  if (!IsWindowVisible(hwnd)) return SuspensionReason::Hidden;
  // While its app is hung, the window the user sees and acts on is its ghost.
  if (const HWND ghost = GhostWindowOf(hwnd)) return GhostSuspensionReason(ghost);
  // Fail open on purpose: a failed query (DWM restarting, or the window being
  // destroyed right now) reads as "not app-cloaked". Treating failure as Hidden
  // would suspend every tiled window while DWM is unavailable and collapse each
  // layout, then rebuild it. A briefly app-cloaked window being tiled is the
  // smaller harm, and the next settled pass corrects it. The overflow
  // destination scan (window_routing.h) differs deliberately: it is a trial
  // that can simply be retried, so there a failure means "incomplete".
  DWORD cloaked = 0;
  DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
  if (cloaked & DWM_CLOAKED_APP) return SuspensionReason::Hidden;
  if (IsZoomed(hwnd)) return SuspensionReason::Maximized;

  // Fullscreen and native maximize have identical suspend/save-slot/restore
  // semantics here.
  return CoversItsMonitor(hwnd) ? SuspensionReason::Maximized : SuspensionReason::None;
}

// True when `hwnd` can't take part in a layout right now: it is minimized,
// hidden, maximized or fullscreen (GetPhysicalSuspensionReason), or cloaked for
// any reason, which is how windows on other desktops look. One cloak query; a
// failed one reads as not cloaked, as in GetPhysicalSuspensionReason.
static bool IsSuspendedOrCloaked(HWND hwnd) {
  if (!hwnd || !IsWindow(hwnd)) return false;
  if (IsIconic(hwnd) || !IsWindowVisible(hwnd)) return true;
  DWORD cloaked = 0;
  DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
  if (cloaked) return true;
  if (const HWND ghost = GhostWindowOf(hwnd)) return GhostSuspensionReason(ghost) != SuspensionReason::None;
  return IsZoomed(hwnd) || CoversItsMonitor(hwnd);
}

// Workspace initialization needs a broader physical snapshot than normal layout
// participation. A visible top-level window can already belong to this workspace
// while minimized, maximized, or fullscreen, even though active collection
// correctly excludes it from placement.
static std::vector<HWND> CollectWorkspaceWindowsForInitialization(
    HMONITOR monitor, const GUID& desktopId) {
  std::vector<HWND> windows;
  if (!monitor) return windows;

  struct EnumContext {
    HMONITOR targetMonitor;
    GUID desktopId;
    std::vector<HWND>* windowList;
  } context = {monitor, desktopId, &windows};

  ++Diagnostics::g_runtime.counters.enumWindowsPasses;
  EnumWindows(
      [](HWND hwnd, LPARAM lParam) WINAPI -> BOOL {
        ++Diagnostics::g_runtime.counters.enumWindowsVisited;
        auto* ctx = reinterpret_cast<EnumContext*>(lParam);
        if (!IsWindowVisible(hwnd)) return TRUE;
        if (!WindowCanBeManaged(hwnd)) return TRUE;
        if (!IsWindowTrackedInAnyState(hwnd) && !IsWindowEnabled(hwnd)) return TRUE;

        // Monitor first: a local read, unlike the shell desktop query.
        if (GetWindowPhysicalMonitor(hwnd) != ctx->targetMonitor) {
          return TRUE;
        }

        GUID windowDesktop{};
        if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &windowDesktop) ||
            !IsEqualGUID(windowDesktop, ctx->desktopId)) {
          return TRUE;
        }

        ctx->windowList->push_back(hwnd);
        ++Diagnostics::g_runtime.counters.tileCandidatesCollected;
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&context));

  return windows;
}

static WindowRecord MakeWindowRecord(HWND hwnd, ManageState state = ManageState::Tiled) {
  WindowRecord record;
  record.hwnd = hwnd;
  record.state = state;

  if (hwnd) {
    GetWindowThreadProcessId(hwnd, &record.pid);
    LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
    LONG_PTR exStyle = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    record.canMove = (GetAncestor(hwnd, GA_ROOT) == hwnd) && !(style & WS_CHILD);
    record.canResize = (style & WS_SIZEBOX) != 0;
    record.topmost = (exStyle & WS_EX_TOPMOST) != 0;
    // No floating frame yet. The frame a window has when it is first recorded
    // is often a placeholder (shown at the system minimum, sized afterwards) or,
    // with the companion, already its tile. Its first float uses a rule's
    // Floating Size or the configured default (PlaceFloatingWindowByHint).
  }

  return record;
}

// Maps an event or foreground HWND to its active tile using only unambiguous
// HWND identity and ownership relationships.
HWND ResolveToTiledWindow(HWND hwnd, const std::vector<HWND>& candidates) {
  if (!hwnd || !IsWindow(hwnd)) return nullptr;

  if (Model::ContainsWindow(candidates, hwnd)) {
    return hwnd;
  }

  HWND rootOwner = GetAncestor(hwnd, GA_ROOTOWNER);
  if (rootOwner && Model::ContainsWindow(candidates, rootOwner)) {
    return rootOwner;
  }

  HWND owner = GetWindow(hwnd, GW_OWNER);
  while (owner) {
    if (Model::ContainsWindow(candidates, owner)) {
      return owner;
    }
    owner = GetWindow(owner, GW_OWNER);
  }

  return nullptr;
}

// Deferred reconciliation often needs snapshots for several monitors at once.
// Enumerate top-level HWNDs once and bucket each eligible window by monitor instead
// of repeating EnumWindows (and its DWM/VD checks) once per monitor.
static std::vector<std::vector<HWND>> CollectTileWindowsForMonitors(
    const std::vector<HMONITOR>& monitors, const GUID& desktopId) {
  std::vector<std::vector<HWND>> snapshots(monitors.size());
  if (monitors.empty()) return snapshots;

  struct EnumContext {
    const std::vector<HMONITOR>* monitors;
    GUID desktopId;
    std::vector<std::vector<HWND>>* snapshots;
  } context = {&monitors, desktopId, &snapshots};

  ++Diagnostics::g_runtime.counters.enumWindowsPasses;
  EnumWindows(
      [](HWND hwnd, LPARAM lParam) WINAPI -> BOOL {
        ++Diagnostics::g_runtime.counters.enumWindowsVisited;
        auto* ctx = reinterpret_cast<EnumContext*>(lParam);
        const HMONITOR monitor =
            GetCurrentManagedWindowMonitor(hwnd, &ctx->desktopId);
        if (!monitor) return TRUE;

        auto it = std::find(ctx->monitors->begin(), ctx->monitors->end(), monitor);
        if (it == ctx->monitors->end()) return TRUE;

        const size_t index = static_cast<size_t>(it - ctx->monitors->begin());
        (*ctx->snapshots)[index].push_back(hwnd);
        ++Diagnostics::g_runtime.counters.tileCandidatesCollected;
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&context));

  return snapshots;
}

// CollectTileWindowsForMonitors for one monitor.
static std::vector<HWND> CollectTileWindows(HMONITOR monitor, const GUID& desktopId) {
  if (!monitor) return {};
  return std::move(CollectTileWindowsForMonitors({monitor}, desktopId).front());
}

// Captures Win32 geometry/capability observations before the pure Workspace
// importer interprets them as ordering and layout weights.
static std::vector<WorkspaceGeometryItem> CaptureWorkspaceGeometry(
    const std::vector<HWND>& windows, HMONITOR monitor, const RECT& workArea) {
  std::vector<WorkspaceGeometryItem> items;
  items.reserve(windows.size());
  for (HWND hwnd : windows) {
    RECT rect{};
    if (!GetWindowFrameRect(hwnd, &rect) ||
        MonitorFromRect(&rect, MONITOR_DEFAULTTONULL) != monitor) {
      rect = workArea;
    }
    items.push_back({MakeWindowRecord(hwnd, ManageState::Tiled), rect});
  }
  return items;
}

bool IsWindowCloaked(HWND hwnd) {
  BOOL cloaked = FALSE;
  DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
  return cloaked;
}

// True for the Alt+Tab task switcher: Windows 11's (whose class Task View and
// some other shell views share), Windows 10's, or the classic one.
static bool IsTaskSwitcher(HWND hwnd) {
  static constexpr const wchar_t* kSwitcherClasses[] = {
      L"XamlExplorerHostIslandWindow", L"MultitaskingViewFrame", L"TaskSwitcherWnd"};
  wchar_t className[64];
  if (!hwnd || !GetClassNameW(hwnd, className, ARRAYSIZE(className))) return false;
  return std::ranges::any_of(kSwitcherClasses,
                             [&](const wchar_t* name) { return _wcsicmp(className, name) == 0; });
}

// A window arrow-key focus can reach, with the frame the user sees.
struct FocusableWindow {
  HWND hwnd;
  RECT frame;
};

// True, with its frame, when the user can see and focus `hwnd`: a visible,
// enabled, unminimized and uncloaked window on some monitor, not a child, tool
// or shell window. Owned windows such as dialogs count; a window a dialog
// disables doesn't, so focus reaches the dialog instead.
static bool IsFocusableWindow(HWND hwnd, RECT* frame) {
  if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || !IsWindowEnabled(hwnd) ||
      (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) || SharedRules::RejectToolOrShellWindow(hwnd) ||
      IsWindowCloaked(hwnd)) {
    return false;
  }
  return GetDisplayedWindowFrameRect(hwnd, frame) && !IsRectEmpty(frame) &&
         MonitorFromRect(frame, MONITOR_DEFAULTTONULL) != nullptr;
}

// Every window the user can focus on the current desktop (other desktops'
// windows are cloaked), topmost first.
static std::vector<FocusableWindow> FocusableWindows() {
  std::vector<FocusableWindow> windows;
  EnumWindows(
      [](HWND hwnd, LPARAM parameter) WINAPI -> BOOL {
        RECT frame{};
        if (IsFocusableWindow(hwnd, &frame)) {
          reinterpret_cast<std::vector<FocusableWindow>*>(parameter)->push_back({hwnd, frame});
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&windows));
  return windows;
}

static bool IsWindowTrackedInAnyState(HWND hwnd) {
  // Exact HWND identity only; child/owned lifecycle events do not inherit the
  // managed state of their top-level/root-owner window.
  return g_workspaces.IsTracked(hwnd);
}

static bool ContainsInsensitive(const std::wstring& text, const std::wstring& needle) {
  return SharedRules::ContainsInsensitive(text, needle);
}

// Each window's app file name, by HWND and process ID (an HWND value can come
// back for another process). A window's app never changes, so rules that ask
// again skip the OpenProcess. Forgotten when the window is destroyed, and
// cleared whole past kMaxCachedProcessNames in case a destroy was missed.
// Locked: the name is asked for from more than one thread.
struct ProcessNameCache {
  SRWLOCK lock = SRWLOCK_INIT;
  std::unordered_map<HWND, std::pair<DWORD, std::wstring>> names;
};
static ProcessNameCache g_processNames;
static constexpr size_t kMaxCachedProcessNames = 4096;

static std::wstring GetWindowProcessName(HWND hwnd) {
  DWORD pid = 0;
  GetWindowThreadProcessId(hwnd, &pid);
  if (!pid) return {};

  AcquireSRWLockShared(&g_processNames.lock);
  const auto cached = g_processNames.names.find(hwnd);
  std::optional<std::wstring> known;
  if (cached != g_processNames.names.end() && cached->second.first == pid) known = cached->second.second;
  ReleaseSRWLockShared(&g_processNames.lock);
  if (known) return *known;

  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return {};
  std::wstring result = SharedRules::ProcessImageFileName(process);
  CloseHandle(process);
  if (result.empty()) return result;  // Not kept: a later read may succeed.

  AcquireSRWLockExclusive(&g_processNames.lock);
  if (g_processNames.names.size() >= kMaxCachedProcessNames) g_processNames.names.clear();
  g_processNames.names[hwnd] = {pid, result};
  ReleaseSRWLockExclusive(&g_processNames.lock);
  return result;
}

static void ForgetWindowProcessName(HWND hwnd) {
  AcquireSRWLockExclusive(&g_processNames.lock);
  g_processNames.names.erase(hwnd);
  ReleaseSRWLockExclusive(&g_processNames.lock);
}

// The first configured rule with `treatment` that matches `hwnd`, or nullptr.
// The matching itself is shared with the companion mod (shared/window_rules.h),
// so both mods classify a window the same way.
// This overload takes the window's facts: reuse one LazyWindowFacts for several
// treatments of the same window so its class, title and process name (which can
// cost an OpenProcess) are each read at most once.
static const WindowRule* FindMatchingWindowRule(
    SharedRules::LazyWindowFacts& facts, WindowRuleTreatment treatment) {
  if (!facts.Window() || g_settings.windowRules.empty()) return nullptr;
  return SharedRules::FindFirstMatchingRule(g_settings.windowRules, treatment, facts);
}

static const WindowRule* FindMatchingWindowRule(
    HWND hwnd, WindowRuleTreatment treatment) {
  SharedRules::LazyWindowFacts facts(hwnd, GetWindowProcessName);
  return FindMatchingWindowRule(facts, treatment);
}

// Discovery waits for initial placement before assigning workspace ownership. Explicit
// admission bypasses this policy and overrides pending initial placement.
static bool IsWindowAwaitingInitialPlacement(HWND hwnd) {
  return g_wm.routing.ready &&
         (g_wm.routing.pending.count(hwnd) ||
          (!g_wm.routing.evaluated.count(hwnd) &&
           FindMatchingWindowRule(hwnd, WindowRuleTreatment::InitialPlacement)));
}

static bool HasMonitorPlacementRule(HWND hwnd) {
  const WindowRule* rule = FindMatchingWindowRule(hwnd, WindowRuleTreatment::InitialPlacement);
  return rule && (rule->monitor != RuleMonitor::Any || !rule->monitorId.empty());
}

static bool IsWindowExcludedByRules(HWND hwnd) {
  return FindMatchingWindowRule(hwnd, WindowRuleTreatment::Exclude) != nullptr;
}

static bool ShouldWindowAlwaysFloat(HWND hwnd) {
  return FindMatchingWindowRule(
             hwnd, WindowRuleTreatment::AlwaysFloating) != nullptr;
}

static bool ShouldWindowStartFloating(SharedRules::LazyWindowFacts& facts, bool* alwaysFloating) {
  const bool always = FindMatchingWindowRule(facts, WindowRuleTreatment::AlwaysFloating) != nullptr;
  if (alwaysFloating) *alwaysFloating = always;
  return always || SharedRules::FloatsAtDiscovery(g_settings.windowRules, facts);
}

static bool ShouldWindowStartFloating(HWND hwnd, bool* alwaysFloating = nullptr) {
  SharedRules::LazyWindowFacts facts(hwnd, GetWindowProcessName);
  return ShouldWindowStartFloating(facts, alwaysFloating);
}

// Applies stable structural and exclusion policy only; visibility, show state,
// desktop, and monitor participation are checked separately. Tracked windows
// tolerate a temporarily missing resize style so transient app UI cannot evict them.
static bool WindowCanBeManaged(HWND hwnd, bool allowFixedSize) {
  if (!hwnd) return false;

  // Reject structurally ineligible HWNDs before evaluating configurable exclusion
  // rules. Process-name exclusions can require OpenProcess/QueryFullProcessImageName,
  // so there is no reason to pay that cost for tool/owned/child windows.
  if (SharedRules::RejectNonTopLevel(hwnd)) return false;
  SharedRules::LazyWindowFacts facts(hwnd, GetWindowProcessName);

  // window could temporarily lose its WS_SizeBox.
  // (example: Office save/discard dialog)
  // A Float action is also an explicit Automatic-mode admission
  // policy for naturally fixed-size top-level windows. Always Float is also
  // eligible during explicit Manual admission; centering never resizes either.
  if (!allowFixedSize && !(GetWindowLongPtr(hwnd, GWL_STYLE) & WS_SIZEBOX) &&
      !IsWindowTrackedInAnyState(hwnd)) {
    bool alwaysFloating = false;
    const bool startsFloating = ShouldWindowStartFloating(facts, &alwaysFloating);
    if (!alwaysFloating && !(RuntimeLifecycle::IsAutomaticMode() && startsFloating)) return false;
  }

  if (SharedRules::RejectToolOrShellWindow(hwnd)) return false;
  return !FindMatchingWindowRule(facts, WindowRuleTreatment::Exclude);
}

// Returns the monitor on which an HWND can actively participate right now.
// A null result means the window is not currently tile-eligible.
static HMONITOR GetCurrentManagedWindowMonitor(
    HWND hwnd, const GUID* expectedDesktop) {
  // window might become temporarily disabled
  // (example: VSCode unstaged commit dialog)
  if (!IsWindowTrackedInAnyState(hwnd) && !IsWindowEnabled(hwnd)) return nullptr;

  // Minimized, hidden, maximized, and fullscreen windows are not active layout
  // participants. Their logical records retain enough state to restore in place.
  if (GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None) return nullptr;
  if (!WindowCanBeManaged(hwnd)) return nullptr;
  if (IsWindowCloaked(hwnd)) return nullptr;

  // Virtual desktop filter: other desktops' windows may not yet be cloaked
  // at the moment we enumerate (race between uncloak/cloak during switch).
  // Fail closed when the desktop predicate is temporarily unavailable; the
  // centralized runtime-maintenance path will recover the COM service and retry.
  // A pin is visible on the current desktop but has no desktop of its own.
  GUID currentDesktop{};
  if (!expectedDesktop) {
    if (!Platform::VirtualDesktop::GetCurrentDesktopId(&currentDesktop)) return nullptr;
    expectedDesktop = &currentDesktop;
  }
  if (!Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, *expectedDesktop)) return nullptr;

  return GetWindowPhysicalMonitor(hwnd);
}

// Positions one observed HWND without mutating logical workspace state. The
// resulting value object is folded into Workspace separately.
// WM thread only. Input/output frames are physical screen pixels. A non-success
// result can follow an issued native placement; inspect placementIssued and the
// observed frame rather than assuming failure left the HWND untouched.
// `limitsQuery`: the window's size-limit report (ProbeWindowConstraints) asked
// just before, for this placement. It stands in for the responsiveness check, so
// a resize costs one message to the app: a report that came back proves the app
// answers, and one that timed out makes the placement Unresponsive.
static PlacementObservation PlaceWindowChecked(
    HWND hwnd, bool canMove, const RECT& targetRect,
    bool positionOnly = false, const WindowConstraints* limitsQuery = nullptr) {
  ++Diagnostics::g_runtime.counters.placementChecks;
  PlacementObservation observation;
  observation.requested = targetRect;

  auto finish = [&](PlacementResult result) {
    observation.result = result;
    switch (result) {
      case PlacementResult::Success:
        ++Diagnostics::g_runtime.counters.placementSuccess;
        break;
      case PlacementResult::SuppressedByPhysicalState:
        ++Diagnostics::g_runtime.counters.placementSuppressedByPhysicalState;
        break;
      case PlacementResult::AdjustedByWindow:
        ++Diagnostics::g_runtime.counters.placementAdjusted;
        break;
      case PlacementResult::AccessDenied:
        ++Diagnostics::g_runtime.counters.placementAccessDenied;
        break;
      case PlacementResult::Refused:
        ++Diagnostics::g_runtime.counters.placementRefused;
        break;
      case PlacementResult::Dead:
        ++Diagnostics::g_runtime.counters.placementDead;
        break;
      case PlacementResult::Unresponsive:
        ++Diagnostics::g_runtime.counters.placementUnresponsive;
        break;
    }
    if (result == PlacementResult::Unresponsive) {
      WatchForAnswer(hwnd);
    } else if (result == PlacementResult::Success || result == PlacementResult::AdjustedByWindow) {
      g_wm.lifecycle.answerRetries.erase(hwnd);  // It answers placements again.
    }
    if (result != PlacementResult::Success &&
        result != PlacementResult::SuppressedByPhysicalState) {
      Diagnostics::RecordEvent(
          L"placement result=%d hwnd=%p target=[%ld,%ld,%ld,%ld]",
          static_cast<int>(result), hwnd, targetRect.left, targetRect.top,
          targetRect.right, targetRect.bottom);
    }
    return observation;
  };

  if (!hwnd || !IsWindow(hwnd)) {
    ++Diagnostics::g_runtime.counters.placementPreflightStops;
    return finish(PlacementResult::Dead);
  }
  if (!canMove) {
    ++Diagnostics::g_runtime.counters.placementPreflightStops;
    return finish(PlacementResult::Refused);
  }
  RECT currentFrame{};
  if (GetWindowFrameRect(hwnd, &currentFrame)) {
    observation.observed = currentFrame;
    if (Layout::RectsNear(currentFrame, targetRect)) {
      ++Diagnostics::g_runtime.counters.placementNoOps;
      return finish(PlacementResult::Success);
    }
  }

  RECT windowRect{}, extendedFrame{};
  LONG offsetLeft = 0, offsetTop = 0, offsetRight = 0, offsetBottom = 0;
  if (GetWindowRect(hwnd, &windowRect) &&
      SUCCEEDED(DwmGetWindowAttribute(
          hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extendedFrame, sizeof(extendedFrame)))) {
    offsetLeft = extendedFrame.left - windowRect.left;
    offsetTop = extendedFrame.top - windowRect.top;
    offsetRight = windowRect.right - extendedFrame.right;
    offsetBottom = windowRect.bottom - extendedFrame.bottom;
  }

  // IsHungAppWindow lags behind a stopped message pump. Check that a foreign
  // thread answers before attempting a placement that can call into that thread.
  DWORD processId = 0;
  const DWORD windowThread = GetWindowThreadProcessId(hwnd, &processId);
  if (!windowThread) {
    ++Diagnostics::g_runtime.counters.placementPreflightStops;
    return finish(PlacementResult::Dead);
  }
  if (windowThread != GetCurrentThreadId()) {
    bool responds = false;
    DWORD probeError = ERROR_SUCCESS;
    if (limitsQuery) {
      responds = limitsQuery->valid;
      probeError = limitsQuery->lastProbeError;
    } else {
      const bool hung = IsHungAppWindow(hwnd);
      DWORD_PTR ignored = 0;
      SetLastError(ERROR_SUCCESS);
      responds = !hung &&
          SendMessageTimeoutW(hwnd, WM_NULL, 0, 0,
                              SMTO_ABORTIFHUNG | SMTO_BLOCK | SMTO_ERRORONEXIT,
                              kAppResponseTimeoutMs, &ignored);
      probeError = GetLastError();
    }
    const bool sameWindow = IsSameLiveWindow(hwnd, processId);
    if (!sameWindow || !responds) {
      ++Diagnostics::g_runtime.counters.placementPreflightStops;
      if (!sameWindow) return finish(PlacementResult::Dead);
      return finish(probeError == ERROR_ACCESS_DENIED ? PlacementResult::AccessDenied
                                                     : PlacementResult::Unresponsive);
    }
  }

  // Close the final physical-state race at the actual mutation boundary. The
  // application can maximize/fullscreen/minimize itself after arrangement's
  // earlier eligibility check but before this SetWindowPos. Treat that transition
  // as a benign suppressed placement, never as refusal/nonconformance.
  if (IsSuspendedOrCloaked(hwnd)) {
    ++Diagnostics::g_runtime.counters.placementPreflightStops;
    return finish(PlacementResult::SuppressedByPhysicalState);
  }

  SetLastError(ERROR_SUCCESS);
  ++Diagnostics::g_runtime.counters.setWindowPosCalls;
  observation.placementIssued = true;
  BOOL placed = SetWindowPos(
      hwnd, nullptr,
      targetRect.left - offsetLeft,
      targetRect.top - offsetTop,
      positionOnly
          ? 0
          : targetRect.right - targetRect.left + offsetLeft + offsetRight,
      positionOnly
          ? 0
          : targetRect.bottom - targetRect.top + offsetTop + offsetBottom,
      SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE |
          SWP_NOSENDCHANGING | (positionOnly ? SWP_NOSIZE : 0));
  if (!placed) {
    const DWORD error = GetLastError();
    return finish(error == ERROR_ACCESS_DENIED
                      ? PlacementResult::AccessDenied
                      : PlacementResult::Refused);
  }

  RECT observed{};
  if (!GetWindowFrameRect(hwnd, &observed)) {
    return finish(IsWindow(hwnd) ? PlacementResult::Refused
                                 : PlacementResult::Dead);
  }

  observation.observed = observed;
  return finish(Layout::RectsNear(observed, targetRect)
                    ? PlacementResult::Success
                    : PlacementResult::AdjustedByWindow);
}

// Uses aggregate work-area coverage as a coarse guard against learning arbitrary
// floating geometry as an authoritative tiled layout.
static bool SnapshotLooksTiled(const std::vector<HWND>& windows, const RECT& workArea) {
  if (windows.empty()) return false;
  const long long workAreaArea = Layout::RectAreaLL(workArea);
  long long sumArea = 0;
  for (HWND w : windows) sumArea += WindowAreaOnWorkArea(w, workArea);
  const long long lo = (workAreaArea * 85) / 100;
  const long long hi = (windows.size() <= 2) ? (workAreaArea * 115) / 100 : (workAreaArea * 105) / 100;
  return sumArea >= lo && sumArea <= hi;
}

} // namespace Platform::Windows
