// Initial-placement rules and automatic overflow routing.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Reconcile {

// How long an overflow move waits for the shell to finish switching to the
// destination desktop before the move is treated as failed and rolled back.
constexpr ULONGLONG kOverflowFollowTimeoutMs = 2000;

// Says that `hwnd`'s Move action couldn't place it: its
// `target` ("desktop", "monitor") isn't there, so the window opens where it is.
static void ReportMissingRouteTarget(HWND hwnd, const wchar_t* target) {
  std::wstring name = Placement::ProcessDisplayName(hwnd);
  if (name.empty()) name = L"A window";
  TrayUi::ShowAppToast(name + L": rule's " + target + L" not found", {hwnd},
                       Platform::Windows::GetWindowPhysicalMonitor(hwnd));
}

// Marks every window open now, hidden or on another desktop too, as checked for
// Move actions, which are for new windows. A spare UWP frame isn't marked: the
// app that opens in it is new. False when the windows can't be listed.
static bool MarkOpenWindowsRouted() {
  ++Diagnostics::g_runtime.counters.enumWindowsPasses;
  return EnumWindows(
             [](HWND hwnd, LPARAM) WINAPI -> BOOL {
               ++Diagnostics::g_runtime.counters.enumWindowsVisited;
               if (!Platform::Windows::IsSpareUwpFrame(hwnd)) g_wm.windows[hwnd].routeEvaluated = true;
               return TRUE;
             }, 0) != FALSE;
}

// Freezes a matching Move action into a pending request. Native
// calls may deliver events, so rule data is copied and HWND identity rechecked.
// False can mean deferred observation or an evaluated rule with no destination;
// `routeEvaluated` and `route` keep that distinction. WM thread only.
static bool TryQueueInitialWindowRoute(HWND hwnd, DWORD processId, const GUID& sourceDesktop) {
  if (g_wm.Window(hwnd).routeEvaluated || !IsWindow(hwnd)) return false;
  const WindowRule* rule = Platform::Windows::FindMatchingWindowRule(hwnd, WindowRuleTreatment::InitialPlacement);
  if (g_wm.Window(hwnd).routeEvaluated || !IsWindow(hwnd)) return false;
  if (!rule) {
    g_wm.windows[hwnd].routeEvaluated = true;
    return false;
  }
  // Copy the rule before COM calls, which may deliver lifecycle events.
  PendingWindowRoute request;
  request.processId = processId;
  request.sourceDesktop = sourceDesktop;
  request.targetDesktop = sourceDesktop;
  request.monitor = rule->monitor;
  request.monitorId = rule->monitorId;
  request.followWindow = rule->followWindow;
  const int desktopNumber = rule->desktopNumber;
  const std::wstring desktopName = rule->desktopNameContains;
  if (desktopNumber || !desktopName.empty()) {
    std::vector<GUID> order;
    if (!Platform::VirtualDesktop::GetDesktopIdsInOrder(&order)) return false;
    request.targetDesktop = GUID_NULL;
    for (size_t i = 0; i < order.size(); ++i) {
      if (desktopNumber && desktopNumber != static_cast<int>(i + 1)) continue;
      if (!desktopName.empty()) {
        const auto metadata = Platform::VirtualDesktop::ReadDesktopMetadata(order[i]);
        if (!Platform::Windows::ContainsInsensitive(metadata.name, desktopName)) continue;
      }
      request.targetDesktop = order[i];
      break;
    }
  }
  if (g_wm.Window(hwnd).routeEvaluated || !Platform::Windows::IsSameLiveWindow(hwnd, processId) ||
      !Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, sourceDesktop)) return false;
  g_wm.windows[hwnd].routeEvaluated = true;
  if (IsEqualGUID(request.targetDesktop, GUID_NULL)) {
    Wh_Log(L"Initial placement desktop unavailable for HWND %p", hwnd);
    ReportMissingRouteTarget(hwnd, L"desktop");
    return false;
  }
  g_wm.windows[hwnd].route = std::move(request);
  return true;
}

// Chooses a connected monitor using the rule and stable monitor IDs. Performs
// native observations only; nullptr means the configured destination is absent.
static HMONITOR ResolveInitialRouteMonitor(
    const PendingWindowRoute& request, HMONITOR sourceMonitor) {
  HMONITOR targetMonitor = sourceMonitor;
  if (request.monitor == RuleMonitor::Specific) {
    Model::MonitorId identity;
    identity.deviceId = request.monitorId;
    targetMonitor = identity.Resolve();
  } else if (request.monitor == RuleMonitor::Primary || request.monitor == RuleMonitor::NonPrimary) {
    auto matchesMonitor = [&](HMONITOR monitor) {
      MONITORINFO info{sizeof(info)};
      return GetMonitorInfoW(monitor, &info) &&
          ((info.dwFlags & MONITORINFOF_PRIMARY) != 0) == (request.monitor == RuleMonitor::Primary);
    };
    if (!matchesMonitor(sourceMonitor)) {
      std::vector<std::pair<std::wstring, HMONITOR>> connected;
      EnumDisplayMonitors(nullptr, nullptr,
          [](HMONITOR monitor, HDC, LPRECT, LPARAM parameter) WINAPI -> BOOL {
            Model::MonitorId identity;
            if (Model::MonitorId::FromHMonitor(monitor, &identity)) {
              reinterpret_cast<std::vector<std::pair<std::wstring, HMONITOR>>*>(parameter)
                  ->emplace_back(identity.deviceId, monitor);
            }
            return TRUE;
          }, reinterpret_cast<LPARAM>(&connected));
      // Stable IDs give a repeatable choice among several secondary monitors.
      std::sort(connected.begin(), connected.end(), [](const auto& first, const auto& second) {
        return first.first < second.first;
      });
      targetMonitor = nullptr;
      for (const auto& candidate : connected) {
        if (matchesMonitor(candidate.second)) { targetMonitor = candidate.second; break; }
      }
    }
  }
  return targetMonitor;
}

// --- Routing one window to its initial-placement destination ----------------

// Result of one routing stage. Retry keeps the request for a later pass;
// Abandon drops it, leaving the window where it is now.
enum class RouteStep { Continue, Retry, Abandon };

// One routing attempt. Values are copied up front because native calls below
// can deliver events that change or remove the stored request.
struct InitialRouteAttempt {
  HWND hwnd = nullptr;
  DWORD processId = 0;
  GUID sourceDesktop{};
  PendingWindowRoute request;
  HMONITOR sourceMonitor = nullptr;
  HMONITOR targetMonitor = nullptr;

  bool ChangesDesktop() const { return !IsEqualGUID(request.targetDesktop, sourceDesktop); }
  bool ChangesMonitor() const { return targetMonitor != sourceMonitor; }
};

// True while the request is still pending and the window is still the same,
// unmanaged, restored, visible window on its source desktop, which is active.
// Re-check after every native call: they can run application or shell code.
static bool IsInitialRouteStillValid(const InitialRouteAttempt& route) {
  const HWND hwnd = route.hwnd;
  const auto& pending = g_wm.Window(hwnd).route;
  if (!pending || pending->processId != route.processId) return false;
  return Platform::Windows::IsSameLiveWindow(hwnd, route.processId) &&
      !Platform::Windows::IsWindowTrackedInAnyState(hwnd) &&
      Platform::Windows::WindowCanBeManaged(hwnd, true) &&
      !Gestures::IsMoveSizeGestureInProgress(hwnd) && !Platform::Windows::IsWindowCloaked(hwnd) &&
      Platform::Windows::GetPhysicalSuspensionReason(hwnd) == SuspensionReason::None &&
      Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, route.sourceDesktop) &&
      Platform::VirtualDesktop::IsCurrentDesktop(route.sourceDesktop) &&
      g_wm.Window(hwnd).route.has_value();  // COM calls above may have cancelled the route.
}

// A minimized or maximized window is routed once it is restored. Meanwhile a
// maximized one gets an arrival generation so its source workspace can count it.
static void DeferSuspendedInitialRoute(const InitialRouteAttempt& route, SuspensionReason reason) {
  auto& pending = g_wm.windows[route.hwnd].route;
  if (!pending) return;
  if (reason == SuspensionReason::Maximized) {
    if (!pending->visibleGeneration) pending->visibleGeneration = Model::NextTilingGeneration();
    DesktopMonitorKey sourceKey{};
    if (DesktopMonitorKey::FromHMonitor(route.sourceDesktop, route.sourceMonitor, &sourceKey)) {
      Placement::MarkArrangeDue(sourceKey);
    }
  } else {
    pending->visibleGeneration = 0;
  }
}

// The target desktop was frozen as a GUID when the rule matched. It must still
// exist; reordering desktops must not retarget the window.
static RouteStep CheckRouteDesktopExists(const InitialRouteAttempt& route) {
  std::vector<GUID> order;
  if (!Platform::VirtualDesktop::GetDesktopIdsInOrder(&order)) return RouteStep::Retry;
  const bool exists = std::any_of(order.begin(), order.end(), [&](const GUID& id) {
    return IsEqualGUID(id, route.request.targetDesktop);
  });
  return exists ? RouteStep::Continue : RouteStep::Abandon;
}

// Centers the window on the target monitor, keeping its size, and confirms it
// arrived, also when the app resized itself there (for the monitor's scaling,
// say). `sourceFrame` receives the original frame for rollback.
static RouteStep MoveToRouteMonitor(
    const InitialRouteAttempt& route, RECT* sourceFrame, std::vector<HMONITOR>& monitors) {
  const HWND hwnd = route.hwnd;
  RECT workArea{};
  if (!Platform::Windows::GetWindowFrameRect(hwnd, sourceFrame) || Layout::RectWidth(*sourceFrame) <= 0 ||
      Layout::RectHeight(*sourceFrame) <= 0 ||
      !Platform::Monitors::GetWorkspaceWorkArea(route.targetMonitor, &workArea)) {
    return RouteStep::Abandon;
  }
  const RECT target = SharedGeometry::CenteredIn(
      workArea, Layout::RectWidth(*sourceFrame), Layout::RectHeight(*sourceFrame));
  const auto placed = Platform::Windows::PlaceWindowChecked(hwnd, true, target, true);
  if (placed.result == PlacementResult::SuppressedByPhysicalState ||
      placed.result == PlacementResult::Unresponsive) return RouteStep::Retry;
  AddUniqueMonitor(monitors, Platform::Windows::GetWindowPhysicalMonitor(hwnd));
  if ((placed.result != PlacementResult::Success && placed.result != PlacementResult::AdjustedByWindow) ||
      Platform::Windows::GetWindowPhysicalMonitor(hwnd) != route.targetMonitor) {
    Diagnostics::RecordEvent(L"initial placement monitor refused hwnd=%p target=%p result=%d",
                             hwnd, route.targetMonitor, static_cast<int>(placed.result));
    return RouteStep::Abandon;
  }
  return RouteStep::Continue;
}

// After a failed desktop move, puts the window back on its original monitor, but
// only if we moved it, the user has not acted since, and the request is still live.
static void UndoRouteMonitorMove(const InitialRouteAttempt& route, const RECT& sourceFrame, DWORD inputTickMs) {
  const HWND hwnd = route.hwnd;
  if (!route.ChangesMonitor() || IsRectEmpty(&sourceFrame) || !Platform::Input::NoInputSince(inputTickMs) ||
      !IsInitialRouteStillValid(route)) return;
  Platform::Windows::PlaceWindowChecked(hwnd, true, sourceFrame, true);
  if (Platform::Windows::GetWindowPhysicalMonitor(hwnd) == route.sourceMonitor) return;
  RECT current{}, workArea{};
  if (Platform::Input::NoInputSince(inputTickMs) && IsInitialRouteStillValid(route) &&
      Platform::Windows::GetWindowFrameRect(hwnd, &current) &&
      Platform::Monitors::GetWorkspaceWorkArea(route.sourceMonitor, &workArea)) {
    const RECT target = SharedGeometry::CenteredIn(workArea, Layout::RectWidth(current), Layout::RectHeight(current));
    Platform::Windows::PlaceWindowChecked(hwnd, true, target, true);
  }
  if (Platform::Windows::GetWindowPhysicalMonitor(hwnd) != route.sourceMonitor) {
    Diagnostics::RecordEvent(L"initial placement rollback left hwnd=%p off monitor=%p", hwnd, route.sourceMonitor);
  }
}

// The window now lives on another desktop. Make sure a workspace exists there and
// let the ordinary discovery pass admit it, which enforces fit and window limits
// even when several windows arrive together. Optionally follow it.
static void PrepareRouteDestination(const InitialRouteAttempt& route, HWND foregroundWindow, DWORD inputTickMs) {
  DesktopMonitorKey targetKey{};
  if (DesktopMonitorKey::FromHMonitor(route.request.targetDesktop, route.targetMonitor, &targetKey)) {
    if (!g_workspaces.Contains(targetKey)) g_workspaces.Save(targetKey, MakeDefaultWorkspace(targetKey));
    Placement::MarkArrangeDue(targetKey);
  }
  if (route.request.followWindow &&
      (!g_wm.routing.follow.hwnd || route.hwnd == foregroundWindow)) {
    g_wm.routing.follow = {route.hwnd, route.processId, route.sourceDesktop,
                                          route.request.targetDesktop, {}, 0, inputTickMs};
  }
  ScheduleLifecycleReconcile(nullptr);
}

// Observes `hwnd` and finds (or creates, by matching rules) its pending
// request, then decides where it goes. No value when there is nothing to do
// now; the request is dropped when it no longer applies, or kept when the window
// only has to settle first (not yet visible or restored). Adds the window's
// monitors to `monitors`. Never moves a window. WM thread only.
static std::optional<InitialRouteAttempt> BeginInitialRoute(HWND hwnd, std::vector<HMONITOR>& monitors) {
  // Explicit admission and user gestures override pending initial placement.
  if (Platform::Windows::IsWindowTrackedInAnyState(hwnd) || Gestures::IsMoveSizeGestureInProgress(hwnd)) {
    g_wm.windows[hwnd].routeEvaluated = true;
    g_wm.windows[hwnd].route.reset();
    return std::nullopt;
  }
  if (!IsWindow(hwnd) || !IsWindowVisible(hwnd) || !IsWindowEnabled(hwnd) || IsHungAppWindow(hwnd) ||
      Platform::Windows::IsWindowCloaked(hwnd)) {
    return std::nullopt;
  }
  if (!Platform::Windows::WindowCanBeManaged(hwnd, true)) {
    // Exclusion wins. Ineligible framework HWNDs may become eligible later.
    g_wm.windows[hwnd].route.reset();
    return std::nullopt;
  }
  DWORD processId = 0;
  GUID sourceDesktop{};
  GetWindowThreadProcessId(hwnd, &processId);
  if (!processId || !Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &sourceDesktop) ||
      IsEqualGUID(sourceDesktop, GUID_NULL) || Platform::VirtualDesktop::IsPinnedDesktopId(sourceDesktop)) {
    return std::nullopt;
  }

  // 1. Find (or create, by matching rules) the pending request.
  if (!g_wm.Window(hwnd).route &&
      !TryQueueInitialWindowRoute(hwnd, processId, sourceDesktop)) {
    return std::nullopt;
  }
  const std::optional<PendingWindowRoute> pending = g_wm.Window(hwnd).route;
  if (!pending) return std::nullopt;
  InitialRouteAttempt route{hwnd, processId, sourceDesktop, *pending};
  if (route.request.processId != processId || !IsEqualGUID(route.request.sourceDesktop, sourceDesktop)) {
    g_wm.windows[hwnd].route.reset();  // The app or user relocated it.
    return std::nullopt;
  }
  if (!Platform::VirtualDesktop::IsCurrentDesktop(sourceDesktop) ||
      Platform::Windows::IsWindowCloaked(hwnd)) {
    return std::nullopt;
  }

  // 2. Decide where it goes.
  route.sourceMonitor = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
  AddUniqueMonitor(monitors, route.sourceMonitor);
  route.targetMonitor = ResolveInitialRouteMonitor(route.request, route.sourceMonitor);
  if (!route.targetMonitor) {
    Wh_Log(L"Initial placement monitor unavailable for HWND %p", hwnd);
    ReportMissingRouteTarget(hwnd, L"monitor");
    g_wm.windows[hwnd].route.reset();
    return std::nullopt;
  }
  if (!route.ChangesDesktop() && !route.ChangesMonitor()) {
    // Already at its destination: normal suspended admission must still count
    // maximized windows, without waiting for an unnecessary physical move.
    g_wm.windows[hwnd].route.reset();
    if (route.request.monitor != RuleMonitor::Any || !route.request.monitorId.empty()) {
      g_wm.windows[hwnd].monitorPlaced = true;
    }
    return std::nullopt;
  }
  const SuspensionReason suspensionReason = Platform::Windows::GetPhysicalSuspensionReason(hwnd);
  if (suspensionReason != SuspensionReason::None) {
    DeferSuspendedInitialRoute(route, suspensionReason);
    return std::nullopt;
  }
  return route;
}

// Processes one observed HWND: matches a Move action (once), then
// moves the window to the rule's monitor and/or desktop. Updates its
// `routeEvaluated` and `route` and may move the native window. Admission is
// left to ordinary discovery at the destination. WM thread only.
static void ProcessInitialWindowRoute(
    HWND hwnd, HWND foregroundWindow, std::vector<HMONITOR>& monitors) {
  const std::optional<InitialRouteAttempt> begun = BeginInitialRoute(hwnd, monitors);
  if (!begun) return;
  const InitialRouteAttempt& route = *begun;
  const DWORD processId = route.processId;
  const GUID sourceDesktop = route.sourceDesktop;
  // Continue keeps going; Retry keeps the request for a later pass; Abandon drops it.
  auto proceed = [&](RouteStep step) {
    if (step == RouteStep::Abandon) g_wm.windows[hwnd].route.reset();
    return step == RouteStep::Continue;
  };
  if (route.ChangesDesktop() && !proceed(CheckRouteDesktopExists(route))) return;

  // 3. Move it: monitor first (while still visible), then desktop.
  const std::optional<DWORD> inputTick = Platform::Input::LastInputTick();
  if (!inputTick || !IsInitialRouteStillValid(route)) return;
  RECT sourceFrame{};
  if (route.ChangesMonitor()) {
    const RouteStep step = MoveToRouteMonitor(route, &sourceFrame, monitors);
    if (step == RouteStep::Abandon) UndoRouteMonitorMove(route, sourceFrame, *inputTick);
    if (!proceed(step)) return;
  }
  if (!IsInitialRouteStillValid(route)) return;
  if (route.ChangesDesktop() && !Platform::VirtualDesktop::MoveWindowToDesktop(
          hwnd, processId, sourceDesktop, route.request.targetDesktop,
          [&] { return IsInitialRouteStillValid(route); })) {
    UndoRouteMonitorMove(route, sourceFrame, *inputTick);
    g_wm.windows[hwnd].route.reset();
    return;
  }

  // 4. Confirm and commit.
  if (!Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, route.request.targetDesktop)) return;
  if (!g_wm.Window(hwnd).route || !Platform::Windows::IsSameLiveWindow(hwnd, processId)) return;
  if ((route.request.monitor != RuleMonitor::Any || !route.request.monitorId.empty()) &&
      Platform::Windows::GetWindowPhysicalMonitor(hwnd) == route.targetMonitor) {
    g_wm.windows[hwnd].monitorPlaced = true;
  }
  g_wm.windows[hwnd].route.reset();  // Overflow must never reapply this rule.
  AddUniqueMonitor(monitors, route.targetMonitor);
  if (route.ChangesDesktop()) PrepareRouteDestination(route, foregroundWindow, *inputTick);
  Diagnostics::RecordEvent(L"initial placement hwnd=%p targetDesktop=%08X monitor=%p follow=%d",
                           hwnd, route.request.targetDesktop.Data1, route.targetMonitor,
                           route.request.followWindow ? 1 : 0);
}
// Run before snapshots are built. A rule chooses the initial destination once;
// admission and overflow remain owned by the destination's ordinary active pass.
static void RouteNewWindows(std::vector<HMONITOR>& monitors) {
  if (!g_wm.routing.ready) return;

  const HWND foregroundWindow = Platform::Windows::ReadForegroundWindow();
  std::vector<HWND> candidates;
  ++Diagnostics::g_runtime.counters.enumWindowsPasses;
  EnumWindows(
      [](HWND hwnd, LPARAM lParam) WINAPI -> BOOL {
        ++Diagnostics::g_runtime.counters.enumWindowsVisited;
        if (!g_wm.Window(hwnd).routeEvaluated || g_wm.Window(hwnd).route) {
          reinterpret_cast<std::vector<HWND>*>(lParam)->push_back(hwnd);
        }
        return TRUE;
      }, reinterpret_cast<LPARAM>(&candidates));

  for (HWND hwnd : candidates) {
    ProcessInitialWindowRoute(hwnd, foregroundWindow, monitors);
  }
}

// True while the desktop switch `follow` is still wanted: `stored`, the pending
// follow it was copied from, wasn't cancelled or replaced, its window is on the
// target desktop, and the user is on the source desktop and did nothing since.
static bool IsFollowWanted(const PendingDesktopFollow& follow, const PendingDesktopFollow& stored) {
  // Desktop queries can deliver events that cancel the follow: check that last.
  return Platform::VirtualDesktop::IsWindowOnDesktop(follow.hwnd, follow.targetDesktop) &&
         Platform::VirtualDesktop::IsCurrentDesktop(follow.sourceDesktop) &&
         stored.hwnd == follow.hwnd && stored.processId == follow.processId &&
         stored.inputTickMs == follow.inputTickMs && IsEqualGUID(stored.sourceDesktop, follow.sourceDesktop) &&
         IsEqualGUID(stored.targetDesktop, follow.targetDesktop) &&
         !Gestures::IsMoveSizeGestureInProgress(follow.hwnd) &&
         Platform::Windows::IsSameLiveWindow(follow.hwnd, follow.processId) &&
         Platform::Input::NoInputSince(follow.inputTickMs);
}

// Switch only after snapshots have finished. No forced HWND activation is needed.
static void FollowInitiallyPlacedWindow() {
  const PendingDesktopFollow pending = g_wm.routing.follow;
  if (!pending.hwnd) return;
  if (Platform::VirtualDesktop::SwitchToDesktop(
          pending.targetDesktop, [&] { return IsFollowWanted(pending, g_wm.routing.follow); })) {
    RuntimeLifecycle::MarkDesktopTransitionPending();
    ScheduleLifecycleReconcile(nullptr);
  }
  g_wm.routing.follow = {};
}

// Keep the repository aligned with the observed result even if a native move
// or its rollback fails. Shell identity, never our intended target, wins.
static void ReconcileOverflowWindowOwnership(HWND hwnd) {
  GUID observedDesktop{};
  DesktopMonitorKey observedKey{};
  if (Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &observedDesktop) &&
      DesktopMonitorKey::FromHMonitor(observedDesktop, Platform::Windows::GetWindowPhysicalMonitor(hwnd), &observedKey)) {
    MigrateManagedWindow(hwnd, observedKey);
    Placement::ArrangeDueWorkspaces();
  }
}

// Restores a failed overflow move when user input and HWND identity still permit it.
// Queries/moves native windows, repairs repository ownership, and arranges owners.
static void RollbackOverflowMove(const PendingDesktopFollow& pending) {
  GUID observed{};
  if (!Platform::Windows::IsSameLiveWindow(pending.hwnd, pending.processId) ||
      !g_wm.IsOverflowMoveWanted(pending.hwnd)) {
    Platform::VirtualDesktop::RemoveEmptyOverflowDesktop(pending.targetDesktop, pending.sourceDesktop);
    return;
  }
  if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(pending.hwnd, &observed) ||
      (!IsEqualGUID(observed, pending.sourceDesktop) &&
       !IsEqualGUID(observed, pending.targetDesktop))) {
    ReconcileOverflowWindowOwnership(pending.hwnd);
    Platform::VirtualDesktop::RemoveEmptyOverflowDesktop(pending.targetDesktop, pending.sourceDesktop);
    return;
  }
  if (!Platform::VirtualDesktop::IsCurrentDesktop(pending.sourceDesktop) ||
      !Platform::Input::NoInputSince(pending.inputTickMs) ||
      Gestures::IsMoveSizeGestureInProgress(pending.hwnd)) {
    ReconcileOverflowWindowOwnership(pending.hwnd);
    Platform::VirtualDesktop::RemoveEmptyOverflowDesktop(pending.targetDesktop, pending.sourceDesktop);
    return;
  }
  const bool alreadyHome = IsEqualGUID(observed, pending.sourceDesktop);
  auto wanted = [&] { return g_wm.IsOverflowMoveWanted(pending.hwnd); };
  const bool returned = alreadyHome || Platform::VirtualDesktop::MoveWindowToDesktop(
      pending.hwnd, pending.processId, pending.targetDesktop, pending.sourceDesktop, wanted);
  if (returned && Platform::VirtualDesktop::IsWindowOnDesktop(pending.hwnd, pending.sourceDesktop) && wanted()) {
    Platform::Windows::PlaceWindowChecked(pending.hwnd, true, pending.sourceFrame);
  }
  ReconcileOverflowWindowOwnership(pending.hwnd);
  // A failed native follow uses the configured floating fallback, including
  // when rollback cannot return the window home: it floats, centered as a window
  // that failed its tile is. Overflow floated it in place before routing it, so
  // it may float already, still at its old tile.
  const auto owner = g_workspaces.UpdateOwner(pending.hwnd, [&](Workspace& workspace) {
    if (workspace.Find(pending.hwnd)->pinned) return false;
    workspace.Float(pending.hwnd);
    return workspace.AwaitFloatingPlacement(pending.hwnd, {Placement::FloatingPlacementIntent::FailureCenter});
  });
  if (owner) Placement::ArrangeWorkspace(*owner);
  Platform::VirtualDesktop::RemoveEmptyOverflowDesktop(pending.targetDesktop, pending.sourceDesktop);
  Diagnostics::RecordEvent(L"overflow rollback hwnd=%p returned=%d", pending.hwnd, returned ? 1 : 0);
  if (!returned) {
    std::wstring name = Placement::ProcessDisplayName(pending.hwnd);
    if (name.empty()) name = L"a window";
    TrayUi::ShowAppToast(L"Couldn't return " + name + L" to its desktop", {pending.hwnd});
  }
}

// Polls an existing follow request; returns whether its arrival still needs a timer.
// A user desktop change cancels the follow and is never reversed.
static bool UpdateOverflowDesktopFollow(
    const GUID& currentDesktop, bool desktopKnown, ULONGLONG now) {
  const PendingDesktopFollow follow = g_wm.overflow.follow;
  if (!follow.hwnd) return false;
  if (!Platform::Windows::IsSameLiveWindow(follow.hwnd, follow.processId) ||
      !Platform::Input::NoInputSince(follow.inputTickMs) ||
      !Platform::VirtualDesktop::IsWindowOnDesktop(follow.hwnd, follow.targetDesktop)) {
    // User input or a changed lifetime cancels the follow.
  } else if (desktopKnown && IsEqualGUID(currentDesktop, follow.targetDesktop)) {
    // Desktop arrival is enough. Let the shell reveal and focus application
    // views; neither a cloaking sample nor SetForegroundWindow proves readiness.
    Diagnostics::RecordEvent(L"overflow desktop arrived target=%08X hwnd=%p",
                             follow.targetDesktop.Data1, follow.hwnd);
    ScheduleLifecycleReconcile(follow.hwnd);
  } else if (desktopKnown && !IsEqualGUID(currentDesktop, follow.sourceDesktop)) {
    // A user-initiated desktop change should never be reversed.
  } else if (now >= follow.deadlineTickMs) {
    // The follow stays set meanwhile, so a drag still cancels the rollback.
    if (desktopKnown) RollbackOverflowMove(follow);
  } else {
    return g_wm.overflow.follow.hwnd != nullptr;  // The queries above can deliver a cancelling event.
  }
  g_wm.overflow.follow = {};
  return false;
}

// The workspace a desktop that overflow created starts with on `key`: an
// initialization rule's layout when one matches (`metadata` describes the new
// desktop), else `inheritFrom`'s layout, master ratio and per-slot weights.
static Workspace MakeOverflowDesktopWorkspace(
    const DesktopMonitorKey& key, const Workspace& inheritFrom,
    const Platform::VirtualDesktop::DesktopMetadata& metadata) {
  int matchedRule = 0;
  const TileLayout ruleLayout = ResolveInitialWorkspaceLayout(key, &matchedRule, &metadata);
  if (!matchedRule) return inheritFrom.EmptyWithInheritedLayoutSettings();
  Workspace selected;
  selected.SetLayout(ruleLayout);
  selected.SetMasterRatio(g_settings.masterPercent / 100.0);
  return selected;
}

struct OverflowDestination {
  Workspace workspace;
  RECT frame{}; // Incoming window frame in physical screen pixels.
};

// Brings a destination trial up to date with what its saved members are doing
// now: forgets windows that are gone or have moved to another desktop or
// monitor, and suspends or restores members as their physical state requires.
// False when a desktop query fails or a pin still needs reconciliation.
static bool RefreshOverflowTrialMembers(const DesktopMonitorKey& key, HMONITOR monitor, Workspace& trial) {
  const auto oldRecords = trial.Records();
  for (const auto& member : oldRecords) {
    if (!Platform::Windows::IsSameLiveWindow(member.first, member.second.pid)) {
      trial.Forget(member.first);
      continue;
    }
    GUID owner{};
    if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(member.first, &owner)) return false;
    const bool pinned = Platform::VirtualDesktop::IsPinnedDesktopId(owner);
    // A saved trial becomes the real workspace, so retain its pinned members.
    if (pinned != member.second.pinned || (pinned && member.second.state == ManageState::Tiled)) return false;
    if (pinned) continue;
    if (!IsEqualGUID(owner, key.desktopId) || Platform::Windows::GetWindowPhysicalMonitor(member.first) != monitor) {
      trial.Forget(member.first);
      continue;
    }
    const SuspensionReason reason = EffectiveSuspensionReason(
        key, trial, member.first, member.second.state,
        Platform::Windows::GetPhysicalSuspensionReason(member.first));
    if (member.second.state == ManageState::Tiled && reason != SuspensionReason::None) {
      trial.Suspend(member.first, reason);
    } else if (member.second.state == ManageState::Suspended) {
      if (reason == SuspensionReason::None) trial.Restore(member.first);
      else trial.Suspend(member.first, reason);
    }
  }
  return true;
}

// Adds to a destination trial the manageable windows on `monitor` and the
// destination desktop that no workspace knows yet, admitted by discovery's own
// Automatic admission (AdmitSnapshot): the trial is saved as the destination, so
// these become their real records.
// Skips `incoming`. False, with the trial unchanged, when a window can't be
// judged: a failed cloak or desktop query, or a window another workspace still
// claims or a Move action will move.
static bool ImportUntrackedDestinationWindows(
    const DesktopMonitorKey& key, HMONITOR monitor, HWND incoming, Workspace& trial) {
  struct CandidateEnumeration {
    const DesktopMonitorKey* key;
    HMONITOR monitor;
    const Workspace* trial;
    HWND incoming;
    std::vector<HWND> active;     // Restored.
    std::vector<HWND> suspended;  // Minimized or maximized: admitted after those, as discovery does.
    bool complete = true;
  } context{&key, monitor, &trial, incoming, {}, {}};
  const BOOL enumerated = EnumWindows([](HWND candidate, LPARAM parameter) WINAPI -> BOOL {
    ++Diagnostics::g_runtime.counters.enumWindowsVisited;
    auto& context = *reinterpret_cast<CandidateEnumeration*>(parameter);
    if (candidate == context.incoming || !IsWindowVisible(candidate) ||
        !Platform::Windows::WindowCanBeManaged(candidate) || Platform::Windows::GetWindowPhysicalMonitor(candidate) != context.monitor ||
        (!Platform::Windows::IsWindowTrackedInAnyState(candidate) && !IsWindowEnabled(candidate))) return TRUE;
    DWORD cloaked = 0;
    if (FAILED(DwmGetWindowAttribute(candidate, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
      context.complete = false;
      return TRUE;
    }
    if (Platform::Windows::EffectiveCloak(candidate, cloaked)) return TRUE; // Only source-desktop monitors are scanned.
    GUID desktop{};
    if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(candidate, &desktop)) {
      context.complete = false;
      return TRUE;
    }
    if (!IsEqualGUID(desktop, context.key->desktopId)) return TRUE;
    if (context.trial->HasRecord(candidate)) return TRUE;
    // Its present owner must be reconciled before importing this destination:
    // it can't be admitted here as well.
    if (Platform::Windows::IsWindowTrackedInAnyState(candidate) || IsWindowAwaitingInitialPlacement(candidate)) {
      context.complete = false;
      return TRUE;
    }
    const SuspensionReason reason = Platform::Windows::GetPhysicalSuspensionReason(candidate);
    if (reason == SuspensionReason::None) {
      context.active.push_back(candidate);
    } else if (reason != SuspensionReason::Hidden) {
      context.suspended.push_back(candidate);
    }
    return TRUE;
  }, reinterpret_cast<LPARAM>(&context));
  if (!enumerated || !context.complete) return false;
  context.active.insert(context.active.end(), context.suspended.begin(), context.suspended.end());
  AdmitSnapshot(trial, context.active, true);
  return true;
}

// Builds a trial destination using live observations on the WM thread.
// Returns a complete candidate or no value; partial trials stay local. Native
// queries may refresh platform caches, but never save or place windows. An
// initial workspace denotes a new desktop; otherwise members are enumerated.
static std::optional<OverflowDestination> PlanOverflowDestination(
    const DesktopMonitorKey& key, const WindowRecord& incoming,
    const RECT& sourceFrame, const Workspace* initial = nullptr) {
  OverflowDestination destination;
  const HWND hwnd = incoming.hwnd;
  Workspace& trial = destination.workspace;
  const HMONITOR monitor = key.ResolveMonitor();
  Platform::Monitors::WorkspaceMetrics metrics;
  if (!monitor || !Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) return std::nullopt;
  if (initial) trial = *initial;
  else if (!g_workspaces.Load(key, &trial)) trial = MakeDefaultWorkspace(key);
  trial.Forget(hwnd);
  if (trial.Layout() == TileLayout::Floating) {
    if (!initial) return std::nullopt; // Another monitor must have room to tile.
    WindowRecord record = incoming;
    record.settling = false;
    trial.AdmitFloating(std::move(record));
    destination.frame = sourceFrame;
    return destination;
  }
  if (!incoming.constraints.valid || !incoming.constraints.dpi) return std::nullopt;
  if (!RefreshOverflowTrialMembers(key, monitor, trial)) return std::nullopt;
  ++Diagnostics::g_runtime.counters.enumWindowsPasses;
  if (!initial && !ImportUntrackedDestinationWindows(key, monitor, hwnd, trial)) return std::nullopt;
  trial.Forget(hwnd);
  const size_t limit = Placement::AutomaticWindowLimitForMonitor(key.monitor);
  if (limit && trial.VisibleWindowCount() >= limit) return std::nullopt;
  WindowRecord record = incoming;
  // Predict monitor-DPI constraints, then probe again after a physical move.
  record.constraints = Model::RescaleConstraintsToDpi(record.constraints, metrics.dpi);
  const HWND anchor = InsertsAfterFocusedWindow(true) ? trial.LastFocusedTiledWindow() : nullptr;
  trial.AdmitTiled(std::move(record), anchor);
  // Members' size limits, by the rule arrangement uses: the cached report,
  // unless there is none, it was taken at another DPI, or the window is still
  // settling into its slot. Windows imported above are unknown to MultiWM and
  // always probed. A probe can wait up to 40 ms on a busy app, and this plan
  // runs up to four times per destination. A minimum raised since it was cached
  // shows up when the destination places the window, and constraint recovery
  // then routes on whichever window no longer fits.
  for (HWND member : trial.TiledWindows()) {
    if (member == hwnd) continue;
    const WindowRecord* cached = trial.Find(member);
    if (cached && cached->constraints.valid && cached->constraints.dpi == metrics.dpi &&
        !cached->settling) {
      continue;
    }
    const WindowConstraints constraints = Platform::Windows::ProbeWindowConstraints(member);
    if (!constraints.valid) return std::nullopt;
    trial.UpdateConstraints(member, constraints);
  }
  auto fits = [&](Workspace& candidate) {
    std::vector<RECT> rects;
    if (Layout::PlanOrTurnNewBspSplit(candidate, metrics.workArea, metrics.gap, &rects) != Layout::LayoutPlanStatus::Success) return false;
    const size_t index = candidate.TiledIndex(hwnd);
    if (index >= rects.size()) return false;
    destination.frame = rects[index];
    return true;
  };
  if (fits(trial)) return destination;
  // Otherwise what arrangement's recovery does with the saved destination
  // (RecoverUnsatisfiableLayout): move a settling window, this one or a newer
  // one, to a slot where everyone fits while preserving the other windows' order.
  // Its later steps aren't modelled: when this fails, the incoming window is
  // normally the admission that introduced the conflict, and would be floated.
  Layout::SettlingRecoveryPlan recovery;
  if (!Layout::TryRecoverSettlingWindow(trial, metrics.workArea, metrics.gap,
                                        Placement::OrderRemovalCandidates(trial, nullptr), nullptr, &recovery)) {
    return std::nullopt;
  }
  const size_t index = recovery.workspace.TiledIndex(hwnd);
  if (index >= recovery.rects.size()) return std::nullopt;
  destination.frame = recovery.rects[index];
  trial = std::move(recovery.workspace);
  return destination;
}

// Results distinguish a retryable observation from a failed native mutation.
// Only NoDestination permits trying another candidate; Ignored drops stale work.
enum class OverflowOutcome { Ignored, Retry, Placed, Failed, NoDestination };

struct OverflowBatch {
  GUID desktop{};
  bool desktopKnown = false;
  HWND foreground = nullptr;
  DWORD inputTick = 0;  // Last user input when the batch started; 0 if unknown.
};

struct OverflowSource {
  DesktopMonitorKey key{};
  HMONITOR monitor = nullptr;
  RECT frame{};
  Workspace workspace;
  WindowRecord incoming;
};

struct OverflowRequestResult {
  OverflowOutcome outcome;
  PendingDesktopFollow follow{};
  bool placedFloating = false;
};

// The last check before an overflow move is committed: the window is still the
// same live, queued, restored window, now on `desktop` and `monitor`, and the
// user is still on the source desktop. The user acting on the foreground window
// since the batch started cancels its move; for other windows only a failed
// input query does.
static bool OverflowMoveStillWanted(const PendingWindowOverflow& request, const OverflowBatch& batch,
                                    const GUID& desktop, HMONITOR monitor) {
  const HWND hwnd = request.hwnd;
  return Platform::Windows::IsSameLiveWindow(hwnd, request.processId) &&
         g_wm.HasPendingOverflow(hwnd) && !Gestures::IsMoveSizeGestureInProgress(hwnd) &&
         Platform::Windows::GetPhysicalSuspensionReason(hwnd) == SuspensionReason::None &&
         (hwnd == batch.foreground ? Platform::Input::NoInputSince(batch.inputTick)
                                   : Platform::Input::LastInputTick().has_value()) &&
         Platform::VirtualDesktop::IsCurrentDesktop(request.sourceDesktop) &&
         Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, desktop) &&
         Platform::Windows::GetWindowPhysicalMonitor(hwnd) == monitor;
}

// A desktop overflow just created gets a workspace on each other connected
// monitor that has none yet, inheriting that monitor's source-desktop layout
// unless an initialization rule matches (`metadata` describes the new desktop).
static void SeedOverflowDesktopOnOtherMonitors(
    const GUID& desktop, const GUID& sourceDesktop, HMONITOR targetMonitor,
    const Platform::VirtualDesktop::DesktopMetadata& metadata) {
  std::vector<HMONITOR> connected;
  EnumerateCurrentMonitors(connected);
  for (HMONITOR otherMonitor : connected) {
    DesktopMonitorKey otherKey{}, otherSourceKey{};
    Workspace otherSource;
    if (otherMonitor == targetMonitor ||
        !DesktopMonitorKey::FromHMonitor(desktop, otherMonitor, &otherKey) ||
        g_workspaces.Contains(otherKey) ||
        !DesktopMonitorKey::FromHMonitor(sourceDesktop, otherMonitor, &otherSourceKey)) continue;
    if (!g_workspaces.Load(otherSourceKey, &otherSource)) otherSource = MakeDefaultWorkspace(otherSourceKey);
    g_workspaces.Save(otherKey, MakeOverflowDesktopWorkspace(otherKey, otherSource, metadata));
  }
}

// WM thread only. Plans and commits one destination, with native checks repeated
// after application/shell calls. Failed moves may repair ownership or roll back;
// NoDestination performs neither placement nor repository saves.
static OverflowRequestResult TryCommitOverflowDestination(
    const PendingWindowOverflow& request, const OverflowBatch& batch,
    OverflowSource& source, HMONITOR monitor, bool createDesktop) {
  const HWND hwnd = request.hwnd;
  const DWORD processId = request.processId;
  GUID desktop = request.sourceDesktop;
  GUID createdDesktop{};
  int desktopNumber = 0;
  DesktopMonitorKey targetKey{};
  Workspace initial;
  Platform::VirtualDesktop::DesktopMetadata metadata;
  auto resolveOverflowLayout = [&](const DesktopMonitorKey& key) {
    return MakeOverflowDesktopWorkspace(key, source.workspace, metadata);
  };
  if (createDesktop) {
    std::vector<GUID> order;
    if (!Platform::VirtualDesktop::GetDesktopIdsInOrder(&order)) return {OverflowOutcome::NoDestination};
    auto position = std::find_if(order.begin(), order.end(),
        [&](const GUID& id) { return IsEqualGUID(id, request.sourceDesktop); });
    if (position == order.end()) return {OverflowOutcome::NoDestination};
    metadata.number = static_cast<int>(order.size()) + 1;  // Windows adds it last.
    // A desktop created by this operation starts without a custom name.
    targetKey = {GUID_NULL, source.key.monitor};
    initial = resolveOverflowLayout(targetKey);
  } else if (!DesktopMonitorKey::FromHMonitor(desktop, monitor, &targetKey)) return {OverflowOutcome::NoDestination};
  auto destination = PlanOverflowDestination(
      targetKey, source.incoming, source.frame, createDesktop ? &initial : nullptr);
  if (!destination) return {OverflowOutcome::NoDestination};
  auto canMoveIncoming = [&] {
    const std::optional<DWORD> liveTick = Platform::Input::LastInputTick();
    return liveTick &&
        (hwnd != batch.foreground || (Platform::Windows::ReadForegroundWindow() == hwnd && *liveTick == batch.inputTick)) &&
        Platform::Windows::IsSameLiveWindow(hwnd, processId) && g_wm.HasPendingOverflow(hwnd) &&
        Platform::VirtualDesktop::IsCurrentDesktop(request.sourceDesktop) &&
        Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, request.sourceDesktop) &&
        Platform::Windows::GetWindowPhysicalMonitor(hwnd) == source.monitor &&
        !Gestures::IsMoveSizeGestureInProgress(hwnd) && !Platform::Windows::IsWindowCloaked(hwnd) &&
        Platform::Windows::GetPhysicalSuspensionReason(hwnd) == SuspensionReason::None;
  };
  // Failure exits once a native move may have started. Rolling back returns the
  // window to its source desktop and monitor when the user hasn't acted since;
  // repairing ownership instead follows wherever the window ended up.
  auto rollBackAndFail = [&]() -> OverflowRequestResult {
    RollbackOverflowMove({hwnd, processId, request.sourceDesktop, desktop, source.frame, 0, batch.inputTick});
    return {OverflowOutcome::Failed};
  };
  auto repairOwnershipAndFail = [&]() -> OverflowRequestResult {
    ReconcileOverflowWindowOwnership(hwnd);
    if (createDesktop) Platform::VirtualDesktop::RemoveEmptyOverflowDesktop(createdDesktop, request.sourceDesktop);
    return {OverflowOutcome::Failed};
  };
  if (!canMoveIncoming()) return {OverflowOutcome::Retry};
  if (createDesktop) {
    const bool created = Platform::VirtualDesktop::CreateOverflowDesktop(
        request.sourceDesktop, &createdDesktop, &desktopNumber);
    desktop = createdDesktop;
    targetKey.desktopId = desktop;
    metadata = Platform::VirtualDesktop::ReadDesktopMetadata(desktop);
    metadata.number = desktopNumber; // Native order wins over lagging registry data.
    initial = resolveOverflowLayout(targetKey);
    const bool readyAfterCreation = canMoveIncoming();
    bool destinationReady = created && readyAfterCreation;
    if (destinationReady) destinationReady = Platform::VirtualDesktop::IsDesktopEmptyExcept(desktop);
    if (destinationReady) {
      destination = PlanOverflowDestination(targetKey, source.incoming, source.frame, &initial);
      destinationReady = destination.has_value();
    }
    if (destinationReady) destinationReady = canMoveIncoming();
    if (!destinationReady) {
      const bool retry = created && (!readyAfterCreation || !canMoveIncoming());
      Platform::VirtualDesktop::RemoveEmptyOverflowDesktop(createdDesktop, request.sourceDesktop);
      return {retry ? OverflowOutcome::Retry : OverflowOutcome::Failed};
    }
  }
  // Change monitors while the HWND is still visible. Off-desktop placement
  // is suppressed by the ordinary safety gate. Verify the app's real DPI
  // contract before committing its virtual-desktop ownership.
  PlacementObservation monitorPlacement;
  if (monitor != source.monitor) {
    monitorPlacement = Platform::Windows::PlaceWindowChecked(hwnd, source.incoming.canMove, destination->frame);
    source.incoming.constraints = Platform::Windows::ProbeWindowConstraints(hwnd);
    bool moveAccepted = monitorPlacement.result == PlacementResult::Success &&
        Platform::Windows::GetWindowPhysicalMonitor(hwnd) == monitor && source.incoming.constraints.valid;
    if (moveAccepted) {
      destination = PlanOverflowDestination(
          targetKey, source.incoming, source.frame, createDesktop ? &initial : nullptr);
      moveAccepted = destination.has_value();
    }
    if (!moveAccepted) {
      return rollBackAndFail();
    }
  }
  const bool differentDesktop = !IsEqualGUID(desktop, request.sourceDesktop);
  if (differentDesktop && !Platform::VirtualDesktop::MoveWindowToDesktop(
          hwnd, processId, request.sourceDesktop, desktop, [&] { return g_wm.HasPendingOverflow(hwnd); })) {
    return rollBackAndFail();
  }
  if (!Platform::VirtualDesktop::IsWindowOnDesktop(hwnd, desktop) ||
      Platform::Windows::GetWindowPhysicalMonitor(hwnd) != monitor) {
    return rollBackAndFail();
  }
  const bool sourceLoaded = g_workspaces.Load(source.key, &source.workspace);
  const WindowRecord* liveRecord = sourceLoaded ? source.workspace.Find(hwnd) : nullptr;
  if (!liveRecord || liveRecord->pid != processId ||
      liveRecord->tilingGeneration != request.tilingGeneration ||
      !g_wm.HasPendingOverflow(hwnd)) {
    return repairOwnershipAndFail();
  }
  // Destination membership can change during the native calls. Repeat the
  // proof after movement; a new conflict rolls back only this incoming HWND.
  source.incoming.constraints = Platform::Windows::ProbeWindowConstraints(hwnd);
  bool destinationStillFits = destination->workspace.Layout() == TileLayout::Floating ||
      source.incoming.constraints.valid;
  if (destinationStillFits && createDesktop) {
    destinationStillFits = Platform::VirtualDesktop::IsDesktopEmptyExcept(desktop, hwnd);
  }
  if (destinationStillFits) {
    destination = PlanOverflowDestination(
        targetKey, source.incoming, source.frame, createDesktop ? &initial : nullptr);
    destinationStillFits = destination.has_value();
  }
  if (!destinationStillFits) {
    return rollBackAndFail();
  }
  if (!OverflowMoveStillWanted(request, batch, desktop, monitor)) return repairOwnershipAndFail();
  source.workspace.Forget(hwnd);
  g_workspaces.Save(source.key, source.workspace);
  if (destination->workspace.Layout() != TileLayout::Floating) {
    destination->workspace.AcceptSizeChange(hwnd, monitorPlacement.before, monitorPlacement.observed, Model::SizeOrigin::Tile);
  }
  g_workspaces.Save(targetKey, destination->workspace);
  if (createDesktop) SeedOverflowDesktopOnOtherMonitors(desktop, request.sourceDesktop, monitor, metadata);
  Placement::MarkArrangeDue(targetKey);
  if (!differentDesktop) Placement::ArrangeWorkspace(targetKey);
  OverflowRequestResult result{OverflowOutcome::Placed};
  result.placedFloating = destination->workspace.Layout() == TileLayout::Floating;
  if (differentDesktop && hwnd == batch.foreground) {
    result.follow = {hwnd, processId, request.sourceDesktop, desktop, source.frame, GetTickCount64() + kOverflowFollowTimeoutMs, batch.inputTick};
  }
  Diagnostics::RecordEvent(L"overflow placed hwnd=%p targetDesktop=%08X monitorId=%ls", hwnd, desktop.Data1, targetKey.monitor.deviceId.c_str());
  return result;
}

// Observes and routes one request. Rebased ownership is written back to request.
// Retry asks the batch caller to retain it; other outcomes consume it. A follow
// is returned only for a committed foreground-window desktop move.
static OverflowRequestResult ProcessOverflowRequest(
    PendingWindowOverflow& request, const OverflowBatch& batch) {
  OverflowSource source;
  const HWND hwnd = request.hwnd;
  const DWORD processId = request.processId;
  if (!processId || !Platform::Windows::IsSameLiveWindow(hwnd, processId) ||
      !g_wm.HasPendingOverflow(hwnd) || Gestures::IsMoveSizeGestureInProgress(hwnd)) return {OverflowOutcome::Ignored};
  GUID observedDesktop{};
  source.monitor = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
  if (!batch.desktopKnown || !Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &observedDesktop)) {
    return {OverflowOutcome::Retry};
  }
  if (Platform::VirtualDesktop::IsPinnedDesktopId(observedDesktop)) return {OverflowOutcome::Ignored};
  if (!DesktopMonitorKey::FromHMonitor(observedDesktop, source.monitor, &source.key)) return {OverflowOutcome::Retry};
  if (!IsEqualGUID(observedDesktop, request.sourceDesktop) ||
      source.key.monitor.deviceId != request.sourceMonitorId) {
    // An app or the shell can relocate a queued window. Preserve its overflow
    // intent while rebasing ownership to the observed desktop and monitor.
    ReconcileOverflowWindowOwnership(hwnd);
    request.sourceDesktop = observedDesktop;
    request.sourceMonitorId = source.key.monitor.deviceId;
  }
  if (!g_workspaces.Load(source.key, &source.workspace)) return {OverflowOutcome::Ignored};
  const WindowRecord* sourceRecord = source.workspace.Find(hwnd);
  if (!sourceRecord || sourceRecord->pinned || sourceRecord->pid != processId ||
      sourceRecord->tilingGeneration != request.tilingGeneration ||
      !g_wm.HasPendingOverflow(hwnd) ||
      sourceRecord->state != ManageState::Floating || sourceRecord->alwaysFloating ||
      source.workspace.Layout() == TileLayout::Floating || Platform::Windows::IsWindowExcludedByRules(hwnd) ||
      Platform::Windows::ShouldWindowAlwaysFloat(hwnd)) return {OverflowOutcome::Ignored};
  if (!IsEqualGUID(batch.desktop, request.sourceDesktop) ||
      Platform::Windows::IsSuspendedOrCloaked(hwnd)) {
    // Wait for desktop arrival or restoration rather than polling hidden apps.
    return {OverflowOutcome::Retry};
  }
  if (!Platform::Windows::WindowCanBeManaged(hwnd) || IsHungAppWindow(hwnd) ||
      !Platform::Windows::GetWindowFrameRect(hwnd, &source.frame)) {
    return {OverflowOutcome::Retry};
  }

  source.incoming = *sourceRecord;
  source.incoming.state = ManageState::Tiled;
  source.incoming.pendingFloatingPlacement.reset();
  source.incoming.constraints = Platform::Windows::ProbeWindowConstraints(hwnd);
  if (!source.incoming.constraints.valid || !source.incoming.constraints.dpi) {
    // A missing startup constraint report is not evidence that the app cannot
    // fit. Retry on the next lifecycle event without losing the routing request.
    Diagnostics::RecordEvent(L"overflow deferred hwnd=%p reason=constraints unavailable", hwnd);
    return {OverflowOutcome::Retry};
  }

  std::vector<HMONITOR> monitors{source.monitor};
  if (g_settings.overflowTryOtherMonitors && !request.monitorFixed) {
    std::vector<HMONITOR> connected;
    EnumerateCurrentMonitors(connected);
    MONITORINFO sourceInfo{sizeof(sourceInfo)};
    GetMonitorInfoW(source.monitor, &sourceInfo);
    auto distance = [&](HMONITOR monitor) {
      MONITORINFO info{sizeof(info)};
      if (!GetMonitorInfoW(monitor, &info)) return LLONG_MAX;
      const long long dx = static_cast<long long>(info.rcMonitor.left) + info.rcMonitor.right -
                           sourceInfo.rcMonitor.left - sourceInfo.rcMonitor.right;
      const long long dy = static_cast<long long>(info.rcMonitor.top) + info.rcMonitor.bottom -
                           sourceInfo.rcMonitor.top - sourceInfo.rcMonitor.bottom;
      return dx * dx + dy * dy;
    };
    std::stable_sort(connected.begin(), connected.end(),
                     [&](HMONITOR first, HMONITOR second) { return distance(first) < distance(second); });
    for (HMONITOR monitor : connected) AddUniqueMonitor(monitors, monitor);
  }

  OverflowRequestResult result{OverflowOutcome::NoDestination};
  // Try source capacity first, then other monitors, then at most one new desktop.
  const size_t candidateCount = monitors.size() + (g_settings.overflowCreateDesktop ? 1 : 0);
  for (size_t index = 0; index < candidateCount; ++index) {
    const bool createDesktop = index == monitors.size();
    const HMONITOR monitor = createDesktop ? source.monitor : monitors[index];
    result = TryCommitOverflowDestination(request, batch, source, monitor, createDesktop);
    if (result.outcome != OverflowOutcome::NoDestination) break;
  }

  if (result.outcome != OverflowOutcome::Placed && IsWindow(hwnd) && g_wm.HasPendingOverflow(hwnd) &&
      (result.outcome == OverflowOutcome::Retry || Platform::Windows::IsSuspendedOrCloaked(hwnd))) {
    return {OverflowOutcome::Retry};
  }
  if (result.outcome == OverflowOutcome::NoDestination) {
    Diagnostics::RecordEvent(L"overflow fallback hwnd=%p reason=no viable destination", hwnd);
    Workspace fallback;
    if (g_workspaces.Load(source.key, &fallback) &&
        fallback.AwaitFloatingPlacement(hwnd, {Placement::FloatingPlacementIntent::FailureCenter})) {
      g_workspaces.Save(source.key, fallback);
      Placement::PlaceWindowsAwaitingFloatingPlacement(source.key);
    }
  }
  if (result.outcome == OverflowOutcome::Retry) result.outcome = OverflowOutcome::Failed;
  return result;
}

// Routing can change ownership. Report only a completed release whose live
// record is still floating; a newly tiled window owns any later release.
static HMONITOR FinishedOverflowFloatMonitor(const PendingWindowOverflow& request, const OverflowRequestResult& result) {
  if (result.outcome != OverflowOutcome::NoDestination && result.outcome != OverflowOutcome::Failed &&
      !result.placedFloating) return nullptr;
  if (!Platform::Windows::IsSameLiveWindow(request.hwnd, request.processId)) return nullptr;
  const WindowRecord* record = g_workspaces.RecordOf(request.hwnd);
  if (!record || record->pid != request.processId || record->state != ManageState::Floating || record->alwaysFloating ||
      (!result.placedFloating && record->tilingGeneration != request.tilingGeneration)) return nullptr;
  return g_workspaces.OwnerOf(request.hwnd)->ResolveMonitor();
}

// Overflow work runs only after admission/arrangement has saved every source.
// Trial workspaces never change native geometry or evict destination members.
// WM thread only. Native moves are revalidated before saving their trial model;
// failed moves may require ownership repair even when rollback is unavailable.
static void ProcessWindowOverflow() {
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.overflow);
  if (!RuntimeLifecycle::IsAutomaticMode()) {
    g_wm.overflow.queue.clear();
    g_wm.overflow.follow = {};
    return;
  }

  if (g_wm.overflow.queue.empty() && !g_wm.overflow.follow.hwnd) return;
  const ULONGLONG now = GetTickCount64();
  OverflowBatch batch;
  batch.desktopKnown = Platform::VirtualDesktop::GetCurrentDesktopId(&batch.desktop);
  bool waitForSwitch = UpdateOverflowDesktopFollow(batch.desktop, batch.desktopKnown, now);

  const std::vector<PendingWindowOverflow> pending = g_wm.overflow.queue;
  batch.foreground = Platform::Windows::ReadForegroundWindow();
  batch.inputTick = Platform::Input::LastInputTick().value_or(0);
  const PendingDesktopFollow earlierFollow = g_wm.overflow.follow;
  bool newFollow = false;
  std::unordered_map<HMONITOR, std::vector<SpaceFloat>> floatsByMonitor;
  for (PendingWindowOverflow request : pending) {
    const auto result = ProcessOverflowRequest(request, batch);
    // The request stayed queued meanwhile; gone now, it was cancelled. A newer
    // one, for a window released again at its destination, comes after it.
    const auto queued = std::ranges::find_if(g_wm.overflow.queue, [&](const PendingWindowOverflow& other) {
      return other.hwnd == request.hwnd && other.tilingGeneration == request.tilingGeneration;
    });
    if (queued != g_wm.overflow.queue.end()) {
      if (result.follow.hwnd) {
        g_wm.overflow.follow = result.follow;
        newFollow = true;
      }
      if (result.outcome == OverflowOutcome::Retry) {
        *queued = request;  // With the ownership it was rebased to.
      } else {
        g_wm.overflow.queue.erase(queued);
      }
    }
    if (result.outcome == OverflowOutcome::Retry) continue;
    if (HMONITOR monitor = FinishedOverflowFloatMonitor(request, result)) {
      floatsByMonitor[monitor].push_back({request.hwnd, request.reason, request.announceLocalFloat, request.shortSide});
    }
  }
  for (const auto& [monitor, floats] : floatsByMonitor) Placement::ReportSpaceFloats(floats, monitor);

  if (newFollow) {
    const PendingDesktopFollow follow = g_wm.overflow.follow;  // Empty when cancelled since.
    bool switching = false;
    if (follow.hwnd && Platform::Input::NoInputSince(follow.inputTickMs) && IsWindow(follow.hwnd) &&
        Platform::VirtualDesktop::IsCurrentDesktop(follow.sourceDesktop)) {
      switching = Platform::VirtualDesktop::SwitchToDesktop(
          follow.targetDesktop, [&] { return IsFollowWanted(follow, g_wm.overflow.follow); });
      if (!switching && Platform::Input::NoInputSince(follow.inputTickMs) &&
          Platform::VirtualDesktop::IsCurrentDesktop(follow.sourceDesktop)) {
        RollbackOverflowMove(follow);
      }
    }
    if (switching) {
      g_wm.overflow.follow.deadlineTickMs = GetTickCount64() + kOverflowFollowTimeoutMs;
      RuntimeLifecycle::MarkDesktopTransitionPending();
      waitForSwitch = true;
      ScheduleLifecycleReconcile(nullptr);
    } else {
      g_wm.overflow.follow = earlierFollow;  // Its next poll drops it if it ended meanwhile.
    }
  }
  ULONGLONG nextDue = waitForSwitch ? GetTickCount64() + 50 : 0;
  if (nextDue) {
    const ULONGLONG tick = GetTickCount64();
    g_wm.timers.overflow = SetTimer(nullptr, 0, nextDue > tick ? static_cast<UINT>(nextDue - tick) : 1, nullptr);
    if (!g_wm.timers.overflow) {
      g_wm.overflow.follow = {};
      Wh_Log(L"Overflow switch timer unavailable; retaining observed window ownership");
    }
  }
}

} // namespace Reconcile
