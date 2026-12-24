// Native monitor identity, DPI and workspace metrics.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Platform::Monitors {

static void ClearMonitorIdentityCache() {
  g_monitorIdentityCache.clear();
}

static bool IsLiveMonitorHandle(HMONITOR monitor) {
  if (!monitor) return false;
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  return GetMonitorInfoW(monitor, &monitorInfo) != FALSE;
}

static bool GetOverlayWorkArea(HMONITOR monitor, RECT* outRect) {
  if (!monitor || !outRect) return false;
  MONITORINFO monitorInfo = {sizeof(monitorInfo)};
  if (!GetMonitorInfoW(monitor, &monitorInfo)) return false;
  // The work area can cover the monitor when the taskbar auto-hides.
  *outRect = SharedGeometry::KeepTilesOffWholeMonitor(monitorInfo.rcWork, monitorInfo.rcMonitor);
  return !IsRectEmpty(outRect);
}

static UINT GetMonitorEffectiveDpi(HMONITOR monitor) {
  if (!IsLiveMonitorHandle(monitor)) return 96;

  using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
  using GetScaleFactorForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int*);
  struct DpiApis {
    GetDpiForMonitorFn getDpi = nullptr;
    GetScaleFactorForMonitorFn getScale = nullptr;
  };
  static const DpiApis apis = [] {
    DpiApis result;
    HMODULE shcore = LoadLibraryExW(
        L"Shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (shcore) {
      result.getDpi = reinterpret_cast<GetDpiForMonitorFn>(
          GetProcAddress(shcore, "GetDpiForMonitor"));
      result.getScale = reinterpret_cast<GetScaleFactorForMonitorFn>(
          GetProcAddress(shcore, "GetScaleFactorForMonitor"));
    }
    return result;
  }();

  UINT dpiX = 96;
  UINT dpiY = 96;
  // MDT_EFFECTIVE_DPI == 0. Keep the enum types local so no Shcore import
  // library is required. DPI is observed fresh at the operation boundary.
  const bool haveDpi = apis.getDpi &&
      SUCCEEDED(apis.getDpi(monitor, 0, &dpiX, &dpiY)) && dpiX;

  // Also correct a virtualized 96-DPI result when the host process awareness
  // differs from this per-monitor-aware WM thread.
  int scalePercent = 100;
  const bool haveScale = apis.getScale &&
      SUCCEEDED(apis.getScale(monitor, &scalePercent)) && scalePercent > 0;
  if (haveScale && (!haveDpi || (dpiX == 96 && scalePercent != 100))) {
    return static_cast<UINT>(MulDiv(96, scalePercent, 100));
  }
  return haveDpi ? dpiX : 96;
}

// Monitor targeting policy is intentionally explicit:
// - workspace-level user commands follow the cursor, because this mod doesn't
//   maintain a separate WM "focused monitor" state;
// - window-level commands derive ownership from the focused HWND itself;
// - passive UI refreshes use the foreground window's monitor.
static HMONITOR GetCursorMonitor() {
  POINT cursorPos{};
  if (!GetCursorPos(&cursorPos)) return nullptr;
  return MonitorFromPoint(cursorPos, MONITOR_DEFAULTTONEAREST);
}

static HMONITOR GetForegroundMonitor(HWND foregroundWindow = Platform::Windows::ReadForegroundWindow()) {
  return foregroundWindow ? Platform::Windows::GetWindowPhysicalMonitor(foregroundWindow) : nullptr;
}

// Passive UI refreshes: the foreground window's monitor, else the cursor's.
static HMONITOR GetForegroundOrCursorMonitor(HWND foregroundWindow = Platform::Windows::ReadForegroundWindow()) {
  HMONITOR monitor = GetForegroundMonitor(foregroundWindow);
  return monitor ? monitor : GetCursorMonitor();
}

static HMONITOR GetWorkspaceCommandMonitor() {
  HMONITOR monitor = GetCursorMonitor();
  return monitor ? monitor : GetForegroundMonitor();
}

// Resolves a monitor on the current virtual desktop to its workspace key.
static bool GetCurrentWorkspaceKey(
    HMONITOR monitor, DesktopMonitorKey* outKey) {
  if (!outKey || !IsLiveMonitorHandle(monitor)) return false;
  // Never collapse separate desktops into a zero-GUID workspace when the
  // private API is temporarily unavailable; let the caller retry after recovery.
  if (g_wm.desktop.state != ReconciledDesktopState::Settled &&
      !Platform::VirtualDesktop::InitializeVirtualDesktopAPI()) {
    return false;
  }
  GUID desktopId{};
  return RuntimeLifecycle::GetActiveDesktopId(&desktopId) &&
         DesktopMonitorKey::FromHMonitor(desktopId, monitor, outKey);
}

struct WorkspaceMetrics {
  RECT workArea{};
  UINT dpi = 96;
  LONG gap = 0;
};

// Moves in the edge of `workArea` that a taskbar shows at, so tiles stay clear
// of it when it slides out. The bar's window, seen where it is now, decides
// everything:
// - its edge is the monitor edge that needs the smallest cut to clear it, so a
//   bar floating off the edge, or on an edge a taskbar mod moved it to, counts
//   once, at the edge it shows at;
// - the cut reaches the bar's inner side, but is never less than its thickness,
//   for a bar that hides by sliding off screen (taskbar mods move it, leaving
//   a sliver or nothing);
// - the work area only shrinks, so a taskbar that doesn't auto-hide, which
//   Windows already keeps out of the work area, changes nothing;
// - no cut is more than half the monitor;
// - a bar counts on the monitor it overlaps. One slid wholly off screen
//   (`onAnyMonitor` false) counts on the monitor it lies just past: the
//   monitor a hidden bar is mostly on is the wrong one to ask.
static void ClipAutoHideBar(const RECT& barRect, const RECT& monitorRect, bool onAnyMonitor, RECT* workArea) {
  const LONG width = barRect.right - barRect.left;
  const LONG height = barRect.bottom - barRect.top;
  if (width <= 0 || height <= 0) return;
  const LONG monitorWidth = monitorRect.right - monitorRect.left;
  const LONG monitorHeight = monitorRect.bottom - monitorRect.top;
  const LONG cuts[] = {barRect.right - monitorRect.left, barRect.bottom - monitorRect.top,
                       monitorRect.right - barRect.left, monitorRect.bottom - barRect.top};
  const auto edge = std::min_element(std::begin(cuts), std::end(cuts)) - std::begin(cuts);
  const bool vertical = edge == 0 || edge == 2;
  const LONG thickness = vertical ? width : height;
  RECT onMonitor{};
  if (!IntersectRect(&onMonitor, &barRect, &monitorRect)) {
    // Off this monitor: only a bar on no monitor, lying along this edge
    // within its thickness, counts.
    const bool alongEdge = vertical
        ? std::min(barRect.bottom, monitorRect.bottom) > std::max(barRect.top, monitorRect.top)
        : std::min(barRect.right, monitorRect.right) > std::max(barRect.left, monitorRect.left);
    if (onAnyMonitor || !alongEdge || cuts[edge] < -thickness) return;
  }
  const LONG cut = std::min(std::max(cuts[edge], thickness), (vertical ? monitorWidth : monitorHeight) / 2);
  switch (edge) {
    case 0: workArea->left = std::max(workArea->left, monitorRect.left + cut); break;
    case 1: workArea->top = std::max(workArea->top, monitorRect.top + cut); break;
    case 2: workArea->right = std::min(workArea->right, monitorRect.right - cut); break;
    default: workArea->bottom = std::min(workArea->bottom, monitorRect.bottom - cut); break;
  }
}

// The main taskbar's window class, and each other monitor's.
inline constexpr const wchar_t* kTaskbarClasses[] = {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd"};

static bool IsTaskbarWindow(HWND hwnd) {
  wchar_t className[32];
  if (!hwnd || !GetClassNameW(hwnd, className, ARRAYSIZE(className))) return false;
  return std::ranges::any_of(kTaskbarClasses, [&](const wchar_t* name) { return wcscmp(className, name) == 0; });
}

// Clips `bars` out of `workArea` of the monitor at `monitorRect`, one of
// `monitors` (ClipAutoHideBar). A bar over the edge this monitor shares with
// another can be either one's: hidden, the bar of the monitor above shows as a
// sliver there and lies over the monitor below, just as the lower one's own bar
// would. Each monitor has one bar, so it is the other monitor's when this one
// has a bar of its own, lying on no other monitor. Otherwise it is clipped
// from both.
static void ClipAutoHideBars(const std::vector<RECT>& bars, const std::vector<RECT>& monitors,
                             const RECT& monitorRect, RECT* workArea) {
  auto overlaps = [](const RECT& a, const RECT& b) {
    RECT common{};
    return IntersectRect(&common, &a, &b) != FALSE;
  };
  auto onOtherMonitor = [&](const RECT& bar) {
    return std::ranges::any_of(monitors, [&](const RECT& monitor) {
      return !EqualRect(&monitor, &monitorRect) && overlaps(bar, monitor);
    });
  };
  const bool hasOwnBar = std::ranges::any_of(
      bars, [&](const RECT& bar) { return overlaps(bar, monitorRect) && !onOtherMonitor(bar); });
  for (const RECT& bar : bars) {
    const bool onThisMonitor = overlaps(bar, monitorRect);
    if (onThisMonitor && hasOwnBar && onOtherMonitor(bar)) continue;
    ClipAutoHideBar(bar, monitorRect, onThisMonitor || onOtherMonitor(bar), workArea);
  }
}

// The taskbars' window rectangles now. They are found by class, as Explorer's
// answers about auto-hidden bars can be wrong (the same bar for any monitor and
// edge), stale, or empty, and asking runs a nested message loop on this thread.
// A bar hidden from view (cloaked, as "Disable taskbar per monitor" does) never
// shows, so it is skipped.
static std::vector<RECT> FindTaskbars() {
  std::vector<RECT> bars;
  for (const wchar_t* taskbarClass : kTaskbarClasses) {
    for (HWND bar = nullptr; (bar = FindWindowExW(nullptr, bar, taskbarClass, nullptr)) != nullptr;) {
      DWORD cloaked = 0;
      RECT barRect{};
      if (!IsWindowVisible(bar) ||
          (SUCCEEDED(DwmGetWindowAttribute(bar, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) ||
          !GetWindowRect(bar, &barRect)) {
        continue;
      }
      bars.push_back(barRect);
    }
  }
  return bars;
}

struct LiveMonitors {
  std::vector<HMONITOR> handles;
  std::vector<RECT> rects;
};

static LiveMonitors EnumLiveMonitors() {
  LiveMonitors monitors;
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT rect, LPARAM data) WINAPI -> BOOL {
    auto* live = reinterpret_cast<LiveMonitors*>(data);
    live->handles.push_back(monitor);
    live->rects.push_back(*rect);
    return TRUE;
  }, reinterpret_cast<LPARAM>(&monitors));
  return monitors;
}

// How far in from each edge of the monitor at `monitorRect`, one of `monitors`,
// `bars` reach (ClipAutoHideBars): 0 at an edge with none.
static RECT MeasureTaskbarCuts(const std::vector<RECT>& bars, const std::vector<RECT>& monitors,
                               const RECT& monitorRect) {
  RECT work = monitorRect;
  ClipAutoHideBars(bars, monitors, monitorRect, &work);
  return {work.left - monitorRect.left, work.top - monitorRect.top, monitorRect.right - work.right,
          monitorRect.bottom - work.bottom};
}

// Takes the bars seen on a monitor now (`seen`, from MeasureTaskbarCuts) into
// its dock. True when the dock's cuts changed:
// - no bar seen keeps the dock: a bar hidden, cloaked or gone far off screen,
//   as in games, still docks where it did;
// - bars seen at other edges (moved) replace it, and so do any bars seen once
//   it is stale;
// - otherwise each edge keeps the larger cut, so a floating bar's gap, seen
//   only while it shows, outlasts its slides.
static bool MergeTaskbarDock(TaskbarDock* dock, const RECT& seen) {
  auto edges = [](const RECT& cuts) {
    return std::array{cuts.left > 0, cuts.top > 0, cuts.right > 0, cuts.bottom > 0};
  };
  if (edges(seen) == std::array<bool, 4>{}) return false;
  RECT cuts = seen;
  if (!dock->stale && edges(seen) == edges(dock->cuts)) {
    cuts = {std::max(seen.left, dock->cuts.left), std::max(seen.top, dock->cuts.top),
            std::max(seen.right, dock->cuts.right), std::max(seen.bottom, dock->cuts.bottom)};
  }
  dock->stale = false;
  if (EqualRect(&cuts, &dock->cuts)) return false;
  dock->cuts = cuts;
  return true;
}

// Measures every monitor's taskbars into its dock (MergeTaskbarDock), and
// forgets the docks of monitors gone. True when a dock changed, so tiles must
// be laid out again.
static bool ObserveTaskbarDocks() {
  const std::vector<RECT> bars = FindTaskbars();
  const LiveMonitors monitors = EnumLiveMonitors();
  bool changed = false;
  std::vector<TaskbarDock> docks;
  for (size_t i = 0; i < monitors.handles.size(); ++i) {
    const auto known = std::ranges::find(g_taskbarDocks, monitors.handles[i], &TaskbarDock::monitor);
    TaskbarDock dock = known != g_taskbarDocks.end() ? *known : TaskbarDock{monitors.handles[i]};
    changed |= MergeTaskbarDock(&dock, MeasureTaskbarCuts(bars, monitors.rects, monitors.rects[i]));
    docks.push_back(dock);
  }
  g_taskbarDocks = std::move(docks);
  return changed;
}

// A display, work-area or shell change can leave a bar thinner or gone: the
// next bars seen replace the docks whole. Until then they stay.
static void MarkTaskbarDocksStale() {
  for (TaskbarDock& dock : g_taskbarDocks) dock.stale = true;
}

// How far in from each edge of `monitor` its taskbars dock. A monitor not yet
// seen is measured now; only taskbar events measure it again
// (ObserveTaskbarDocks).
static RECT TaskbarDockCuts(HMONITOR monitor, const RECT& monitorRect) {
  const auto known = std::ranges::find(g_taskbarDocks, monitor, &TaskbarDock::monitor);
  if (known != g_taskbarDocks.end()) return known->cuts;
  TaskbarDock dock{monitor};
  MergeTaskbarDock(&dock, MeasureTaskbarCuts(FindTaskbars(), EnumLiveMonitors().rects, monitorRect));
  g_taskbarDocks.push_back(dock);
  return dock.cuts;
}

static bool GetWorkspaceMetrics(HMONITOR monitor, WorkspaceMetrics* out) {
  if (!monitor || !out) return false;

  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  if (!GetMonitorInfoW(monitor, &monitorInfo)) return false;
  RECT monitorWork = monitorInfo.rcWork;
  if (g_settings.autoHideTaskbarSpace) {
    // Only shrinks it: Windows already keeps a bar that doesn't auto-hide out.
    const RECT& monitorRect = monitorInfo.rcMonitor;
    const RECT cuts = TaskbarDockCuts(monitor, monitorRect);
    monitorWork.left = std::max(monitorWork.left, monitorRect.left + cuts.left);
    monitorWork.top = std::max(monitorWork.top, monitorRect.top + cuts.top);
    monitorWork.right = std::min(monitorWork.right, monitorRect.right - cuts.right);
    monitorWork.bottom = std::min(monitorWork.bottom, monitorRect.bottom - cuts.bottom);
  }

  const UINT dpi = GetMonitorEffectiveDpi(monitor);
  const WorkspaceInsets insets{
        SharedGeometry::ScaleDip(g_settings.insetsDip.left, dpi),
        SharedGeometry::ScaleDip(g_settings.insetsDip.top, dpi),
        SharedGeometry::ScaleDip(g_settings.insetsDip.right, dpi),
        SharedGeometry::ScaleDip(g_settings.insetsDip.bottom, dpi)};
  // A lone tile must never look fullscreen (SharedGeometry::KeepTilesOffWholeMonitor).
  const RECT workArea = SharedGeometry::KeepTilesOffWholeMonitor(
      {monitorWork.left + insets.left, monitorWork.top + insets.top, monitorWork.right - insets.right,
       monitorWork.bottom - insets.bottom},
      monitorInfo.rcMonitor);
  if (workArea.right <= workArea.left || workArea.bottom <= workArea.top) {
    return false;
  }

  out->workArea = workArea;
  out->dpi = dpi;
  out->gap = SharedGeometry::ScaleDip(g_settings.gapDip, dpi);
  return true;
}

static bool GetWorkspaceWorkArea(HMONITOR monitor, RECT* outWorkArea) {
  if (!outWorkArea) return false;
  WorkspaceMetrics metrics;
  if (!GetWorkspaceMetrics(monitor, &metrics)) return false;
  *outWorkArea = metrics.workArea;
  return true;
}

} // namespace Platform::Monitors

// The user's last keyboard or mouse input. Automatic moves record this tick when
// they start and give way if the user acts before they finish.
namespace Platform::Input {

// The tick of the user's last input, or no value when Windows can't say.
static std::optional<DWORD> LastInputTick() {
  LASTINPUTINFO input{sizeof(input)};
  if (!GetLastInputInfo(&input)) return std::nullopt;
  return input.dwTime;
}

// True when Windows reports no user input since `inputTickMs` was read. A failed
// query counts as input.
static bool NoInputSince(DWORD inputTickMs) {
  const std::optional<DWORD> tick = LastInputTick();
  return tick && *tick == inputTickMs;
}

}  // namespace Platform::Input

namespace Model {

bool MonitorId::FromHMonitor(HMONITOR monitor, MonitorId* out) {
  if (!out || !Platform::Monitors::IsLiveMonitorHandle(monitor)) return false;

  auto cached = std::find_if(
      Platform::Monitors::g_monitorIdentityCache.begin(), Platform::Monitors::g_monitorIdentityCache.end(),
      [&](const Platform::Monitors::MonitorIdentityCacheEntry& entry) {
        return entry.monitor == monitor;
      });
  if (cached != Platform::Monitors::g_monitorIdentityCache.end()) {
    *out = cached->id;
    return true;
  }

  MONITORINFOEXW monitorInfo{};
  monitorInfo.cbSize = sizeof(monitorInfo);
  if (!GetMonitorInfoW(
          monitor, reinterpret_cast<MONITORINFO*>(&monitorInfo))) {
    return false;
  }

  // This is the same stable display-interface identity source used by FancyWM:
  // map the current GDI display name (\\.\DISPLAYn) to the monitor device
  // interface exposed by EnumDisplayDevices + EDD_GET_DEVICE_INTERFACE_NAME.
  DISPLAY_DEVICEW device{};
  device.cb = sizeof(device);
  std::wstring identity;
  if (EnumDisplayDevicesW(
          monitorInfo.szDevice, 0, &device, EDD_GET_DEVICE_INTERFACE_NAME) &&
      device.DeviceID[0]) {
    identity = L"IFACE:";
    identity += device.DeviceID;
  } else if (monitorInfo.szDevice[0]) {
    // Compatibility fallback only. Normal physical monitors should have an
    // interface ID; retaining the GDI name is preferable to disabling tiling on
    // unusual virtual/RDP display providers that don't expose one.
    identity = L"GDI:";
    identity += monitorInfo.szDevice;
  } else {
    return false;
  }

  Model::NormalizeMonitorIdentityToken(&identity);
  out->deviceId = std::move(identity);
  Platform::Monitors::g_monitorIdentityCache.push_back({monitor, *out});
  return true;
}

HMONITOR MonitorId::Resolve() const {
  if (deviceId.empty()) return nullptr;

  for (const auto& entry : Platform::Monitors::g_monitorIdentityCache) {
    if (entry.id == *this && Platform::Monitors::IsLiveMonitorHandle(entry.monitor)) {
      return entry.monitor;
    }
  }

  struct ResolveContext {
    const MonitorId* target = nullptr;
    HMONITOR result = nullptr;
  } context{this, nullptr};

  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM lParam) WINAPI -> BOOL {
        auto* context = reinterpret_cast<ResolveContext*>(lParam);
        MonitorId candidate;
        if (MonitorId::FromHMonitor(monitor, &candidate) &&
            candidate == *context->target) {
          context->result = monitor;
          return FALSE;
        }
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&context));

  return context.result;
}

std::vector<HMONITOR> WorkspaceRepository::MonitorsOnDesktop(
    const GUID& desktopId) const {
  std::vector<MonitorId> monitorIds;
  for (const auto& kv : states_) {
    if (!IsEqualGUID(kv.first.desktopId, desktopId)) continue;
    if (std::find(monitorIds.begin(), monitorIds.end(), kv.first.monitor) ==
        monitorIds.end()) {
      monitorIds.push_back(kv.first.monitor);
    }
  }

  // Repository identity survives topology churn. Only return identities that
  // currently resolve to a live HMONITOR; detached workspaces remain dormant.
  std::vector<HMONITOR> monitors;
  for (const auto& monitorId : monitorIds) {
    HMONITOR monitor = monitorId.Resolve();
    if (monitor && std::find(monitors.begin(), monitors.end(), monitor) == monitors.end()) {
      monitors.push_back(monitor);
    }
  }
  return monitors;
}

} // namespace Model
