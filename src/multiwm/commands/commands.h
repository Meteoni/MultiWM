// Hotkey and tray commands, and the policy for completed user drags and resizes.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Commands {

enum class TileDropZone { Center, Left, Right, Top, Bottom };

struct TiledDropTarget {
  HWND window;
  TileDropZone zone;
  bool operator==(const TiledDropTarget&) const = default;
};

// The edge a drop onto `target` splits, as a merge's edge drop. No value for a
// center drop, which never merges.
static std::optional<Placement::BspEdgeDrop> MergeEdgeDrop(const TiledDropTarget& target) {
  using Placement::TileEdge;
  switch (target.zone) {
    case TileDropZone::Left: return Placement::BspEdgeDrop{target.window, TileEdge::Left};
    case TileDropZone::Right: return Placement::BspEdgeDrop{target.window, TileEdge::Right};
    case TileDropZone::Top: return Placement::BspEdgeDrop{target.window, TileEdge::Top};
    case TileDropZone::Bottom: return Placement::BspEdgeDrop{target.window, TileEdge::Bottom};
    case TileDropZone::Center: break;
  }
  return std::nullopt;
}

// The foreground window with a copy of the workspace that owns its desktop and
// monitor. No value without a foreground window or a saved workspace there.
struct ForegroundWorkspace {
  HWND foreground = nullptr;
  HMONITOR monitor = nullptr;
  DesktopMonitorKey key{};
  Workspace workspace;
};

static std::optional<ForegroundWorkspace> LoadForegroundWorkspace(
    HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ForegroundWorkspace current;
  if (!foreground) return std::nullopt;
  const HWND hung = Platform::Windows::HungWindowOfGhost(foreground);
  current.foreground = hung ? hung : foreground;
  current.monitor = Platform::Windows::GetWindowPhysicalMonitor(current.foreground);
  GUID desktopId{};
  if (!current.monitor ||
      !Platform::VirtualDesktop::GetWindowDesktopIdSafe(current.foreground, &desktopId) ||
      !DesktopMonitorKey::FromHMonitor(desktopId, current.monitor, &current.key) ||
      !g_workspaces.Load(current.key, &current.workspace)) {
    return std::nullopt;
  }
  if (!g_workspaces.OwnersWhereRecord(current.foreground,
          [](const WindowRecord& record) { return record.pinned; }).empty()) {
    return std::nullopt;
  }
  return current;
}

// A window command that does nothing says why, rather than failing silently
// (Show Toasts permitting). On the focused window's monitor when known.
static void ReportCommandRefused(const wchar_t* text, const std::optional<ForegroundWorkspace>& current) {
  TrayUi::ShowCommandFailureToast(text, current ? current->monitor : nullptr);
}

// The command found no window to act on: MultiWM doesn't manage the focused
// window, or knows it but doesn't tile it (floating, minimized or maximized).
static void ReportNoTargetWindow(const std::optional<ForegroundWorkspace>& current) {
  const bool known = current && current->workspace.HasRecord(current->foreground);
  ReportCommandRefused(known ? L"This window isn't tiled" : L"This window isn't managed", current);
}

// True when `workspace`'s layout keeps no order to change (the Floating
// layout); `*why` is what the refused command says: a paused workspace is in
// the Floating layout too, but the user sees its paused layout.
static bool HasNoTiledOrder(const Workspace& workspace, const wchar_t** why) {
  if (LayoutPolicyOf(workspace.Layout()).orderKeys != OrderKeys::None) return false;
  *why = workspace.PausedLayout() ? L"Tiling is paused" : L"Not available in the Floating layout";
  return true;
}

// BSP has no master, so Set Master trades places with the largest window as
// shown. `focused`, a tiled window, is returned when it is the largest or
// within 1% of it, so two even halves don't swap for nothing; ties go to the
// first. Pure; `workArea` and `gap` are physical.
static HWND LargestBspWindow(const Workspace& workspace, HWND focused, const RECT& workArea, LONG gap) {
  const std::vector<RECT> cells = Model::PlanBspCells(workspace, workArea, gap).rects;
  const size_t focusedIndex = workspace.TiledIndex(focused);
  if (cells.empty() || focusedIndex >= cells.size()) return nullptr;
  size_t largest = 0;
  for (size_t i = 1; i < cells.size(); ++i) {
    if (Layout::RectAreaLL(cells[i]) > Layout::RectAreaLL(cells[largest])) largest = i;
  }
  if (Layout::RectAreaLL(cells[focusedIndex]) * 100 >= Layout::RectAreaLL(cells[largest]) * 99) return focused;
  return workspace.TiledWindows()[largest];
}

// The window Set Master swaps `focused` with: the master (the first window),
// or in a split tree the largest one. Null when the work area can't be read.
static HWND SetMasterPartner(const Workspace& workspace, HWND focused, HMONITOR monitor) {
  if (LayoutPolicyOf(workspace.Layout()).orderKeys != OrderKeys::SplitTree) return workspace.TiledWindows().front();
  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) return nullptr;
  return LargestBspWindow(workspace, focused, metrics.workArea, metrics.gap);
}

// Moves the focused window to the master slot (in BSP, the largest window's place).
void SwapMaster(HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ++Diagnostics::g_runtime.counters.swapMasterCommands;
  auto current = LoadForegroundWorkspace(foreground);
  if (!current) return ReportNoTargetWindow(current);
  const Workspace& workspace = current->workspace;
  const wchar_t* refused = nullptr;
  if (HasNoTiledOrder(workspace, &refused)) return ReportCommandRefused(refused, current);
  const OrderKeys orderKeys = LayoutPolicyOf(workspace.Layout()).orderKeys;

  const HWND focused = Platform::Windows::ResolveToTiledWindow(current->foreground, workspace.TiledWindows());
  if (!focused) return ReportNoTargetWindow(current);
  const bool tree = orderKeys == OrderKeys::SplitTree;
  const HWND oldMaster = SetMasterPartner(workspace, focused, current->monitor);
  if (!oldMaster) return;
  if (focused == oldMaster) {
    return ReportCommandRefused(tree ? L"Already the largest window" : L"Already the master window", current);
  }
  Workspace candidate = workspace;
  if (tree ? !candidate.SwapTiled(focused, oldMaster) : !candidate.MakeMaster(focused)) return;
  if (!Placement::CommitUserLayoutMutation({current->key, current->monitor, workspace, focused,
                                            Placement::UserLayoutMutationKind::Order, L"Set master"},
                                           std::move(candidate))) {
    return;
  }
  Diagnostics::RecordEvent(L"Swap Master old=%p new=%p", oldMaster, focused);
}

// In a split tree, rotates the focused window's parent split a quarter turn:
// clockwise, A|B becomes A over B; counter-clockwise, B over A. Each side keeps
// its share. When the quarter turn doesn't fit, rotates a half turn instead
// (B|A). False, doing nothing, when the layout has no split tree or the focused
// window shares no shown split.
static bool RotateFocusedSplit(bool clockwise, HWND foreground) {
  auto current = LoadForegroundWorkspace(foreground);
  if (!current || LayoutPolicyOf(current->workspace.Layout()).orderKeys != OrderKeys::SplitTree) return false;
  const Workspace& workspace = current->workspace;
  const HWND focused = Platform::Windows::ResolveToTiledWindow(current->foreground, workspace.TiledWindows());
  if (!focused) return false;
  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(current->monitor, &metrics)) return true;
  const BspTree& tree = workspace.Bsp();
  const size_t leaf = tree.FindLeaf(focused);
  const size_t divider = leaf == BspTree::kNotFound ? BspTree::kNotFound : tree.Parent(leaf);
  const auto shown = Model::PlanBspCells(workspace, metrics.workArea, metrics.gap);
  if (std::ranges::none_of(shown.splits, [divider](const Layout::BspSplit& split) { return split.node == divider; })) {
    return false;
  }

  // Choose between the quarter and the half turn with the windows' current
  // minimum sizes. The commit refreshes them too, and would otherwise refuse a
  // quarter turn planned with outdated ones instead of falling back.
  Workspace refreshed = workspace;
  if (Placement::RefreshWorkspaceNativeConstraints(refreshed, true, L"rotate split")) {
    g_workspaces.Save(current->key, refreshed);
  }
  using Kind = Placement::UserLayoutMutationKind;
  Placement::UserLayoutMutation mutation{current->key, current->monitor, refreshed, focused, Kind::BspRotate,
                                         L"Rotate split"};
  mutation.limitsJustAsked = true;
  const Layout::Axis axis =
      tree.Nodes()[divider].direction.value_or(Layout::DefaultBspSplitAxis(tree, divider, metrics.workArea));
  Workspace candidate = refreshed;
  Layout::TurnBspSplit(candidate, divider, metrics.workArea);
  // Clockwise, the left side goes on top and the top side goes right.
  if (clockwise == (axis == Layout::Axis::Y)) candidate.SwapBspSplitSides(divider);
  const bool halfTurn = !Placement::PlanUserLayoutMutation(mutation, candidate, metrics);
  if (halfTurn) {
    candidate = refreshed;
    candidate.SwapBspSplitSides(divider);
    mutation.kind = Kind::Order;
  }
  if (Placement::CommitUserLayoutMutation(mutation, std::move(candidate))) {
    Diagnostics::RecordEvent(L"BSP split rotated hwnd=%p clockwise=%d half=%d", focused, clockwise, halfTurn);
  }
  return true;
}

// Moves the focused tiled window one slot toward or away from the front of the
// workspace's logical order. The operation is deliberately non-wrapping so the
// first and last slots remain stable boundaries.
static void MoveFocusedWindowOneSlot(bool promote, HWND foreground) {
  auto current = LoadForegroundWorkspace(foreground);
  if (!current) return ReportNoTargetWindow(current);
  const wchar_t* refused = nullptr;
  if (HasNoTiledOrder(current->workspace, &refused)) return ReportCommandRefused(refused, current);
  const DesktopMonitorKey& key = current->key;
  const Workspace& workspace = current->workspace;

  HWND resolved = Platform::Windows::ResolveToTiledWindow(current->foreground, workspace.TiledWindows());
  if (!resolved) return ReportNoTargetWindow(current);

  const size_t index = workspace.TiledIndex(resolved);
  const size_t count = workspace.ActiveCount();
  if (index >= count) return;

  if (promote && index == 0) return ReportCommandRefused(L"Already first", current);
  if (!promote && index + 1 >= count) return ReportCommandRefused(L"Already last", current);

  const size_t otherIndex = promote ? index - 1 : index + 1;
  HWND other = workspace.TiledWindows()[otherIndex];
  Workspace candidate = workspace;
  if (!candidate.SwapTiled(resolved, other)) return;
  if (!Placement::CommitUserLayoutMutation(
          {key, current->monitor, workspace, resolved, Placement::UserLayoutMutationKind::Order,
           promote ? L"Promote" : L"Demote"},
          std::move(candidate))) {
    return;
  }

  Diagnostics::RecordEvent(
      promote ? L"Promote Window hwnd=%p from=%zu to=%zu"
              : L"Demote Window hwnd=%p from=%zu to=%zu",
      resolved, index, otherIndex);
}

// In BSP, Promote rotates the focused split counter-clockwise and Demote
// clockwise; without a split to rotate, both move the window one slot.
void PromoteFocusedWindow(HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ++Diagnostics::g_runtime.counters.promoteWindowCommands;
  if (!RotateFocusedSplit(false, foreground)) MoveFocusedWindowOneSlot(true, foreground);
}

void DemoteFocusedWindow(HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ++Diagnostics::g_runtime.counters.demoteWindowCommands;
  if (!RotateFocusedSplit(true, foreground)) MoveFocusedWindowOneSlot(false, foreground);
}

// Where Float Focused puts a tiled window. In Manual mode, back where the user
// left it before tiling (its remembered frame, if still on this monitor and
// reachable), as a second Tile Workspace would: the user placed it there.
// In Automatic mode the remembered frame may be old or one the app chose, so
// the window is centered at its floating size.
static Placement::FloatingPlacementHint FloatFocusedPlacement() {
  using Intent = Placement::FloatingPlacementIntent;
  return {RuntimeLifecycle::IsAutomaticMode() ? Intent::CenterWithFloatingSize : Intent::RestoreWorkspaceFrame};
}

void FloatFocusedWindow() {
  ++Diagnostics::g_runtime.counters.floatFocusedCommands;
  auto current = LoadForegroundWorkspace();
  if (!current) return ReportNoTargetWindow(current);
  const DesktopMonitorKey& key = current->key;
  Workspace& workspace = current->workspace;

  // Explicit floating also cancels a queued overflow of this focused HWND.
  g_wm.CancelPendingOverflow(current->foreground);
  HWND tiled = Platform::Windows::ResolveToTiledWindow(current->foreground, workspace.TiledWindows());
  if (!tiled) {
    const WindowRecord* record = workspace.Find(current->foreground);
    if (record && record->state == ManageState::Floating) return ReportCommandRefused(L"Already floating", current);
    return ReportNoTargetWindow(current);
  }

  // In the Floating layout (a paused workspace too) the window already floats:
  // it isn't moved, only marked to stay floating when the workspace tiles again.
  const bool floatingLayout = workspace.Layout() == TileLayout::Floating;
  if (!Reconcile::FloatTiledWindow(key, workspace, tiled, FloatFocusedPlacement())) return;
  if (floatingLayout) TrayUi::ShowStatusToast(L"Marked as floating", current->monitor);
  Wh_Log(L"Focused window floated %p", tiled);
  Diagnostics::RecordEvent(L"Float Focused hwnd=%p", tiled);
}

// Asks the focused window to close, as Alt+F4 does: the app may still ask to
// save, and a hung app's ghost offers to end it. Never the desktop or taskbar,
// where Alt+F4 would open Shut Down Windows, nor the Alt+Tab switcher; with
// those focused, nothing happens.
void CloseFocusedWindow(HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  wchar_t className[64];
  if (!foreground || Platform::Windows::IsTaskSwitcher(foreground) ||
      (GetClassNameW(foreground, className, ARRAYSIZE(className)) &&
       SharedRules::IsIgnoredWindowClass(className) && !Platform::Windows::HungWindowOfGhost(foreground))) {
    return;
  }
  if (!PostMessageW(foreground, WM_SYSCOMMAND, SC_CLOSE, 0)) {
    // An administrator's window, which explorer.exe may not send to.
    TrayUi::ShowCommandFailureToast(L"Windows didn't let MultiWM close that window",
                                    Platform::Windows::GetWindowPhysicalMonitor(foreground));
    return;
  }
  Diagnostics::RecordEvent(L"Close window hwnd=%p", foreground);
}

// The window a size command acts on, or nullptr. A focused per-window floating
// window (floated by a rule, Alt+F or a drag) is the target itself, never its
// owner's tile. Otherwise the focused window resolves to the tiled window it
// belongs to: itself or an owner.
static HWND ResolveSizeCommandTarget(const Workspace& workspace, HWND focused) {
  const WindowRecord* record = workspace.Find(focused);
  if (record && record->state == ManageState::Floating) return focused;
  return Platform::Windows::ResolveToTiledWindow(focused, workspace.TiledWindows());
}

// The window a size command acts on, with a copy of its workspace. `floating`
// when it is sized as a floating window: a per-window floating record, or a
// member of the Floating layout.
struct FocusedMember {
  DesktopMonitorKey key{};
  HMONITOR monitor = nullptr;
  Workspace workspace;
  HWND hwnd = nullptr;
  bool floating = false;
};

static std::optional<FocusedMember> LoadFocusedMember(std::optional<ForegroundWorkspace>& current) {
  if (!current) return std::nullopt;
  const HWND target = ResolveSizeCommandTarget(current->workspace, current->foreground);
  if (!target) return std::nullopt;

  FocusedMember focused;
  focused.key = std::move(current->key);
  focused.monitor = current->monitor;
  focused.workspace = std::move(current->workspace);
  focused.hwnd = target;
  const WindowRecord* record = focused.workspace.Find(focused.hwnd);
  focused.floating = focused.workspace.Layout() == TileLayout::Floating ||
                     (record && record->state == ManageState::Floating);
  if (!focused.floating) Placement::RefreshWorkspaceGhostSizes(focused.workspace);
  return focused;
}

// Runs `step` (a Placement::…Directly function) on the focused window outside
// any workspace. `move` when it moves the window rather than resizing it, for
// the toasts.
static void StepFocusedWindowDirectly(
    HWND foreground, const wchar_t* action, bool move,
    const std::optional<ForegroundWorkspace>& current,
    const std::function<Placement::StepResult(HWND, HMONITOR)>& step) {
  // An explicit size or move command also applies to pins and windows excluded from tiling.
  // Keep ordinary tracked windows on the workspace path even during a desktop switch.
  GUID desktop{};
  if (!foreground || !Platform::VirtualDesktop::GetWindowDesktopIdSafe(foreground, &desktop) ||
      (!Platform::VirtualDesktop::IsPinnedDesktopId(desktop) &&
       (Platform::Windows::IsWindowTrackedInAnyState(foreground) ||
        !Platform::VirtualDesktop::IsCurrentDesktop(desktop)))) {
    return ReportNoTargetWindow(current);
  }
  const HMONITOR monitor = Platform::Windows::GetWindowPhysicalMonitor(foreground);
  if (!monitor || !IsWindowEnabled(foreground) || Platform::Windows::HungWindowOfGhost(foreground) ||
      Platform::Windows::IsSuspendedOrCloaked(foreground)) {
    return ReportCommandRefused(move ? L"This window can't be moved" : L"This window can't be resized", current);
  }

  const Placement::StepResult result = step(foreground, monitor);
  if (result == Placement::StepResult::Done) {
    Diagnostics::RecordEvent(L"%ls hwnd=%p", action, foreground);
  } else if (!move || result == Placement::StepResult::Failed) {  // A move at the edge is silent.
    TrayUi::ShowCommandFailureToast(move ? L"Couldn't move this window" : L"Couldn't resize this window", monitor);
  }
}

// Grow, Shrink (`direction` 1 or -1) or Reset Size (0) outside any workspace.
static void ResizeFocusedWindowDirectly(
    HWND foreground, int direction, const wchar_t* action,
    const std::optional<ForegroundWorkspace>& current) {
  StepFocusedWindowDirectly(foreground, action, false, current, [direction](HWND hwnd, HMONITOR monitor) {
    return Placement::ResizeWindowDirectly(hwnd, monitor, direction);
  });
}

// Commits a tiled window-size change like a resize drag: validated against
// cached minimums, kept for rollback, then arranged with the window preferred.
static void CommitWindowSizeChange(FocusedMember& focused, Workspace candidate, const wchar_t* action) {
  if (!Placement::CommitUserLayoutMutation(
          {focused.key, focused.monitor, focused.workspace, focused.hwnd, Placement::UserLayoutMutationKind::Resize,
           action},
          std::move(candidate))) {
    return;
  }
  Diagnostics::RecordEvent(L"%ls hwnd=%p", action, focused.hwnd);
}

// Grows or shrinks the focused window by one step (hotkeys.WindowSize).
void StepFocusedWindowSize(bool grow) {
  if (grow) {
    ++Diagnostics::g_runtime.counters.growWindowCommands;
  } else {
    ++Diagnostics::g_runtime.counters.shrinkWindowCommands;
  }
  const wchar_t* action = grow ? L"Grow window" : L"Shrink window";
  const HWND foreground = Platform::Windows::ReadForegroundWindow();
  auto current = LoadForegroundWorkspace(foreground);
  auto focused = LoadFocusedMember(current);
  if (!focused) return ResizeFocusedWindowDirectly(foreground, grow ? 1 : -1, action, current);

  // A press that can't move the window says why, rather than doing nothing
  // silently. Rejections by the layout check report their own message.
  auto reportNoRoom = [&] {
    TrayUi::ShowCommandFailureToast(grow ? L"No room to grow" : L"Already at its smallest size",
                                    focused->monitor);
  };

  if (focused->floating) {
    if (Platform::Windows::GhostWindowOf(focused->hwnd)) {
      TrayUi::ShowCommandFailureToast(L"This window can't be resized", focused->monitor);
    } else if (Placement::StepFloatingWindowSize(focused->key, focused->workspace, focused->hwnd, grow ? 1 : -1)) {
      g_workspaces.Save(focused->key, focused->workspace);
      Diagnostics::RecordEvent(L"%ls floating hwnd=%p", action, focused->hwnd);
    } else {
      reportNoRoom();
    }
    return;
  }
  if (focused->workspace.Layout() == TileLayout::Monocle) {
    TrayUi::ShowCommandFailureToast(L"Nothing to resize in Monocle", focused->monitor);
    return;
  }

  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(focused->monitor, &metrics)) return;
  Workspace candidate = focused->workspace;
  if (!candidate.StepTiledSize(
          metrics.workArea, metrics.gap, candidate.TiledIndex(focused->hwnd), grow,
          g_settings.resizeStepPercent)) {
    reportNoRoom();
    return;
  }
  CommitWindowSizeChange(*focused, std::move(candidate), action);
}

// Returns the focused window to its default size. A tiled window gets the
// layout default and keeps its position. A floating window is placed as if it
// were newly admitted (NewWindowCenter): centered at its rule's Floating Size,
// else the default floating size; a Floating Size of "App" keeps its size.
void ResetFocusedWindowSize() {
  ++Diagnostics::g_runtime.counters.resetWindowSizeCommands;
  const HWND foreground = Platform::Windows::ReadForegroundWindow();
  auto current = LoadForegroundWorkspace(foreground);
  auto focused = LoadFocusedMember(current);
  if (!focused) return ResizeFocusedWindowDirectly(foreground, 0, L"Reset window size", current);

  if (focused->floating) {
    Placement::FloatingPlacementHint hint;
    hint.intent = Placement::FloatingPlacementIntent::NewWindowCenter;
    // Saved either way: a placement the app didn't answer waits for its retry.
    const bool placed = Placement::PlaceFloatingWindowByHint(focused->key, focused->workspace, focused->hwnd, hint);
    g_workspaces.Save(focused->key, focused->workspace);
    if (placed) Diagnostics::RecordEvent(L"Reset window size floating hwnd=%p", focused->hwnd);
    return;
  }

  if (focused->workspace.Layout() == TileLayout::Monocle) {
    TrayUi::ShowCommandFailureToast(L"Nothing to resize in Monocle", focused->monitor);
    return;
  }
  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(focused->monitor, &metrics)) return;
  Workspace candidate = focused->workspace;
  if (!candidate.ResetTiledSize(
          metrics.workArea, metrics.gap, candidate.TiledIndex(focused->hwnd),
          g_settings.masterPercent / 100.0)) {
    // Nothing to reset: already at the layout's default, or the only window.
    TrayUi::ShowCommandFailureToast(L"Already at its default size", focused->monitor);
    return;
  }
  CommitWindowSizeChange(*focused, std::move(candidate), L"Reset window size");
}

// Collects local space-related floats so a user command can report them together.
class CommandReleaseScope {
 public:
  CommandReleaseScope() { g_wm.commandReleases = &released_; }
  ~CommandReleaseScope() { g_wm.commandReleases = nullptr; }
  CommandReleaseScope(const CommandReleaseScope&) = delete;
  CommandReleaseScope& operator=(const CommandReleaseScope&) = delete;
  const std::vector<SpaceFloat>& Released() const { return released_; }

 private:
  std::vector<SpaceFloat> released_;
};

// Pauses `workspace`, tiled at `key` (see the Vocabulary in CONTRIBUTING.md):
// it enters the Floating layout as any layout change does, so each window goes
// to its remembered frame or stays where it is
// (Placement::AwaitRememberedFloatingFrames), and keeps the layout it was in.
// `action` names the command in logs. True when paused.
static bool EnterPause(const DesktopMonitorKey& key, HMONITOR monitor, const Workspace& workspace,
                       const wchar_t* action) {
  Workspace candidate = workspace;
  if (!candidate.Pause()) return false;
  const TileLayout layout = *candidate.PausedLayout();
  if (!Placement::CommitUserLayoutMutation(
          {key, monitor, workspace, nullptr, Placement::UserLayoutMutationKind::LayoutChange, action},
          std::move(candidate))) {
    return false;
  }
  TrayUi::RefreshForMonitor(monitor);
  Diagnostics::RecordEvent(L"workspace paused action=%ls desktop=%08X monitorId=%ls layout=%d", action,
                           key.desktopId.Data1, key.monitor.deviceId.c_str(), static_cast<int>(layout));
  return true;
}

// True when a workspace that isn't paused, in `layout` and with or without
// layout members (Workspace::HasLayoutMembers), has nothing to pause: nothing
// tiles there. Pause Tiling and the Alt+T toggle both ask. An empty Automatic
// workspace still pauses: it would tile its next window.
static bool NothingToPause(TileLayout layout, bool hasLayoutMembers) {
  return layout == TileLayout::Floating || (RuntimeLifecycle::IsManualMode() && !hasLayoutMembers);
}

// Catch windows that have yet to be discovered when a pause ends. If they tile
// now, remember their current frames for the next pause.
static void DiscoverAfterPause(HMONITOR monitor) {
  if (RuntimeLifecycle::IsAutomaticMode()) Reconcile::DiscoverCurrentWorkspaceOnMonitor(monitor, true);
}

// Tile Workspace Toggles: pauses `workspace`, tiled at `key`, which puts its
// windows back where they were before Tile Workspace tiled them.
static void ToggleTilingOff(const DesktopMonitorKey& key, HMONITOR monitor, const Workspace& workspace) {
  EnterPause(key, monitor, workspace, L"Tile Workspace toggle");
}

// Leaves the Floating layout of `workspace`, paused at `key`, for the layout it
// was paused from, and saves it. Each window's current frame is remembered
// first, so the next toggle puts it back there. Tile Workspace then tiles it as
// usual; the toggle that paused it can no longer roll back.
static void PrepareToTileAgain(const DesktopMonitorKey& key, HMONITOR monitor, Workspace workspace) {
  const std::optional<TileLayout> layout = workspace.PausedLayout();
  if (!layout) return;
  Placement::g_pendingProofs.DiscardLayoutMutation(key);
  Placement::RememberFloatingLayoutFrames(workspace, Platform::Monitors::GetMonitorEffectiveDpi(monitor));
  for (HWND hwnd : workspace.TiledWindows()) Placement::CancelConformanceLease(hwnd);
  workspace.SetLayout(*layout);
  g_workspaces.Save(key, workspace);
}

// Tile Workspace (hotkey or tray): reconcile membership and explicitly adopt the
// user's current geometry. Automatic events never call this with
// adoptCurrentGeometry=true. Like every user command, the WM thread reports any
// window it tried to tile but had to float.
//
// With Tile Workspace Toggles in Manual mode, a workspace with tiled windows is
// paused instead (ToggleTilingOff). A paused workspace, however it was paused,
// is tiled again in its earlier layout, whatever the mode or setting.
void TileWindows(HMONITOR monitor = nullptr) {
  ++Diagnostics::g_runtime.counters.tileCommands;
  if (!monitor) monitor = Platform::Monitors::GetWorkspaceCommandMonitor();
  if (!monitor) return;

  DesktopMonitorKey currentKey{};
  Workspace current;
  if (Platform::Monitors::GetCurrentWorkspaceKey(monitor, &currentKey) && g_workspaces.Load(currentKey, &current)) {
    if (current.PausedLayout()) {
      PrepareToTileAgain(currentKey, monitor, current);
    } else if (Reconcile::TileWorkspaceToggles() && !NothingToPause(current.Layout(), current.HasLayoutMembers())) {
      ToggleTilingOff(currentKey, monitor, current);
      return;
    }
  }

  std::vector<DesktopMonitorKey> changedKeys;
  Reconcile::ReconcileKnownWindows(Reconcile::ReconcileScope::All, &changedKeys);

  DesktopMonitorKey targetKey{};
  if (!Platform::Monitors::GetCurrentWorkspaceKey(monitor, &targetKey)) return;
  if (!Reconcile::EnsureWorkspaceFromSnapshot(monitor, true, &changedKeys)) return;

  // Ensure other affected current workspaces also lose stale slots. Keep the
  // target workspace until after geometry adoption so manual tiling does not
  // overwrite the user's geometry before capturing it.
  for (const auto& key : changedKeys) {
    if (key != targetKey) Placement::ArrangeWorkspace(key);
  }

  Reconcile::RunDiscoveredWindowRules();
  TrayUi::RefreshForMonitor(monitor);
  Wh_Log(L"Manual tile/global reconcile completed");
  Diagnostics::RecordEvent(L"Tile Workspace command completed monitor=%p", monitor);
}

// Commits the layout change `candidate` as a user layout mutation, then presents
// it. Rejection keeps the user's layout; validation may still refresh native reports.
static bool CommitWorkspaceLayoutChange(
    const DesktopMonitorKey& key, HMONITOR monitor,
    const Workspace& workspace, Workspace candidate) {
  const TileLayout layout = candidate.Layout();
  if (!Placement::CommitUserLayoutMutation(
          {key, monitor, workspace, nullptr, Placement::UserLayoutMutationKind::LayoutChange, L"Change layout"},
          std::move(candidate))) {
    return false;
  }
  TrayUi::RefreshForMonitor(monitor);
  TrayUi::ShowLayoutToast(layout, monitor);
  return true;
}

// Loads `key`, the current workspace on `monitor`, for a workspace command. One
// not saved yet is made: in Automatic mode by discovering its windows, which
// saves it; in Manual mode as an empty default, which only `*created`
// (optional) marks, for the caller to save if it keeps it. False when Automatic
// discovery can't make it.
static bool LoadCommandWorkspace(HMONITOR monitor, const DesktopMonitorKey& key, Workspace* state,
                                 bool* created = nullptr) {
  if (created) *created = false;
  if (g_workspaces.Load(key, state)) return true;
  if (RuntimeLifecycle::IsAutomaticMode()) {
    return Reconcile::EnsureWorkspaceFromSnapshot(monitor, false) && g_workspaces.Load(key, state);
  }
  *state = Reconcile::MakeDefaultWorkspace(key);
  if (created) *created = true;
  return true;
}

// Advances the current workspace layout and invalidates layout-specific hints in
// suspended slots before persisting, arranging, and updating UI feedback.
void CycleCurrentWorkspaceLayout(HMONITOR monitor = nullptr) {
  ++Diagnostics::g_runtime.counters.layoutCycleCommands;
  if (!monitor) monitor = Platform::Monitors::GetWorkspaceCommandMonitor();
  if (!monitor) return;
  DesktopMonitorKey key{};
  if (!Platform::Monitors::GetCurrentWorkspaceKey(monitor, &key)) return;

  Workspace state;
  if (!LoadCommandWorkspace(monitor, key, &state)) return;

  const TileLayout previousLayout = state.Layout();
  Workspace candidate = state;
  // Paused: tiles again, in the layout after the one it was paused from.
  const std::optional<TileLayout> paused = state.PausedLayout();
  if (paused) candidate.SetLayout(*paused);
  if (!candidate.CycleLayout(g_settings.layoutCycle) && !paused) return;
  const TileLayout layout = candidate.Layout();
  if (!CommitWorkspaceLayoutChange(key, monitor, state, std::move(candidate))) return;
  if (paused) DiscoverAfterPause(monitor);
  Wh_Log(L"Workspace layout changed to %d", static_cast<int>(layout));
  Diagnostics::RecordEvent(
      L"layout cycle desktop=%08X monitorId=%ls from=%d to=%d", key.desktopId.Data1,
      key.monitor.deviceId.c_str(), static_cast<int>(previousLayout),
      static_cast<int>(layout));
}

// Direct layout selection used by the tray context menu. This is intentionally
// separate from CycleCurrentWorkspaceLayout: selecting a named layout should not
// depend on its current position in the configured cycle.
void SetCurrentWorkspaceLayout(TileLayout layout, HMONITOR monitor = nullptr) {
  if (layout == TileLayout::COUNT) return;
  if (!monitor) monitor = Platform::Monitors::GetWorkspaceCommandMonitor();
  if (!monitor) return;

  DesktopMonitorKey key{};
  if (!Platform::Monitors::GetCurrentWorkspaceKey(monitor, &key)) return;

  Workspace state;
  bool workspaceCreated = false;
  if (!LoadCommandWorkspace(monitor, key, &state, &workspaceCreated)) return;

  const TileLayout previousLayout = state.Layout();
  // A paused workspace is in the Floating layout already; choosing Floating
  // still ends the pause.
  const bool paused = state.PausedLayout().has_value();
  if (previousLayout == layout && !paused) {
    if (workspaceCreated) g_workspaces.Save(key, state);
    // Keep the tray view coherent even if the selected item was already active.
    TrayUi::RefreshForMonitor(monitor);
    return;
  }

  Workspace candidate = state;
  candidate.SetLayout(layout);
  if (!CommitWorkspaceLayoutChange(key, monitor, state, std::move(candidate))) return;
  if (paused) DiscoverAfterPause(monitor);
  Wh_Log(L"Workspace layout set to %d", static_cast<int>(layout));
  Diagnostics::RecordEvent(
      L"layout set desktop=%08X monitorId=%ls from=%d to=%d", key.desktopId.Data1,
      key.monitor.deviceId.c_str(), static_cast<int>(previousLayout),
      static_cast<int>(layout));
}

// Pause Tiling on a tiled workspace (EnterPause). Each window goes back to where
// it was when the workspace last left the Floating layout (a resume remembers
// it), or before Tile Workspace first tiled it, so pausing and resuming switch
// between the tiles and the user's own arrangement.
static void PauseWorkspace(const DesktopMonitorKey& key, HMONITOR monitor, const Workspace& workspace) {
  if (EnterPause(key, monitor, workspace, L"Pause tiling")) TrayUi::ShowStatusToast(L"Tiling paused", monitor);
}

// Resumes `workspace`, paused at `key`, in `layout` with the order and sizes
// that layout remembers. Windows admitted during the pause can now tile.
static void ResumeWorkspace(const DesktopMonitorKey& key, HMONITOR monitor, const Workspace& workspace,
                            TileLayout layout) {
  Workspace candidate = workspace;
  candidate.SetLayout(layout);
  if (!Placement::CommitUserLayoutMutation(
          {key, monitor, workspace, nullptr, Placement::UserLayoutMutationKind::LayoutChange, L"Resume tiling"},
          std::move(candidate))) {
    return;
  }
  TrayUi::RefreshForMonitor(monitor);
  TrayUi::ShowStatusToast(L"Tiling resumed", monitor);
  DiscoverAfterPause(monitor);
  Diagnostics::RecordEvent(L"workspace resumed desktop=%08X monitorId=%ls layout=%d", key.desktopId.Data1,
                           key.monitor.deviceId.c_str(), static_cast<int>(layout));
}

// Pause Tiling: pauses the current workspace, or resumes it if it is
// paused, however it was paused (see the Vocabulary in CONTRIBUTING.md).
void TogglePauseWorkspace(HMONITOR monitor = nullptr) {
  ++Diagnostics::g_runtime.counters.pauseCommands;
  if (!monitor) monitor = Platform::Monitors::GetWorkspaceCommandMonitor();
  if (!monitor) return;
  DesktopMonitorKey key{};
  if (!Platform::Monitors::GetCurrentWorkspaceKey(monitor, &key)) return;

  Workspace state;
  if (!LoadCommandWorkspace(monitor, key, &state)) return;
  if (const std::optional<TileLayout> layout = state.PausedLayout()) {
    ResumeWorkspace(key, monitor, state, *layout);
  } else if (NothingToPause(state.Layout(), state.HasLayoutMembers())) {
    TrayUi::ShowCommandFailureToast(L"Nothing to pause", monitor);
  } else {
    PauseWorkspace(key, monitor, std::move(state));
  }
}

static TileDropZone PickTileDropZone(const RECT& tile, POINT cursor, LONG edgePercent) {
  if (edgePercent <= 0 || IsRectEmpty(&tile)) return TileDropZone::Center;
  const double x = static_cast<double>(cursor.x - tile.left) / Layout::RectWidth(tile);
  const double y = static_cast<double>(cursor.y - tile.top) / Layout::RectHeight(tile);
  const std::array distances{x, 1.0 - x, y, 1.0 - y};
  const auto nearest = std::min_element(distances.begin(), distances.end());
  if (edgePercent < 50 && *nearest >= edgePercent / 100.0) return TileDropZone::Center;
  constexpr std::array edges{TileDropZone::Left, TileDropZone::Right, TileDropZone::Top, TileDropZone::Bottom};
  return edges[nearest - distances.begin()];
}

struct TiledDropFrame {
  HWND window;
  RECT frame;
};

static std::vector<TiledDropFrame> TiledDropFrames(const Workspace& workspace, HWND source) {
  std::vector<TiledDropFrame> frames;
  for (HWND window : workspace.TiledWindows()) {
    if (window == source) continue;
    RECT frame{};
    if (Platform::Windows::GetDisplayedWindowFrameRect(window, &frame)) frames.push_back({window, frame});
  }
  return frames;
}

static std::optional<TiledDropTarget> FindTiledDropTarget(
    const std::vector<TiledDropFrame>& frames, TileLayout layout, POINT cursor) {
  const LONG edgePercent = LayoutPolicyOf(layout).edgeDropZones ? g_settings.bspSplitEdgePercent : 0;
  for (const auto& [window, frame] : frames) {
    if (PtInRect(&frame, cursor)) return TiledDropTarget{window, PickTileDropZone(frame, cursor, edgePercent)};
  }
  return std::nullopt;
}

// Shared by the preview and the final drop. Only the supplied trial is changed.
static std::optional<Placement::UserLayoutMutationKind> PrepareTiledDrop(
    Workspace& candidate, HWND source, const TiledDropTarget& target, const RECT& workArea) {
  using Kind = Placement::UserLayoutMutationKind;
  const bool horizontal = target.zone == TileDropZone::Left || target.zone == TileDropZone::Right;
  const Layout::Axis requestedAxis = horizontal ? Layout::Axis::X : Layout::Axis::Y;
  const bool leading = target.zone == TileDropZone::Left || target.zone == TileDropZone::Top;
  if (g_settings.bspSplitEdgePercent > 0) {
    const size_t divider = candidate.BspSiblingDivider(source, target.window);
    if (divider != BspTree::kNotFound) {
      const BspTree& tree = candidate.Bsp();
      const Layout::Axis axis =
          tree.Nodes()[divider].direction.value_or(Layout::DefaultBspSplitAxis(tree, divider, workArea));
      if (target.zone == TileDropZone::Center || axis == requestedAxis) {
        if (candidate.SwapBspSiblingTiles(source, target.window)) return Kind::Order;
        return std::nullopt;
      }
      const bool sourceFirst = tree.Nodes()[divider + 1].window == source;
      if (sourceFirst != leading && !candidate.SwapBspSiblingTiles(source, target.window)) return std::nullopt;
      Layout::TurnBspSplit(candidate, divider, workArea);
      return Kind::BspRotate;
    }
  }
  if (target.zone == TileDropZone::Center) {
    if (candidate.SwapTiled(source, target.window)) return Kind::Order;
    return std::nullopt;
  }
  if (!candidate.MoveBspLeaf(source, target.window)) return std::nullopt;

  if (leading) candidate.SwapTiled(source, target.window);
  const BspTree& tree = candidate.Bsp();
  candidate.SetBspSplitDirection(tree.Parent(tree.FindLeaf(source)), requestedAxis);
  return Kind::BspMerge;
}

struct TiledDropPreview {
  RECT dragged;
  RECT affected;
  HWND draggedWindow = nullptr;
  HWND affectedWindow = nullptr;
};

// Uses cached constraints while the pointer is moving. A drop refreshes native limits.
static std::optional<TiledDropPreview> PlanTiledDropPreview(
    const Workspace& workspace, HWND source, const TiledDropTarget& target,
    const Platform::Monitors::WorkspaceMetrics& metrics) {
  Workspace candidate = workspace;
  const auto kind = PrepareTiledDrop(candidate, source, target, metrics.workArea);
  if (!kind) return std::nullopt;
  const bool merge = *kind == Placement::UserLayoutMutationKind::BspMerge;
  const auto rects = Placement::PlanUserLayoutMutation(
      {.previous = workspace, .subject = source, .kind = *kind,
       .edgeDrop = merge ? MergeEdgeDrop(target) : std::nullopt},
      candidate, metrics);
  if (!rects) return std::nullopt;
  const size_t sourceIndex = candidate.TiledIndex(source);
  const size_t targetIndex = candidate.TiledIndex(target.window);
  if (sourceIndex >= rects->size() || targetIndex >= rects->size() ||
      IsRectEmpty(&(*rects)[sourceIndex]) || IsRectEmpty(&(*rects)[targetIndex])) {
    return std::nullopt;
  }
  return TiledDropPreview{(*rects)[sourceIndex], (*rects)[targetIndex], source, target.window};
}

static void HandleUserMove(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd,
    const MoveSizeGesture& gesture, const RECT& workArea) {
  if (g_settings.mouseMoveBehavior == MouseMoveBehavior::Float) {
    if (Reconcile::FloatTiledWindow(key, workspace, hwnd, Placement::MakeFloatingPlacementHintFromGesture(gesture))) {
      ++Diagnostics::g_runtime.counters.tiledFloatActions;
      Wh_Log(L"User move floated managed window %p", hwnd);
      Diagnostics::RecordEvent(L"user drag floated hwnd=%p", hwnd);
    } else {
      Placement::ArrangeWorkspace(key);  // Not floated: it snaps back to its tile.
    }
    return;
  }

  const auto target = workspace.IsTiled(hwnd) && gesture.hasDropPoint
      ? FindTiledDropTarget(TiledDropFrames(workspace, hwnd), workspace.Layout(), gesture.dropPoint) : std::nullopt;
  if (target) {
    Workspace candidate = workspace;
    const auto kind = PrepareTiledDrop(candidate, hwnd, *target, workArea);
    using Kind = Placement::UserLayoutMutationKind;
    const bool merge = kind == Kind::BspMerge;
    const wchar_t* action = merge ? L"Merge to target tile" : kind == Kind::BspRotate ? L"Rotate split" : L"Swap";
    if (kind && Placement::CommitUserLayoutMutation(
                    {key, key.ResolveMonitor(), workspace, hwnd, *kind, action,
                     merge ? MergeEdgeDrop(*target) : std::nullopt},
                    std::move(candidate))) {
      if (*kind == Kind::Order) ++Diagnostics::g_runtime.counters.tiledSwapActions;
      Wh_Log(L"User drag applied %ls to HWND %p and target %p", action, hwnd, target->window);
      Diagnostics::RecordEvent(L"user drag hwnd=%p target=%p action=%ls", hwnd, target->window, action);
      return;
    }
  }

  // An empty drop or a rejected change snaps the source back to its tile.
  Placement::ArrangeWorkspace(key);
}

// Saves what resizing the tiled window at `resizedIndex` as `gesture` shows
// into `candidate`'s preferences: only how far each edge moved counts. False
// when nothing changed.
static bool LearnTiledResize(
    Workspace& candidate, const RECT& workArea, LONG gap, size_t resizedIndex, const MoveSizeGesture& gesture) {
  switch (candidate.Layout()) {
    case TileLayout::MasterStack:
    case TileLayout::MasterStackH:
      return candidate.LearnMasterStackResize(workArea, gap, resizedIndex, gesture);
    case TileLayout::Columns:
    case TileLayout::Rows:
      return candidate.LearnGridResize(workArea, gap, resizedIndex, gesture);
    case TileLayout::Dwindle:
      return candidate.LearnDwindleResize(workArea, gap, resizedIndex, gesture);
    case TileLayout::Bsp:
      return candidate.LearnBspResize(workArea, gap, resizedIndex, gesture);
    case TileLayout::Monocle:
    case TileLayout::Floating:
    case TileLayout::COUNT:
      break;
  }
  return false;
}

static void HandleUserResize(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd,
    const RECT& workArea, LONG gap, const MoveSizeGesture& gesture) {
  if (!gesture.hasRects) {
    Placement::ArrangeWorkspace(key);
    return;
  }

  const size_t resizedIndex = workspace.TiledIndex(hwnd);
  if (resizedIndex == Workspace::kNotFound) {
    Placement::ArrangeWorkspace(key);
    return;
  }

  Placement::RefreshWorkspaceGhostSizes(workspace);
  Workspace candidate = workspace;
  if (LearnTiledResize(candidate, workArea, gap, resizedIndex, gesture)) {
    if (!Placement::CommitUserLayoutMutation(
            {key, key.ResolveMonitor(), workspace, hwnd, Placement::UserLayoutMutationKind::Resize, L"Resize"},
            std::move(candidate))) {
      Placement::ArrangeWorkspace(key, hwnd);
      return;
    }
    ++Diagnostics::g_runtime.counters.dividerUpdates;
    Wh_Log(L"User resize updated local divider state for %p", hwnd);
    Diagnostics::RecordEvent(L"user resize updated divider hwnd=%p", hwnd);
    return;
  }
  Placement::ArrangeWorkspace(key);
}

// Consumes one completed user gesture and routes it to the move or resize policy.
// The top-level handler deliberately contains no layout-specific math.
void ApplyUserMoveSize(HWND hwnd) {
  if (!IsWindow(hwnd)) return;

  if (Platform::Windows::GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None) {
    Gestures::ClearMoveSizeSamples(hwnd);
    return;
  }

  HMONITOR monitor = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
  if (!monitor) return;

  GUID desktopId{};
  if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &desktopId)) return;
  const auto pinOwners = g_workspaces.OwnersWhereRecord(hwnd, [](const WindowRecord& record) { return record.pinned; });
  if (Platform::VirtualDesktop::IsPinnedDesktopId(desktopId) || !pinOwners.empty()) {
    const MoveSizeGesture gesture = Gestures::PeekMoveSizeGesture(hwnd);
    Gestures::ClearMoveSizeSamples(hwnd);
    if (gesture.intent == MoveSizeIntent::Resize) {
      g_workspaces.UpdateEach(pinOwners, [&](const DesktopMonitorKey&, Workspace& owner) {
        return owner.AcceptSizeChange(hwnd, gesture.start, gesture.end, Model::SizeOrigin::Chosen);
      });
    }
    return;
  }

  DesktopMonitorKey key{};
  if (!DesktopMonitorKey::FromHMonitor(desktopId, monitor, &key)) return;
  Workspace state;
  if (!g_workspaces.Load(key, &state)) return;

  // Classify every completed move/size gesture at the common boundary before
  // routing it to tiled or floating policy. This makes the counters describe
  // actual user gestures instead of only gestures that reached tiled handlers.
  MoveSizeGesture gesture = Gestures::ConsumeMoveSizeGesture(hwnd);
  switch (gesture.intent) {
    case MoveSizeIntent::Move:
      ++Diagnostics::g_runtime.counters.userMoveGestures;
      break;
    case MoveSizeIntent::Resize:
      ++Diagnostics::g_runtime.counters.userResizeGestures;
      break;
    case MoveSizeIntent::None:
      ++Diagnostics::g_runtime.counters.userNoopGestures;
      break;
  }

  const WindowRecord* directRecord = state.Find(hwnd);
  if (directRecord &&
      (state.Layout() == TileLayout::Floating ||
       directRecord->state == ManageState::Floating)) {
    const bool resized = gesture.intent == MoveSizeIntent::Resize &&
        state.AcceptSizeChange(hwnd, gesture.start, gesture.end, Model::SizeOrigin::Chosen);
    // Where the user put it wins over a floating placement it still waits for.
    const bool released = state.ClearPendingFloatingPlacement(hwnd);
    const bool remembered = Placement::RememberCurrentFloatingGeometry(key, state, hwnd);
    if (released || remembered || resized) g_workspaces.Save(key, state);
    if (remembered && gesture.intent != MoveSizeIntent::None) {
      ++Diagnostics::g_runtime.counters.floatingGeometryUserUpdates;
    }
    return;
  }

  if (state.Layout() == TileLayout::Floating) {
    return;
  }

  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) return;

  HWND tiledHwnd = state.IsTiled(hwnd)
      ? hwnd
      : Platform::Windows::ResolveToTiledWindow(hwnd, state.TiledWindows());
  if (!tiledHwnd) {
    Wh_Log(L"Unresolved window");
    return;
  }

  switch (gesture.intent) {
    case MoveSizeIntent::None:
      Placement::ArrangeWorkspace(key);
      break;

    case MoveSizeIntent::Move:
      HandleUserMove(key, state, tiledHwnd, gesture, metrics.workArea);
      break;

    case MoveSizeIntent::Resize:
      HandleUserResize(
          key, state, tiledHwnd, metrics.workArea, metrics.gap, gesture);
      break;
  }
}

// --- Arrow keys --------------------------------------------------------------
//
// Focus, move and resize by direction. Where windows are is all that counts
// (Layout::NearestInDirection), so the same keys work for tiled windows,
// floating ones and a mix of both.

// Why an arrow-key resize did nothing.
static const wchar_t* CantResizeToward(Direction direction) {
  switch (direction) {
    case Direction::Left: return L"Can't make it narrower";
    case Direction::Right: return L"Can't make it wider";
    case Direction::Up: return L"Can't make it shorter";
    case Direction::Down: return L"Can't make it taller";
  }
  return L"";
}

// The tiled window before (Left, Up) or after (Right, Down) the one `focused`
// resolves to, in the workspace's order. Null at either end, or when `focused`
// isn't tiled there (a floating window is its own target, as for size commands).
static HWND TiledNeighborInOrder(const Workspace& workspace, HWND focused, Direction direction) {
  const std::vector<HWND>& tiled = workspace.TiledWindows();
  const size_t index = workspace.TiledIndex(ResolveSizeCommandTarget(workspace, focused));
  if (index >= tiled.size()) return nullptr;
  if (IsForward(direction)) return index + 1 < tiled.size() ? tiled[index + 1] : nullptr;
  return index > 0 ? tiled[index - 1] : nullptr;
}

// True when arrow move and resize act on `foreground` itself, not on the tiled
// window `focused` resolved it to: an owned window MultiWM doesn't track with a
// title bar, such as a dialog, as GlazeWM treats it. A popup without one, such
// as a menu, still acts on its owner.
static bool IsDialogOfTiledWindow(const FocusedMember& focused, HWND foreground) {
  return focused.hwnd != foreground && (GetWindowLongPtrW(foreground, GWL_STYLE) & WS_CAPTION) == WS_CAPTION;
}

// Focuses the nearest window toward `direction` among every window the user
// can see on this desktop, on any monitor, managed or not. Measured from the
// focused window, or from the pointer when no window has focus. In a layout
// whose windows share one tile (Monocle), steps through its tiled windows in
// order first.
void FocusToward(Direction direction, HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ++Diagnostics::g_runtime.counters.arrowFocusCommands;
  if (const HWND hung = Platform::Windows::HungWindowOfGhost(foreground)) foreground = hung;
  const auto current = LoadForegroundWorkspace(foreground);
  HWND target = nullptr;
  if (current && LayoutPolicyOf(current->workspace.Layout()).arrowKeysFollowOrder) {
    target = TiledNeighborInOrder(current->workspace, current->foreground, direction);
  }
  if (!target) {
    RECT from{};
    if (!foreground || !Platform::Windows::IsFocusableWindow(foreground, &from)) {
      POINT cursor{};
      GetCursorPos(&cursor);
      from = {cursor.x, cursor.y, cursor.x, cursor.y};
    }
    std::vector<Platform::Windows::FocusableWindow> windows = Platform::Windows::FocusableWindows();
    std::erase_if(windows, [foreground](const auto& window) { return window.hwnd == foreground; });
    std::vector<RECT> frames;
    for (const auto& window : windows) frames.push_back(window.frame);
    if (const auto nearest = Layout::NearestInDirection(from, frames, direction)) target = windows[*nearest].hwnd;
  }
  if (!target) return;  // Nothing that way: silent, as in other tiling WMs.
  if (!SetForegroundWindow(target)) {
    return ReportCommandRefused(L"Windows didn't let MultiWM focus that window", current);
  }
  Diagnostics::RecordEvent(L"Focus toward hwnd=%p target=%p", foreground, target);
}

// Moves the focused window toward `direction`. A tiled window swaps with the
// nearest tiled window that way, as dropping it on that window's center does;
// in Monocle it moves one place in the order instead. A floating window, or one
// MultiWM doesn't manage, moves by one step.
void MoveToward(Direction direction, HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ++Diagnostics::g_runtime.counters.arrowMoveCommands;
  const wchar_t* action = L"Move window";
  auto current = LoadForegroundWorkspace(foreground);
  auto focused = LoadFocusedMember(current);
  if (!focused || IsDialogOfTiledWindow(*focused, current->foreground)) {
    return StepFocusedWindowDirectly(foreground, action, true, current, [direction](HWND hwnd, HMONITOR monitor) {
      return Placement::StepWindowDirectlyToward(hwnd, monitor, direction, false);
    });
  }
  if (!focused->floating && LayoutPolicyOf(focused->workspace.Layout()).arrowKeysFollowOrder) {
    // At either end of the order: silent, as at an edge.
    if (!TiledNeighborInOrder(focused->workspace, focused->hwnd, direction)) return;
    return MoveFocusedWindowOneSlot(!IsForward(direction), foreground);
  }

  if (focused->floating) {
    const WindowRecord* record = focused->workspace.Find(focused->hwnd);
    if ((record && !record->canMove) || Platform::Windows::GhostWindowOf(focused->hwnd)) {
      TrayUi::ShowCommandFailureToast(L"This window can't be moved", focused->monitor);
      return;
    }
    switch (Placement::StepFloatingWindowToward(focused->key, focused->workspace, focused->hwnd, direction, false)) {
      case Placement::StepResult::Done:
        g_workspaces.Save(focused->key, focused->workspace);
        Diagnostics::RecordEvent(L"%ls floating hwnd=%p", action, focused->hwnd);
        break;
      case Placement::StepResult::Unchanged:
        break;  // Already at the edge: silent, as in other tiling WMs.
      case Placement::StepResult::Failed:
        TrayUi::ShowCommandFailureToast(L"Couldn't move this window", focused->monitor);
        break;
    }
    return;
  }

  const std::vector<TiledDropFrame> others = TiledDropFrames(focused->workspace, focused->hwnd);
  std::vector<RECT> frames;
  for (const TiledDropFrame& other : others) frames.push_back(other.frame);
  RECT from{};
  const auto nearest = Platform::Windows::GetDisplayedWindowFrameRect(focused->hwnd, &from)
      ? Layout::NearestInDirection(from, frames, direction) : std::nullopt;
  if (!nearest) return;  // Nothing that way: silent, as in other tiling WMs.

  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(focused->monitor, &metrics)) return;
  const HWND other = others[*nearest].window;
  Workspace candidate = focused->workspace;
  const auto kind = PrepareTiledDrop(candidate, focused->hwnd, {other, TileDropZone::Center}, metrics.workArea);
  if (kind && Placement::CommitUserLayoutMutation(
                  {focused->key, focused->monitor, focused->workspace, focused->hwnd, *kind, action},
                  std::move(candidate))) {
    Diagnostics::RecordEvent(L"%ls hwnd=%p swapped with=%p", action, focused->hwnd, other);
  }
}

// Resizes the focused window toward `direction`: Right makes it wider, Left
// narrower, Down taller and Up shorter, by one step. A tiled window moves its
// right or bottom edge, or where that edge can't move (the work area's edge, or
// a neighbor at its smallest), its left or top edge, exactly as dragging that
// edge would.
void ResizeToward(Direction direction, HWND foreground = Platform::Windows::ReadForegroundWindow()) {
  ++Diagnostics::g_runtime.counters.arrowResizeCommands;
  const wchar_t* action = L"Resize window";
  auto current = LoadForegroundWorkspace(foreground);
  auto focused = LoadFocusedMember(current);
  if (!focused || IsDialogOfTiledWindow(*focused, current->foreground)) {
    return StepFocusedWindowDirectly(foreground, action, false, current, [direction](HWND hwnd, HMONITOR monitor) {
      return Placement::StepWindowDirectlyToward(hwnd, monitor, direction, true);
    });
  }

  if (focused->floating) {
    if (Platform::Windows::GhostWindowOf(focused->hwnd)) {
      TrayUi::ShowCommandFailureToast(L"This window can't be resized", focused->monitor);
    } else if (Placement::StepFloatingWindowToward(focused->key, focused->workspace, focused->hwnd, direction, true) ==
               Placement::StepResult::Done) {
      g_workspaces.Save(focused->key, focused->workspace);
      Diagnostics::RecordEvent(L"%ls floating hwnd=%p", action, focused->hwnd);
    } else {
      TrayUi::ShowCommandFailureToast(CantResizeToward(direction), focused->monitor);
    }
    return;
  }
  if (focused->workspace.Layout() == TileLayout::Monocle) {
    TrayUi::ShowCommandFailureToast(L"Nothing to resize in Monocle", focused->monitor);
    return;
  }

  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(focused->monitor, &metrics)) return;
  const bool horizontal = IsHorizontal(direction);
  const LONG step = std::max<LONG>(
      1, MulDiv(horizontal ? Layout::RectWidth(metrics.workArea) : Layout::RectHeight(metrics.workArea),
                static_cast<int>(g_settings.resizeStepPercent), 100));
  RECT frame{};
  if (!Platform::Windows::GetDisplayedWindowFrameRect(focused->hwnd, &frame)) {
    // Learning from an empty frame would save a wrong size.
    TrayUi::ShowCommandFailureToast(CantResizeToward(direction), focused->monitor);
    return;
  }
  const size_t index = focused->workspace.TiledIndex(focused->hwnd);
  for (const bool farEdge : {true, false}) {
    MoveSizeGesture gesture{.intent = MoveSizeIntent::Resize, .start = frame, .end = frame, .hasRects = true};
    LONG& edge = horizontal ? (farEdge ? gesture.end.right : gesture.end.left)
                            : (farEdge ? gesture.end.bottom : gesture.end.top);
    edge += farEdge == IsForward(direction) ? step : -step;
    Workspace candidate = focused->workspace;
    if (LearnTiledResize(candidate, metrics.workArea, metrics.gap, index, gesture)) {
      return CommitWindowSizeChange(*focused, std::move(candidate), action);
    }
  }
  TrayUi::ShowCommandFailureToast(CantResizeToward(direction), focused->monitor);
}

void RunArrowCommand(ArrowAction action, Direction direction) {
  switch (action) {
    case ArrowAction::Focus: return FocusToward(direction);
    case ArrowAction::Move: return MoveToward(direction);
    case ArrowAction::Resize: return ResizeToward(direction);
  }
}

}  // namespace Commands

