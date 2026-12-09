// Window rules' actions, run on the events a rule names for windows MultiWM
// manages. When a window is discovered, Float, Tile and Move to monitor /
// desktop are part of its admission instead (Platform::Windows::
// ShouldWindowStartFloating, TryQueueInitialWindowRoute); properties are asked
// about wherever MultiWM decides (see kWindowRuleCommands).
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Reconcile {

// Floats `hwnd`, a layout member of `workspace` (at `key`), minimized or
// maximized too, and arranges the rest. Float Focused, a rule's Float and a drag
// that floats share it. In a tiled layout it is placed as `hint` says, by the
// arrangement (ADR 0005), so a window that can't be placed yet gets it later.
// In the Floating layout an already floated window keeps its frame and lease.
// False when it isn't a member there.
static bool FloatTiledWindow(const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd,
                             Placement::FloatingPlacementHint hint) {
  const bool floatingLayout = workspace.Layout() == TileLayout::Floating;
  const WindowRecord* member = workspace.Find(hwnd);
  const std::optional<Placement::FloatingPlacementHint> waiting =
      member ? member->pendingFloatingPlacement : std::nullopt;
  const bool hasTileSize = member && member->sizeOrigin == Model::SizeOrigin::Tile;
  if (!workspace.Float(hwnd)) return false;
  const bool ruleReplacesTile = hasTileSize && hint.intent == Placement::FloatingPlacementIntent::RuleFloatedCenter;
  if (floatingLayout && !ruleReplacesTile && (waiting || !hasTileSize)) {
    if (waiting) {
      workspace.AwaitFloatingPlacement(hwnd, *waiting);
    } else if (!Placement::IsHeldByFloatingLease(*workspace.Find(hwnd))) {
      // A held window remembers its lease's frame already, which stays its
      // frame if the app has just moved it.
      Placement::RememberShownFrame(workspace, hwnd, Platform::Monitors::GetMonitorEffectiveDpi(key.ResolveMonitor()));
    }
  } else {
    workspace.AwaitFloatingPlacement(hwnd, hint);
  }
  g_workspaces.Save(key, workspace);
  Placement::ArrangeWorkspace(key);
  return true;
}

// Tiles `hwnd`, a per-window floating window, as Tile Workspace does: where it
// shows is remembered first, so it floats back there if it can't fit (nothing
// for a minimized one, whose frame is offscreen). False when it isn't floating
// or must always float.
static bool TileFloatingWindow(HWND hwnd) {
  auto owner = Placement::LoadConformanceWorkspace(hwnd);
  if (!owner) return false;
  Workspace& workspace = owner->workspace;
  const WindowRecord* record = workspace.Find(hwnd);
  if (!record || record->state != ManageState::Floating) return false;
  Placement::RememberShownFrame(workspace, hwnd,
                                Platform::Monitors::GetMonitorEffectiveDpi(owner->key.ResolveMonitor()));
  if (!workspace.ActivateTiled(hwnd)) return false;
  // A minimized or maximized window joins out of the layout with its slot kept,
  // as discovery admits one (AdmitInitial), so no tile is planned for it until
  // it is restored.
  const SuspensionReason reason = Platform::Windows::GetPhysicalSuspensionReason(hwnd);
  if (reason != SuspensionReason::None) workspace.Suspend(hwnd, reason);
  g_workspaces.Save(owner->key, workspace);
  Placement::ArrangeWorkspace(owner->key, hwnd);
  return true;
}

// Gives `hwnd` the master slot as Set Master does (in BSP, the largest window's
// place), as a layout change that is refused if the windows can't fit. Nothing
// when it isn't tiled or holds that slot already.
static void MakeWindowMaster(HWND hwnd) {
  auto owner = Placement::LoadConformanceWorkspace(hwnd);
  if (!owner || !owner->workspace.IsTiled(hwnd)) return;
  const Workspace& workspace = owner->workspace;
  const OrderKeys orderKeys = LayoutPolicyOf(workspace.Layout()).orderKeys;
  const HMONITOR monitor = owner->key.ResolveMonitor();
  const HWND partner =
      orderKeys == OrderKeys::None ? nullptr : Commands::SetMasterPartner(workspace, hwnd, monitor);
  if (!partner || partner == hwnd) return;
  Workspace candidate = workspace;
  if (orderKeys == OrderKeys::SplitTree ? !candidate.SwapTiled(hwnd, partner) : !candidate.MakeMaster(hwnd)) return;
  Placement::CommitUserLayoutMutation(
      {owner->key, monitor, workspace, hwnd, Placement::UserLayoutMutationKind::Order, L"Make master (rule)"},
      std::move(candidate));
}

// Runs one command of a matching rule on the managed window `hwnd`.
// `admitted`: MultiWM has just taken the window in, and admission already
// applied Float or Tile (not so when Discovered actions run again after a
// settings reload).
static void RunRuleCommand(const WindowRule& rule, HWND hwnd, bool admitted) {
  switch (rule.treatment) {
    case WindowRuleTreatment::DefaultToFloating:
      if (admitted) return;
      if (auto owner = Placement::LoadConformanceWorkspace(hwnd); owner && owner->workspace.IsTiled(hwnd)) {
        FloatTiledWindow(owner->key, owner->workspace, hwnd,
                         Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::RuleFloatedCenter});
      }
      return;
    case WindowRuleTreatment::Tile:
      if (!admitted) TileFloatingWindow(hwnd);
      return;
    case WindowRuleTreatment::Minimize:
      ShowWindowAsync(hwnd, SW_MINIMIZE);
      return;
    case WindowRuleTreatment::Maximize:
      ShowWindowAsync(hwnd, SW_MAXIMIZE);  // MultiWM keeps its tile until it is restored.
      return;
    case WindowRuleTreatment::MakeMaster:
      MakeWindowMaster(hwnd);
      return;
    case WindowRuleTreatment::Close:
      PostMessageW(hwnd, WM_CLOSE, 0, 0);
      return;
    default:
      return;  // Properties, and Move, which only admission runs.
  }
}

// Keeps `hwnd` above other windows while a Keep on Top property matches it and
// MultiWM manages it, or, with Keep Pinned Windows on Top, while it is pinned
// to all desktops. Puts it back if the app cleared it, and makes it ordinary
// again once none of that holds. Only an "on top" MultiWM set is removed: an
// app's own (a picture-in-picture window's) stays. WM thread only.
static VOID CALLBACK OnNotOnTopAnswered(HWND hwnd, UINT, ULONG_PTR ask, LRESULT) {
  PostThreadMessageW(GetCurrentThreadId(), WM_APP_NOT_ON_TOP_ANSWERED, ask, reinterpret_cast<LPARAM>(hwnd));
}

static void ApplyKeepOnTop(HWND hwnd) {
  std::unordered_set<HWND>& ours = g_wm.ruleRuns.onTop;
  std::unordered_map<HWND, ULONG_PTR>& leaving = g_wm.ruleRuns.leavingTop;
  if (!IsWindow(hwnd)) {
    ours.erase(hwnd);
    leaving.erase(hwnd);
    return;
  }
  const bool wanted =
      (g_settings.windowRulesKeepOnTop && Platform::Windows::IsWindowTrackedInAnyState(hwnd) &&
       Platform::Windows::FindMatchingWindowRule(hwnd, WindowRuleTreatment::KeepOnTop)) ||
      // A hidden window is checked again when it shows (KeepPinnedWindowsOnTopAfterSettledPass).
      (g_settings.keepPinnedOnTop && Platform::VirtualDesktop::IsVisibleWindowPinned(hwnd));
  // Asked without waiting (SWP_ASYNCWINDOWPOS): an app that is busy, even one
  // Windows reports hung, applies the change once it handles its messages, in
  // the order asked. So "not on top" is asked even while the window doesn't
  // show "on top" yet: an earlier ask may still be waiting. Likewise "on top"
  // is asked again of a window still showing it while "not on top" may wait.
  // A WM_NULL sent after "not on top" is answered only once the app applied
  // it (measured, the app busy or hung inside or outside a handler), so until
  // that answer (NotOnTopLanded) "on top" is MultiWM's, not the app's own.
  const bool topmost = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
  constexpr UINT kFlags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS;
  if (wanted) {
    if (topmost && !leaving.contains(hwnd)) return;  // Ours already, or the app's own.
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, kFlags);
    ours.insert(hwnd);
    leaving.erase(hwnd);
  } else if (ours.erase(hwnd)) {
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, kFlags);
    const ULONG_PTR ask = ++g_wm.ruleRuns.notOnTopAsks;
    leaving[hwnd] = ask;
    SendMessageCallbackW(hwnd, WM_NULL, 0, 0, OnNotOnTopAnswered, ask);
  }
}

// WM_APP_NOT_ON_TOP_ANSWERED: `hwnd` applied MultiWM's ask number `ask` to be
// ordinary. Forgotten unless a later ask is still waiting.
static void NotOnTopLanded(HWND hwnd, ULONG_PTR ask) {
  const auto leaving = g_wm.ruleRuns.leavingTop.find(hwnd);
  if (leaving != g_wm.ruleRuns.leavingTop.end() && leaving->second == ask) g_wm.ruleRuns.leavingTop.erase(leaving);
}

// After a settled pass, for Keep Pinned Windows on Top: every window when a pin
// may have changed (no window event says so, ADR 0006), else the windows the
// pass looked at, so one that opens or shows pinned is caught. With the setting
// off, only the windows MultiWM put on top are checked, to make them ordinary.
static void KeepPinnedWindowsOnTopAfterSettledPass(const std::vector<HWND>& dirtyWindows) {
  std::unordered_set<HWND> windows;
  if (std::exchange(g_wm.ruleRuns.pinsChanged, false)) {
    // Also set after a settings reload, whose old WM thread took the answers
    // still due to it along: ask again, from this one.
    for (const auto& [hwnd, ask] : g_wm.ruleRuns.leavingTop) {
      SendMessageCallbackW(hwnd, WM_NULL, 0, 0, OnNotOnTopAnswered, ask);
    }
    windows.insert(g_wm.ruleRuns.onTop.begin(), g_wm.ruleRuns.onTop.end());
    if (g_settings.keepPinnedOnTop) {
      EnumWindows(
          [](HWND hwnd, LPARAM parameter) WINAPI -> BOOL {
            reinterpret_cast<std::unordered_set<HWND>*>(parameter)->insert(hwnd);
            return TRUE;
          },
          reinterpret_cast<LPARAM>(&windows));
    }
  } else if (g_settings.keepPinnedOnTop) {
    windows.insert(dirtyWindows.begin(), dirtyWindows.end());
  }
  for (HWND hwnd : windows) ApplyKeepOnTop(hwnd);
}

static void RunWindowRules(HWND hwnd, WindowRuleEvent event, bool admitted = false);

// Whether the workspace at `key` is on the active desktop. During a sweep of
// RunDiscoveredWindowRules the desktop is asked for once: while a switch is
// pending, each ask goes to Explorer, and actions don't switch desktops.
static bool IsRuleWorkspaceActive(const DesktopMonitorKey& key) {
  if (!g_wm.ruleRuns.sweeping) return Placement::IsWorkspaceOnActiveDesktop(key);
  std::optional<GUID>& active = g_wm.ruleRuns.sweepDesktop;
  if (!active) {
    GUID desktop{};
    if (!RuntimeLifecycle::GetActiveDesktopId(&desktop)) desktop = {};
    active = desktop;
  }
  constexpr GUID kNone{};
  return !IsEqualGUID(*active, kNone) && IsEqualGUID(*active, key.desktopId);
}

// Runs `hwnd`'s Discovered actions unless they have run since MultiWM started
// managing it, and checks its Keep on Top property then. A window just taken
// in whose title changed (to one no Exclude rule matches, say) or that came to
// the front first also runs those actions now: the events found it unmanaged.
static void RunDiscoveredCommandsOnce(HWND hwnd) {
  if (!g_wm.ruleRuns.discovered.insert(hwnd).second) return;
  const bool admitted = !g_wm.ruleRuns.managedBeforeReload.erase(hwnd);
  const auto titled = g_wm.ruleRuns.titleManageable.find(hwnd);
  const bool titleChanged = titled != g_wm.ruleRuns.titleManageable.end() && titled->second;
  if (titled != g_wm.ruleRuns.titleManageable.end()) g_wm.ruleRuns.titleManageable.erase(titled);
  ApplyKeepOnTop(hwnd);
  RunWindowRules(hwnd, kRuleOnDiscovered, admitted);
  if (admitted && titleChanged) RunWindowRules(hwnd, kRuleOnTitleChange);
  if (g_wm.ruleRuns.pendingFocus == hwnd) {
    g_wm.ruleRuns.pendingFocus = nullptr;
    if (g_settings.windowRulesWatchFocus) RunWindowRules(hwnd, kRuleOnFocus);
  }
}

// Runs, in settings order, the actions of every rule that runs on `event` and
// matches the managed window `hwnd`. A Run once rule runs at most once per
// window, on whichever of its events comes first; a window's Discovered
// actions always come before any other. Of Float and Tile, only the first
// matching one runs, as when a window is admitted. `admitted`: see
// RunRuleCommand. WM thread only.
static void RunWindowRules(HWND hwnd, WindowRuleEvent event, bool admitted) {
  // Nothing to run, or to wait for, when no action runs on `event`.
  if (std::ranges::none_of(g_settings.windowRules, [&](const WindowRule& rule) {
        return !IsRuleProperty(rule.treatment) && (rule.events & event);
      }) ||
      !IsWindow(hwnd)) {
    return;
  }
  // Actions change the window's workspace, which must be on the active desktop
  // (and the only one that owns it). Until it is, the event waits rather than
  // spend a Run once rule on nothing (RunPendingRuleEvents).
  const std::vector<DesktopMonitorKey> owners = g_workspaces.OwnersOf(hwnd);
  if (owners.empty()) return;
  if (owners.size() != 1 || !IsRuleWorkspaceActive(owners.front())) {
    g_wm.ruleRuns.pendingEvents[hwnd] |= event;
    return;
  }
  // A pin runs no actions (ADR 0006). Its Discovered actions wait until it is
  // unpinned, as for an inactive desktop, rather than count as run; its other
  // events are dropped.
  GUID desktopId{};
  if (!g_workspaces.OwnersWhereRecord(hwnd, [](const WindowRecord& record) { return record.pinned; }).empty() ||
      (Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &desktopId) &&
       Platform::VirtualDesktop::IsPinnedDesktopId(desktopId))) {
    if (event == kRuleOnDiscovered) g_wm.ruleRuns.pendingEvents[hwnd] |= event;
    return;
  }
  if (event != kRuleOnDiscovered) RunDiscoveredCommandsOnce(hwnd);
  SharedRules::LazyWindowFacts facts(hwnd, Platform::Windows::GetWindowProcessName);
  // A copy: actions call into Windows, where a window's destruction can be
  // handled and its entry erased.
  std::vector<uint64_t> ranBefore;
  if (const auto done = g_wm.ruleRuns.ran.find(hwnd); done != g_wm.ruleRuns.ran.end()) ranBefore = done->second;
  // Commands of one rule share its match groups: match each rule once.
  std::vector<std::pair<int, bool>> matched;
  std::vector<uint64_t> ranOnce;
  bool placed = false;  // A Float or Tile ran.
  for (const WindowRule& rule : g_settings.windowRules) {
    if (IsRuleProperty(rule.treatment) || !(rule.events & event)) continue;
    if (rule.runOnce && std::ranges::find(ranBefore, rule.runKey) != ranBefore.end()) continue;
    const bool placement =
        rule.treatment == WindowRuleTreatment::DefaultToFloating || rule.treatment == WindowRuleTreatment::Tile;
    if (placement && placed) continue;
    auto known = std::find_if(matched.begin(), matched.end(),
                              [&](const auto& entry) { return entry.first == rule.ruleNumber; });
    if (known == matched.end()) {
      matched.emplace_back(rule.ruleNumber, SharedRules::RuleMatchesWindow(rule, facts));
      known = matched.end() - 1;
    }
    if (!known->second) continue;
    placed |= placement;
    RunRuleCommand(rule, hwnd, admitted);
    ++Diagnostics::g_runtime.counters.windowRuleCommands;
    Diagnostics::RecordEvent(L"window rule %d command %d hwnd=%p event=%u", rule.ruleNumber,
                             static_cast<int>(rule.treatment), hwnd, static_cast<unsigned>(event));
    if (rule.runOnce && std::find(ranOnce.begin(), ranOnce.end(), rule.runKey) == ranOnce.end()) {
      ranOnce.push_back(rule.runKey);
    }
  }
  if (!ranOnce.empty()) {
    std::vector<uint64_t>& ran = g_wm.ruleRuns.ran[hwnd];
    ran.insert(ran.end(), ranOnce.begin(), ranOnce.end());
  }
}

// Runs the events that waited for their window's desktop (RunWindowRules), for
// each window whose desktop is now active. Discovered first, as always. A
// waiting Discovered event runs as after a settings reload: admission may not
// have applied Float or Tile, and both do nothing if already so.
static void RunPendingRuleEvents() {
  // A copy: the desktop check and the actions call into Windows, where a
  // window's destruction can be handled and its entry erased.
  std::vector<HWND> waiting;
  for (const auto& entry : g_wm.ruleRuns.pendingEvents) waiting.push_back(entry.first);
  for (HWND hwnd : waiting) {
    const std::vector<DesktopMonitorKey> owners = g_workspaces.OwnersOf(hwnd);
    if (owners.size() != 1 || !IsRuleWorkspaceActive(owners.front())) continue;
    const auto entry = g_wm.ruleRuns.pendingEvents.find(hwnd);
    if (entry == g_wm.ruleRuns.pendingEvents.end()) continue;
    const uint8_t events = entry->second;
    g_wm.ruleRuns.pendingEvents.erase(entry);
    for (const WindowRuleEvent event : {kRuleOnDiscovered, kRuleOnTitleChange, kRuleOnFocus}) {
      if (events & event) RunWindowRules(hwnd, event);
    }
  }
}

// Runs the Discovered commands of every managed window that hasn't had them.
// A window MultiWM stopped managing is discovered afresh if it comes back, as
// admission floats it afresh, and loses an "on top" MultiWM gave it. After a
// settings change, every window's Keep on Top is checked again. Called once
// windows may have been admitted: after a settled pass, and after Tile
// Workspace. WM thread only.
static void RunDiscoveredWindowRules() {
  // Windows MultiWM stopped managing by other paths than ForgetWindowFromOwners.
  auto unmanaged = [](HWND hwnd) { return !Platform::Windows::IsWindowTrackedInAnyState(hwnd); };
  std::erase_if(g_wm.ruleRuns.discovered, unmanaged);
  std::erase_if(g_wm.ruleRuns.managedBeforeReload, unmanaged);
  std::erase_if(g_wm.ruleRuns.ran, [&](const auto& entry) { return unmanaged(entry.first); });
  std::erase_if(g_wm.ruleRuns.pendingEvents, [&](const auto& entry) { return unmanaged(entry.first); });
  const std::vector<HWND> onTop(g_wm.ruleRuns.onTop.begin(), g_wm.ruleRuns.onTop.end());
  for (HWND hwnd : onTop) {
    if (unmanaged(hwnd)) ApplyKeepOnTop(hwnd);
  }
  const std::vector<HWND> known = g_workspaces.KnownWindows();
  if (!g_wm.ruleRuns.onTopChecked) {
    g_wm.ruleRuns.onTopChecked = true;
    for (HWND hwnd : onTop) ApplyKeepOnTop(hwnd);
    for (HWND hwnd : known) ApplyKeepOnTop(hwnd);
  }
  const bool outermost = !g_wm.ruleRuns.sweeping;
  g_wm.ruleRuns.sweeping = true;
  for (HWND hwnd : known) RunDiscoveredCommandsOnce(hwnd);
  RunPendingRuleEvents();
  if (outermost) {
    g_wm.ruleRuns.sweeping = false;
    g_wm.ruleRuns.sweepDesktop.reset();
  }
}

}  // namespace Reconcile
