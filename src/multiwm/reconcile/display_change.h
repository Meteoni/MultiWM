// What happens to workspaces when monitors are connected or disconnected.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.
//
// Windows moves the windows of a monitor it loses one at a time, in no set order,
// some of them minimized, and says so before, during or after it announces the
// change. So where a window is then says nothing about where it belongs. MultiWM
// compares the connected monitors with the last ones it knew before it acts on a
// window's monitor (FollowDisplays), and moves workspaces rather than windows:
//
//  - Each lost monitor's workspaces go to one other monitor: the one that
//    replaced it, else the primary.
//  - Where that monitor has no windows on the desktop, the workspace moves whole:
//    its layout, order and sizes stay, and so do changes made to it meanwhile.
//  - Otherwise its windows join the ones there, and it is remembered as it was.
//  - When the lost monitor is back, its workspace returns, without windows closed
//    or moved elsewhere meanwhile.
//  - A monitor on another port has another ID. It is known by its model, when only
//    one that is gone has it (FollowPortChanges).
//
// Until MultiWM has placed a window after that, or the user drags it, the monitor
// it is on doesn't change its workspace (WindowSession::heldByDisplayChange).

namespace Reconcile {

// `hwnd` was closed, or moved to another workspace while its monitor was away:
// it won't return with that monitor.
static void LeaveSavedArrangements(HWND hwnd) {
  for (DisplayMove& move : g_wm.displays.moves) move.saved.Forget(hwnd);
}

// Exchanges two workspaces with everything in them. A window has one owner, so
// each key is emptied before the other workspace's windows are saved to it.
static void SwapWorkspaces(const DesktopMonitorKey& first, const DesktopMonitorKey& second) {
  Workspace onFirst;
  Workspace onSecond;
  g_workspaces.Load(first, &onFirst);
  g_workspaces.Load(second, &onSecond);
  g_workspaces.Save(first, Workspace{});
  g_workspaces.Save(second, onFirst);
  g_workspaces.Save(first, onSecond);
}

// Floating placements still waiting to be made at a point or frame on the lost
// monitor go to the window's remembered frame instead.
static void DropPlacementsOnLostMonitor(Workspace& workspace) {
  for (HWND hwnd : workspace.WindowsAwaitingFloatingPlacement()) {
    const auto intent = workspace.Find(hwnd)->pendingFloatingPlacement->intent;
    if (intent == Placement::FloatingPlacementIntent::RetryFrame ||
        intent == Placement::FloatingPlacementIntent::PreserveAnchor) {
      workspace.AwaitFloatingPlacement(hwnd, {Placement::FloatingPlacementIntent::RestoreWorkspaceFrame});
    }
  }
}

// `workspace`'s windows in the order they join another: by slot, then the
// floating ones. Pins stay with their workspace.
static std::vector<HWND> WindowsToMove(const Workspace& workspace) {
  std::vector<HWND> windows;
  for (const LayoutSlot& slot : workspace.Slots()) windows.push_back(slot.window);
  const size_t slots = windows.size();
  for (const auto& [hwnd, record] : workspace.Records()) {
    if (record.state == ManageState::Floating) windows.push_back(hwnd);
  }
  std::sort(windows.begin() + slots, windows.end());
  std::erase_if(windows, [&](HWND hwnd) { return workspace.Find(hwnd)->pinned; });
  return windows;
}

// Moves the windows of `source`, `move.home`'s workspace, into `target`,
// `move.host`'s, each after the one before it. Saves both.
static void JoinWorkspace(const DisplayMove& move, Workspace source, Workspace target) {
  const bool floatsArrivals = target.Layout() == TileLayout::Floating && RuntimeLifecycle::IsAutomaticMode();
  HWND anchor = InsertsAfterFocusedWindow(RuntimeLifecycle::IsAutomaticMode()) ? target.LastFocusedTiledWindow() : nullptr;
  for (HWND hwnd : WindowsToMove(source)) {
    const WindowRecord record = *source.Find(hwnd);
    source.Forget(hwnd);
    target.AdmitMigrated(record, anchor);
    if (floatsArrivals && ArrivalNeedsFloatingFrame(move.saved.Layout(), record)) target.AwaitFloatingPlacement(hwnd, {});
    if (anchor && target.IsTiled(hwnd)) anchor = hwnd;
  }
  g_workspaces.Save(move.home, source);
  g_workspaces.Save(move.host, target);
}

// Moves the workspace at `home`, whose monitor is gone, to `host`: whole when no
// window is there, else window by window.
static void MoveWorkspace(const DesktopMonitorKey& home, const DesktopMonitorKey& host, Workspace workspace) {
  std::vector<DisplayMove>& moves = g_wm.displays.moves;
  Workspace target;
  if (!g_workspaces.Load(host, &target)) {
    target = MakeDefaultWorkspace(host);
    g_workspaces.Save(host, target);
  }
  DropPlacementsOnLostMonitor(workspace);
  const bool whole = !target.RecordCount() && std::ranges::none_of(moves, [&](const DisplayMove& move) {
    return move.whole && move.host == host;
  });
  moves.push_back({home, host, whole, workspace});
  if (whole) {
    g_workspaces.Save(home, workspace);
    SwapWorkspaces(home, host);
  } else {
    JoinWorkspace(moves.back(), std::move(workspace), std::move(target));
  }
  Placement::MarkArrangeDue(host);
  Diagnostics::RecordEvent(L"monitor gone: workspace %ls desktop=%08X from=%ls to=%ls",
                           whole ? L"moved whole" : L"joined another", home.desktopId.Data1,
                           home.monitor.deviceId.c_str(), host.monitor.deviceId.c_str());
}

// Puts the workspace of `moves[index]` back as it was, with the windows still in
// it, wherever on its desktop they are now. One pinned meanwhile stays where it
// is. What was learned about each window meanwhile is kept.
static void ReturnSavedArrangement(size_t index) {
  std::vector<DisplayMove>& moves = g_wm.displays.moves;
  const DesktopMonitorKey home = moves[index].home;
  const Workspace saved = moves[index].saved;
  Workspace restored = saved;
  for (const auto& [hwnd, was] : saved.Records()) {
    const auto owner = g_workspaces.OwnerOf(hwnd);
    if (owner == home) {  // A pin, which never left.
      restored.AdoptObservations(*g_workspaces.RecordOf(hwnd));
      continue;
    }
    Workspace away;
    const WindowRecord* live = owner && g_workspaces.Load(*owner, &away) ? away.Find(hwnd) : nullptr;
    if (!live || live->pinned || live->pid != was.pid || !IsEqualGUID(owner->desktopId, home.desktopId)) {
      restored.Forget(hwnd);
      continue;
    }
    restored.AdoptObservations(*live);
    if (ArrivalNeedsFloatingFrame(away.Layout(), *live)) {  // Only a floating window here takes one.
      restored.AwaitFloatingPlacement(hwnd, {Placement::FloatingPlacementIntent::RestoreWorkspaceFrame});
    }
    away.Forget(hwnd);
    g_workspaces.Save(*owner, away);
    Placement::MarkArrangeDue(*owner);
    // It joined the workspaces that moved after this one only as a guest.
    for (size_t later = index + 1; later < moves.size(); ++later) moves[later].saved.Forget(hwnd);
  }
  g_workspaces.Save(home, restored);
}

// True when every tile of `saved` is now minimized in `away`. Windows minimizes
// the windows of a monitor it loses, and BSP gives a minimized window's place
// away, so nothing is left there of the arrangement to keep.
static bool TilesAllMinimized(const Workspace& saved, const Workspace& away) {
  const std::vector<HWND> tiled = saved.TiledWindows();
  return !tiled.empty() && std::ranges::all_of(tiled, [&](HWND hwnd) {
    const WindowRecord* record = away.Find(hwnd);
    return record && record->state == ManageState::Suspended && record->suspensionReason == SuspensionReason::Minimized;
  });
}

// Ends the whole move of `moves[index]`: each of the two workspaces is back at
// its own key.
static void ReturnWholeWorkspace(size_t index) {
  const DisplayMove& move = g_wm.displays.moves[index];
  Workspace away;
  g_workspaces.Load(move.host, &away);
  if (!TilesAllMinimized(move.saved, away)) {
    SwapWorkspaces(move.home, move.host);
    return;
  }
  const DesktopMonitorKey host = move.host;
  Workspace hostsOwn;
  g_workspaces.Load(move.home, &hostsOwn);
  ReturnSavedArrangement(index);
  // Windows opened there meanwhile stay, in the layout they were opened in.
  if (g_workspaces.Load(host, &away) && !away.RecordCount()) g_workspaces.Save(host, hostsOwn);
}

// The model in a monitor's ID, "IFACE:\\?\DISPLAY#<model>#<connection>#...", or
// empty when it names none.
static std::wstring_view MonitorModel(const Model::MonitorId& monitor) {
  const std::wstring_view id = monitor.deviceId;
  const size_t start = id.find(L'#');
  const size_t end = start == id.npos ? id.npos : id.find(L'#', start + 1);
  return end == id.npos ? std::wstring_view{} : id.substr(start + 1, end - start - 1);
}

// Gives what belongs to monitor `from` to `to`, the same monitor on another port.
static void RenameMonitor(const Model::MonitorId& from, const Model::MonitorId& to) {
  for (const auto& [key, workspace] : g_workspaces.Snapshot()) {
    if (key.monitor != from) continue;
    const DesktopMonitorKey renamed{key.desktopId, to};
    if (!g_workspaces.Contains(renamed)) g_workspaces.Save(renamed, MakeDefaultWorkspace(renamed));
    SwapWorkspaces(key, renamed);
    Placement::MarkArrangeDue(renamed);
  }
  for (DisplayMove& move : g_wm.displays.moves) {
    if (move.home.monitor == from) move.home.monitor = to;
    if (move.host.monitor == from) move.host.monitor = to;
  }
  Diagnostics::RecordEvent(L"monitor changed port: from=%ls to=%ls", from.deviceId.c_str(), to.deviceId.c_str());
}

// Finds the monitors of `now` that were known by another ID, on another port, and
// renames them, in `before` too. As GlazeWM does, goes by the model, and only when
// one missing monitor has it: two of a model can't be told apart. Unlike there,
// monitors that went earlier count while their windows are away.
static void FollowPortChanges(const std::vector<Model::MonitorId>& now, std::vector<Model::MonitorId>& before) {
  std::vector<Model::MonitorId> missing = before;
  for (const DisplayMove& move : g_wm.displays.moves) {
    if (std::ranges::find(missing, move.home.monitor) == missing.end()) missing.push_back(move.home.monitor);
  }
  std::vector<Model::MonitorId> added = now;
  std::erase_if(added, [&](const Model::MonitorId& monitor) { return std::erase(missing, monitor) != 0; });
  for (const Model::MonitorId& monitor : added) {
    const std::wstring_view model = MonitorModel(monitor);
    if (model.empty() || std::ranges::count(added, model, MonitorModel) != 1 ||
        std::ranges::count(missing, model, MonitorModel) != 1) {
      continue;
    }
    const Model::MonitorId& was = *std::ranges::find(missing, model, MonitorModel);
    RenameMonitor(was, monitor);
    std::ranges::replace(before, was, monitor);
  }
}

// Brings the workspaces in line with `now`, the connected monitors, primary
// first (at least one). Moves no window: marks the changed workspaces to be
// arranged. Works on monitor identities alone, so tests need no monitors.
static void ApplyDisplayChange(const std::vector<Model::MonitorId>& now) {
  using Model::MonitorId;
  std::vector<DisplayMove>& moves = g_wm.displays.moves;
  std::vector<MonitorId> before = std::exchange(g_wm.displays.connected, now);
  FollowPortChanges(now, before);
  auto isIn = [](const std::vector<MonitorId>& monitors, const MonitorId& monitor) {
    return std::ranges::find(monitors, monitor) != monitors.end();
  };

  // A new monitor stands in for one that went at the same time.
  std::vector<MonitorId> added = now;
  std::erase_if(added, [&](const MonitorId& monitor) { return isIn(before, monitor); });
  std::vector<std::pair<MonitorId, MonitorId>> replacements;  // A lost monitor, and its stand-in.
  for (const MonitorId& monitor : before) {
    if (isIn(now, monitor)) continue;
    const size_t index = replacements.size();
    replacements.push_back({monitor, index < added.size() ? added[index] : now.front()});
  }

  // Workspaces return first: those whose monitor is back, and whole ones whose
  // stand-in is gone too, to be moved on below. Windows that joined another
  // workspace leave it before that one moves; the longest away first.
  for (size_t i = 0; i < moves.size(); ++i) {
    if (!moves[i].whole && isIn(now, moves[i].home.monitor)) ReturnSavedArrangement(i);
  }
  for (size_t i = 0; i < moves.size(); ++i) {
    if (moves[i].whole && (isIn(now, moves[i].home.monitor) || !isIn(now, moves[i].host.monitor))) ReturnWholeWorkspace(i);
  }
  for (const DisplayMove& move : moves) {
    if (isIn(now, move.home.monitor)) {
      Placement::MarkArrangeDue(move.home);
      Placement::MarkArrangeDue(move.host);
      Diagnostics::RecordEvent(L"monitor back: workspace returned desktop=%08X to=%ls from=%ls", move.home.desktopId.Data1,
                               move.home.monitor.deviceId.c_str(), move.host.monitor.deviceId.c_str());
    } else if (move.whole && !isIn(now, move.host.monitor)) {
      const auto standIn = std::ranges::find(replacements, move.host.monitor, &std::pair<MonitorId, MonitorId>::first);
      replacements.push_back({move.home.monitor, standIn == replacements.end() ? now.front() : standIn->second});
    }
  }
  std::erase_if(moves, [&](const DisplayMove& move) {
    return isIn(now, move.home.monitor) || (move.whole && !isIn(now, move.host.monitor));
  });

  for (const auto& [lost, standIn] : replacements) {
    for (const auto& [key, workspace] : g_workspaces.Snapshot()) {
      if (key.monitor == lost && !WindowsToMove(workspace).empty()) {
        MoveWorkspace(key, {key.desktopId, standIn}, workspace);
      }
    }
  }

  for (HWND hwnd : g_workspaces.KnownWindows()) {
    if (!g_workspaces.RecordOf(hwnd)->pinned) g_wm.windows[hwnd].heldByDisplayChange = true;
  }
}

// The connected monitors, primary first. None while Windows reports none, or one
// it can't name yet: wait for a complete list rather than act on part of one.
static std::vector<Model::MonitorId> ConnectedMonitors() {
  std::vector<HMONITOR> handles;
  EnumerateCurrentMonitors(handles);
  const auto primary = std::ranges::find(handles, MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY));
  if (primary != handles.end()) std::iter_swap(handles.begin(), primary);
  std::vector<Model::MonitorId> monitors;
  for (HMONITOR handle : handles) {
    Model::MonitorId id;
    if (!Model::MonitorId::FromHMonitor(handle, &id)) return {};
    monitors.push_back(std::move(id));
  }
  return monitors;
}

// Call before acting on which monitor a window is on, or on its being minimized:
// if other monitors are connected than when this was last called, brings the
// workspaces in line first. True when it did; a settled pass then arranges them.
// Cheap when nothing changed. WM thread only.
static bool FollowDisplays() {
  RuntimeLifecycle::AssertWmThread(L"Reconcile::FollowDisplays");
  const std::vector<Model::MonitorId> now = ConnectedMonitors();
  std::vector<Model::MonitorId>& known = g_wm.displays.connected;
  if (now.empty() || std::ranges::is_permutation(now, known)) return false;
  if (known.empty()) {
    known = now;
    return false;
  }
  std::wstring names;
  for (const Model::MonitorId& monitor : now) names += L" " + monitor.deviceId;
  Diagnostics::RecordEvent(L"monitors changed from %zu to %zu:%.600ls", known.size(), now.size(), names.c_str());
  Placement::DiscardAllPendingProofs();  // They hold windows to places on the old monitors.
  ApplyDisplayChange(now);
  g_wm.lifecycle.rearrangeDesktop = true;
  ScheduleLifecycleReconcile(nullptr);
  return true;
}

// The windows held since a display change that can be placed now: visible, with
// their workspace on `desktop`, the active one.
static std::vector<HWND> PlaceableHeldWindows(const GUID& desktop) {
  std::vector<HWND> held;
  for (const auto& [hwnd, window] : g_wm.windows) {
    if (!window.heldByDisplayChange) continue;
    const auto owner = g_workspaces.OwnerOf(hwnd);
    if (owner && IsEqualGUID(owner->desktopId, desktop)) held.push_back(hwnd);
  }
  std::erase_if(held, Platform::Windows::IsSuspendedOrCloaked);
  return held;
}

// Before a settled pass arranges `desktop`: a floating window Windows moved to
// another monitor than its workspace's is to return to its remembered frame.
// One on the right monitor stays where Windows put it. Tiles need nothing.
static void ReturnStrayFloatingWindows(const GUID& desktop) {
  for (HWND hwnd : PlaceableHeldWindows(desktop)) {
    const auto owner = g_workspaces.OwnerOf(hwnd);
    if (!owner) continue;
    Model::MonitorId monitor;
    const HMONITOR observed = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
    if (observed && Model::MonitorId::FromHMonitor(observed, &monitor) && monitor == owner->monitor) continue;
    const auto waiting = g_workspaces.UpdateOwner(hwnd, [&](Workspace& workspace) {
      const WindowRecord& record = *workspace.Find(hwnd);
      return Placement::IsFloatingPlacementMember(workspace, record) && !record.pendingFloatingPlacement &&
             workspace.AwaitFloatingPlacement(hwnd, {Placement::FloatingPlacementIntent::RestoreWorkspaceFrame});
    });
    if (waiting) Placement::MarkArrangeDue(*waiting);
  }
}

// After a settled pass arranged `desktop`: its windows are placed, so the monitor
// one is on says again which workspace it belongs to. Minimized windows, and
// those on other desktops, stay held until they are placed.
static void ReleaseHeldWindows(const GUID& desktop) {
  for (HWND hwnd : PlaceableHeldWindows(desktop)) g_wm.EndDisplayHold(hwnd);
}

}  // namespace Reconcile
