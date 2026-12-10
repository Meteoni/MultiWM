// Effectful reconciliation runs on the serialized WM thread. Native calls can
// outlive HWND/request observations; copy pending values and revalidate identity
// and physical state at the mutation boundaries documented below.

namespace Reconcile {

enum class ReconcileScope : uint8_t {
  None = 0,
  Participation = 1 << 0,
  Desktop = 1 << 1,
  Monitor = 1 << 2,
  All = (1 << 0) | (1 << 1) | (1 << 2),
};

constexpr ReconcileScope operator|(ReconcileScope a, ReconcileScope b) {
  return static_cast<ReconcileScope>(
      static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

constexpr ReconcileScope operator&(ReconcileScope a, ReconcileScope b) {
  return static_cast<ReconcileScope>(
      static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}

constexpr bool HasReconcileScope(ReconcileScope value, ReconcileScope flag) {
  return (value & flag) != ReconcileScope::None;
}

static void ReconcileKnownWindows(
    ReconcileScope scope, std::vector<DesktopMonitorKey>* changedKeys,
    HWND onlyHwnd = nullptr);
static bool EnsureUniqueWindowOwnership(
    HWND hwnd, const DesktopMonitorKey& targetKey,
    std::vector<DesktopMonitorKey>* changedKeys = nullptr);
static void ForgetWindowFromOwners(
    HWND hwnd, const std::vector<DesktopMonitorKey>& ownerKeys,
    std::vector<DesktopMonitorKey>* changedKeys);
static void RequeueDirtyWindows(const std::vector<HWND>& dirtyWindows);

// Commit boundary for desktop-bound discovery. False schedules a settled retry
// and makes active-desktop checks query the shell; it never migrates records.
// Enumeration and COM calls can span a switch even on the serialized WM thread.
static bool ValidateSnapshotDesktop(const GUID& expectedDesktop) {
  GUID currentDesktop{};
  if (Platform::VirtualDesktop::GetCurrentDesktopId(&currentDesktop) &&
      IsEqualGUID(currentDesktop, expectedDesktop)) {
    return true;
  }
  RuntimeLifecycle::MarkDesktopTransitionPending();
  Diagnostics::RecordEvent(
      L"desktop snapshot deferred expected=%08X observed=%08X",
      expectedDesktop.Data1, currentDesktop.Data1);
  ScheduleLifecycleReconcile(nullptr);
  return false;
}

// Where a desktop switch takes effect, whether a native notification or a
// settled pass noticed it. Records `currentDesktop` as the reconciled active
// desktop and says whether that was a switch: a desktop other than the one last
// reconciled or, before any was, a native notification (only it proves a switch
// happened). On a switch, drops the old desktop's pending proofs, since a lease
// never carries across DWM's cloak/uncloak transition, and queues the switch
// toasts for the end of the next settled pass.
static bool ObserveCurrentDesktop(const GUID& currentDesktop, bool notified) {
  const bool switched = g_wm.desktop.state == ReconciledDesktopState::Unknown
                            ? notified
                            : !IsEqualGUID(g_wm.desktop.reconciled, currentDesktop);
  if (switched) {
    Placement::DiscardAllPendingProofs();
    g_wm.desktop.pendingSwitchToasts = true;
  }
  g_wm.desktop.reconciled = currentDesktop;
  g_wm.desktop.state = ReconciledDesktopState::Settled;
  return switched;
}

static TileLayout ResolveInitialWorkspaceLayout(
    const DesktopMonitorKey& key, int* matchedRuleIndex = nullptr,
    const Platform::VirtualDesktop::DesktopMetadata* liveMetadata = nullptr) {
  if (matchedRuleIndex) *matchedRuleIndex = 0;
  Platform::VirtualDesktop::DesktopMetadata desktop;
  bool metadataRead = false;
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  const bool haveMonitorInfo =
      !g_settings.workspaceInitializationRules.empty() &&
      GetMonitorInfoW(key.ResolveMonitor(), &monitorInfo);

  for (const auto& rule : g_settings.workspaceInitializationRules) {
    if (!rule.monitorId.empty() && rule.monitorId != key.monitor.deviceId) continue;
    if (rule.monitor == RuleMonitor::Primary || rule.monitor == RuleMonitor::NonPrimary) {
      if (!haveMonitorInfo) continue;
      const bool primary = (monitorInfo.dwFlags & MONITORINFOF_PRIMARY) != 0;
      if (primary != (rule.monitor == RuleMonitor::Primary)) continue;
    }
    if (!rule.desktopNameContains.empty() || rule.desktopNumber != 0) {
      if (!metadataRead) {
        desktop = liveMetadata ? *liveMetadata : Platform::VirtualDesktop::ReadDesktopMetadata(key.desktopId);
        std::transform(
            desktop.name.begin(), desktop.name.end(), desktop.name.begin(),
            [](wchar_t ch) { return std::towlower(ch); });
        metadataRead = true;
      }
      if (rule.desktopNumber != 0 && rule.desktopNumber != desktop.number) continue;
      if (!rule.desktopNameContains.empty() &&
          desktop.name.find(rule.desktopNameContains) == std::wstring::npos) {
        continue;
      }
    }
    if (matchedRuleIndex) *matchedRuleIndex = rule.settingsIndex;
    return rule.layout;
  }
  return g_settings.defaultLayout;
}

static Workspace MakeDefaultWorkspace(const DesktopMonitorKey& key) {
  Workspace workspace;
  int matchedRuleIndex = 0;
  workspace.SetLayout(ResolveInitialWorkspaceLayout(key, &matchedRuleIndex));
  workspace.SetMasterRatio(g_settings.masterPercent / 100.0);
  if (matchedRuleIndex != 0) {
    Diagnostics::RecordEvent(
        L"workspace initial layout desktop=%08X monitorId=%ls rule=%d layout=%d",
        key.desktopId.Data1, key.monitor.deviceId.c_str(), matchedRuleIndex,
        static_cast<int>(workspace.Layout()));
  }
  return workspace;
}

static bool ReconcileTrackedSnapshotOwnership(
    const DesktopMonitorKey& key, const std::vector<HWND>& snapshot,
    std::vector<DesktopMonitorKey>* changedKeys) {
  bool changed = false;
  for (HWND hwnd : snapshot) {
    if (!Platform::Windows::IsWindowTrackedInAnyState(hwnd)) continue;

    // A snapshot can outlive a desktop transition. Visibility on the current
    // desktop is never evidence that a tracked window moved to this saved key.
    // An unavailable ownership query must preserve the existing slot and weights.
    GUID windowDesktop{};
    if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &windowDesktop) ||
        !IsEqualGUID(windowDesktop, key.desktopId)) {
      continue;
    }
    // A pin that just got a real desktop is still owned until the desktop pass.
    if (!g_workspaces.OwnersWhereRecord(hwnd, [](const WindowRecord& record) { return record.pinned; }).empty()) {
      continue;
    }
    const auto owners = g_workspaces.OwnersOf(hwnd);
    if (RuntimeLifecycle::IsManualMode() && std::any_of(
            owners.begin(), owners.end(), [&](const DesktopMonitorKey& owner) {
              return !IsEqualGUID(owner.desktopId, windowDesktop);
            })) {
      ForgetWindowFromOwners(hwnd, owners, changedKeys);
      changed = true;
      continue;
    }
    if (EnsureUniqueWindowOwnership(hwnd, key, changedKeys)) changed = true;
  }
  return changed;
}

// --- Admission helpers shared by every discovery path ------------------------
//
// "Automatic admission policy" means the window appeared by itself while in
// Automatic mode (as opposed to an explicit Tile Workspace command). Only that
// policy honours Float actions and waits for Move actions.

// True when `hwnd` is unknown to every workspace and is ready to be admitted.
static bool IsAdmissionCandidate(
    const Workspace& workspace, HWND hwnd, bool useAutomaticAdmissionPolicy) {
  if (workspace.HasRecord(hwnd) || Platform::Windows::IsWindowTrackedInAnyState(hwnd) ||
      Platform::Windows::IsWindowCloaked(hwnd)) {
    return false;
  }
  // A Move action will move this window first; admit it at its destination.
  return !(useAutomaticAdmissionPolicy && Platform::Windows::IsWindowAwaitingInitialPlacement(hwnd));
}

// Returns a Floating record when a window rule says this window starts floating,
// or no value when it should be tiled. Always Float applies under every
// policy; Float actions apply only to automatic admission.
static std::optional<WindowRecord> MakeFloatingAdmissionRecord(
    HWND hwnd, bool useAutomaticAdmissionPolicy) {
  bool alwaysFloating = false;
  const bool startsFloating = Platform::Windows::ShouldWindowStartFloating(hwnd, &alwaysFloating);
  if (!alwaysFloating && !(useAutomaticAdmissionPolicy && startsFloating)) return std::nullopt;
  WindowRecord record = Platform::Windows::MakeWindowRecord(hwnd, ManageState::Floating);
  // Automatic discovery owns its first floating geometry: centered once it can be
  // placed (arrangement does it). Manual Tile Workspace leaves it where it is.
  if (RuntimeLifecycle::IsAutomaticMode()) {
    record.pendingFloatingPlacement = Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::RuleFloatedCenter};
  }
  record.alwaysFloating = alwaysFloating;
  return record;
}

static WindowRecord MakeTiledAdmissionRecord(HWND hwnd) {
  WindowRecord record = Platform::Windows::MakeWindowRecord(hwnd, ManageState::Tiled);
  record.automaticOverflowMonitorFixed = g_wm.routing.monitorPlaced.contains(hwnd);
  return record;
}

// True when new windows should be inserted after the focused tiled window rather
// than appended in the last slot.
static bool InsertsAfterFocusedWindow(bool useAutomaticAdmissionPolicy) {
  return useAutomaticAdmissionPolicy &&
      g_settings.automaticNewWindowPosition == AutomaticNewWindowPosition::AfterFocused;
}

// Admits one window found while creating a brand-new workspace. Hidden windows are
// skipped; minimized/maximized windows are admitted as Suspended.
static bool AdmitInitialObservedWindow(
    Workspace& workspace, HWND hwnd, bool useAutomaticAdmissionPolicy) {
  if (!hwnd || !IsWindow(hwnd) || !IsAdmissionCandidate(workspace, hwnd, useAutomaticAdmissionPolicy)) {
    return false;
  }
  const SuspensionReason reason = Platform::Windows::GetPhysicalSuspensionReason(hwnd);
  if (reason == SuspensionReason::Hidden) return false;
  if (auto floating = MakeFloatingAdmissionRecord(hwnd, useAutomaticAdmissionPolicy)) {
    return workspace.AdmitFloating(std::move(*floating));
  }
  return workspace.AdmitInitial(MakeTiledAdmissionRecord(hwnd), reason);
}

static bool SeedInitialSnapshot(
    Workspace& workspace, const std::vector<HWND>& initialSnapshot,
    bool useAutomaticAdmissionPolicy) {
  bool changed = false;
  for (HWND hwnd : initialSnapshot) {
    changed |= AdmitInitialObservedWindow(
        workspace, hwnd, useAutomaticAdmissionPolicy);
  }
  return changed;
}

static bool RestoreSuspendedSnapshot(
    Workspace& workspace, const std::vector<HWND>& snapshot) {
  bool changed = false;
  for (HWND hwnd : snapshot) {
    const WindowRecord* record = workspace.Find(hwnd);
    if (record && record->state == ManageState::Suspended) {
      if (workspace.Restore(hwnd)) {
        changed = true;
      }
    }
  }
  return changed;
}

// Tile Workspace: re-tiles the floating windows in `snapshot` (restored windows
// on this monitor, captured at `dpi`). Each one's current frame is remembered
// first, however it got there (the app or a keyboard snap is never recorded
// otherwise), so a window that then can't fit floats back exactly where it was.
static bool ReadoptFloatingSnapshot(
    Workspace& workspace, const std::vector<HWND>& snapshot, UINT dpi) {
  bool changed = false;
  for (HWND hwnd : snapshot) {
    const WindowRecord* record = workspace.Find(hwnd);
    if (record && !record->pinned && record->state == ManageState::Floating) {
      Placement::RememberShownFrame(workspace, hwnd, dpi);
      changed |= workspace.ActivateTiled(hwnd);
    }
  }
  return changed;
}

// True when Tile Workspace on a tiled workspace puts its windows back where they
// were (Tile Workspace Toggles, Manual mode only).
static bool TileWorkspaceToggles() {
  return g_settings.tileWorkspaceToggles && RuntimeLifecycle::IsManualMode();
}

// Tile Workspace in Manual mode, or windows first discovered as a pause ends
// (paused Automatic workspaces admit new windows as Floating-layout members,
// so this catches only those not yet seen): remembers the current frame,
// captured at `dpi`, of each tiled
// window not in `known`: where the user left it untiled. Pausing (by either
// key) or floating it then puts it back there. Windows it already knew were
// remembered when they last left a tile. Automatic admission otherwise tiles a
// window as it opens, so where it was before is the app's choice, not the user's.
static void RememberFramesBeforeTiling(
    Workspace& workspace, const std::unordered_set<HWND>& known, UINT dpi) {
  for (HWND hwnd : workspace.TiledWindows()) {
    if (!known.count(hwnd)) Placement::RememberShownFrame(workspace, hwnd, dpi);
  }
}

static bool AdmitUntrackedSnapshot(
    Workspace& workspace, const std::vector<HWND>& snapshot, bool allowAdmission,
    bool useAutomaticAdmissionPolicy = false,
    std::vector<HWND>* admittedWindows = nullptr) {
  if (!allowAdmission) return false;

  const bool afterFocused = InsertsAfterFocusedWindow(useAutomaticAdmissionPolicy);
  HWND anchor = afterFocused ? workspace.LastFocusedTiledWindow() : nullptr;

  bool changed = false;
  for (HWND hwnd : snapshot) {
    if (!IsAdmissionCandidate(workspace, hwnd, useAutomaticAdmissionPolicy)) continue;

    if (auto floating = MakeFloatingAdmissionRecord(hwnd, useAutomaticAdmissionPolicy)) {
      if (workspace.AdmitFloating(std::move(*floating))) {
        changed = true;
        if (admittedWindows) admittedWindows->push_back(hwnd);
      }
      continue;
    }

    WindowRecord record = MakeTiledAdmissionRecord(hwnd);
    const bool admitted = anchor ? workspace.AdmitTiledAfter(std::move(record), anchor)
                                 : workspace.AdmitTiled(std::move(record));
    if (!admitted) continue;
    changed = true;
    if (admittedWindows) admittedWindows->push_back(hwnd);

    if (afterFocused && LayoutPolicyOf(workspace.Layout()).burstChainsArrivals) anchor = hwnd;
  }
  return changed;
}

// Automatic discovery can observe a new window while Windows still reports it as
// minimized, maximized, or fullscreen. Such HWNDs belong to the workspace
// logically but must not enter the active tiling set until restored.
static bool AdmitUntrackedSuspendedSnapshot(
    Workspace& workspace, const std::vector<HWND>& snapshot, bool allowAdmission,
    bool useAutomaticAdmissionPolicy = false) {
  if (!allowAdmission) return false;

  const HWND anchor = InsertsAfterFocusedWindow(useAutomaticAdmissionPolicy)
      ? workspace.LastFocusedTiledWindow() : nullptr;

  auto admitOne = [&](HWND hwnd) {
    if (!IsAdmissionCandidate(workspace, hwnd, useAutomaticAdmissionPolicy)) return false;

    const SuspensionReason reason = Platform::Windows::GetPhysicalSuspensionReason(hwnd);
    if (reason != SuspensionReason::Minimized && reason != SuspensionReason::Maximized) {
      return false;
    }

    if (auto floating = MakeFloatingAdmissionRecord(hwnd, useAutomaticAdmissionPolicy)) {
      return workspace.AdmitFloating(std::move(*floating));
    }
    WindowRecord record = MakeTiledAdmissionRecord(hwnd);
    return anchor ? workspace.AdmitInitialAfter(std::move(record), reason, anchor)
                  : workspace.AdmitInitial(std::move(record), reason);
  };

  bool changed = false;
  if (anchor) {
    // Each suspended member targets the same logical point after the anchor.
    // Reverse traversal preserves the snapshot's original order.
    for (auto it = snapshot.rbegin(); it != snapshot.rend(); ++it) {
      changed |= admitOne(*it);
    }
  } else {
    for (HWND hwnd : snapshot) changed |= admitOne(hwnd);
  }
  return changed;
}

// Tile Workspace: learns the order and weights of Master + Stack and the grid
// layouts from where their windows are. Other layouts keep their model: the
// geometry can't express a BSP tree or Dwindle's ratios, and rebuilding them
// would reset every split the user made.
static bool AdoptSnapshotGeometryIfEligible(
    Workspace& workspace, const std::vector<HWND>& snapshot,
    const RECT& workArea, LONG gap, HMONITOR monitor) {
  const TileLayout layout = workspace.Layout();
  if (!(IsMasterStackLayout(layout) || IsGridLayout(layout)) || workspace.HasSuspended() ||
      !workspace.AllTiledVisible(snapshot) ||
      !Platform::Windows::SnapshotLooksTiled(workspace.TiledWindows(), workArea)) {
    return false;
  }

  const HWND preferredMaster = workspace.NoTiledWindows() ? nullptr
                                                          : workspace.TiledWindows().front();
  std::vector<WorkspaceGeometryItem> geometry = Platform::Windows::CaptureWorkspaceGeometry(
      workspace.TiledWindows(), monitor, workArea);
  for (auto& item : geometry) {
    const WindowRecord* previous = workspace.Find(item.record.hwnd);
    if (previous && previous->pid == item.record.pid) {
      item.record.lastFocusSequence = previous->lastFocusSequence;
      item.record.sizeOrigin = previous->sizeOrigin;
      item.record.lastObservedRect = previous->lastObservedRect;
      if (item.record.companionAppFrameRevision == previous->companionAppFrameRevision) {
        item.record.appFrame = previous->appFrame;
      }
    }
  }
  Workspace captured = Workspace::AdoptGeometry(
      workspace.Layout(), workArea, gap, g_settings.masterPercent / 100.0,
      geometry, preferredMaster);
  const HWND retainedFocus = workspace.LastFocusedWindow();
  captured.MergeRememberedFloatingGeometryFrom(workspace);
  captured.MergeRememberedLayoutGeometryFrom(workspace);
  captured.MergeNonTiledRecordsFrom(workspace);
  captured.RememberFocusedWindow(retainedFocus);
  workspace = std::move(captured);
  return true;
}

// Reconciles a monitor snapshot into the current workspace while preserving known
// order and inactive records. Explicit adoption can re-tile floated windows and
// learn complete tiled geometry before persisting and arranging the result.
static bool EnsureWorkspaceFromSnapshot(
    HMONITOR monitor, bool adoptCurrentGeometry,
    std::vector<DesktopMonitorKey>* ownershipChangedKeys = nullptr) {
  DesktopMonitorKey key{};
  if (!Platform::Monitors::GetCurrentWorkspaceKey(monitor, &key)) return false;
  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) return false;

  const std::vector<HWND> snapshot = Platform::Windows::CollectTileWindows(monitor, key.desktopId);
  Workspace workspace;
  const bool workspaceExisted = g_workspaces.Load(key, &workspace);
  const std::vector<HWND> initialSnapshot = workspaceExisted
      ? std::vector<HWND>{}
      : Platform::Windows::CollectWorkspaceWindowsForInitialization(monitor, key.desktopId);

  if (!ValidateSnapshotDesktop(key.desktopId)) return false;
  ReconcileTrackedSnapshotOwnership(
      key, workspaceExisted ? snapshot : initialSnapshot, ownershipChangedKeys);

  if (!g_workspaces.Load(key, &workspace)) workspace = MakeDefaultWorkspace(key);
  std::unordered_set<HWND> known;
  for (const auto& [hwnd, record] : workspace.Records()) known.insert(hwnd);
  if (!workspaceExisted) {
    SeedInitialSnapshot(
        workspace, initialSnapshot,
        RuntimeLifecycle::IsAutomaticMode() && !adoptCurrentGeometry);
  }

  // Tile Workspace may readopt current geometry, but it never bypasses native
  // application minimums. Constraint overrides belong at the application layer,
  // not in the tiling solver.

  RestoreSuspendedSnapshot(workspace, snapshot);
  if (adoptCurrentGeometry) ReadoptFloatingSnapshot(workspace, snapshot, metrics.dpi);
  AdmitUntrackedSnapshot(workspace, snapshot, true, false);
  if (adoptCurrentGeometry && RuntimeLifecycle::IsManualMode()) {
    RememberFramesBeforeTiling(workspace, known, metrics.dpi);
  }

  if (adoptCurrentGeometry) {
    Placement::RefreshWorkspaceNativeConstraints(workspace, true, L"Tile Workspace");
    AdoptSnapshotGeometryIfEligible(
        workspace, snapshot, metrics.workArea, metrics.gap, monitor);
  }

  g_workspaces.Save(key, workspace);
  Placement::ArrangeWorkspace(key, nullptr, adoptCurrentGeometry);
  return true;
}

// Forgets a destroyed (or, in Manual mode, minimized) window in every workspace
// that knows it, then arranges the workspaces it left.
static void ForgetManagedWindow(HWND hwnd) {
  std::vector<DesktopMonitorKey> changedKeys;
  ForgetWindowFromOwners(hwnd, g_workspaces.OwnersOf(hwnd), &changedKeys);
  for (const auto& key : changedKeys) Placement::ArrangeWorkspace(key);
}

static void AddUniqueWorkspaceKey(
    std::vector<DesktopMonitorKey>& keys, const DesktopMonitorKey& key) {
  if (!key.monitor) return;
  if (std::none_of(keys.begin(), keys.end(),
                   [&](const DesktopMonitorKey& existing) {
                     return existing == key;
                   })) {
    keys.push_back(key);
  }
}

// Whether a window moving into a Floating-layout workspace from one in
// `sourceLayout` is placed there (`record` as it was at its source): one
// tiled, or still at a tile's size. A floating window, or one at its own frame
// in the Floating layout, stays where it is.
static bool ArrivalNeedsFloatingFrame(TileLayout sourceLayout, const WindowRecord& record) {
  return (sourceLayout != TileLayout::Floating || record.sizeOrigin == Model::SizeOrigin::Tile) &&
         record.state != ManageState::Floating;
}

// Whether `record`, a window of `workspace` an Always Float rule now floats, is
// centred (RuleFloatedCenter): one floated out of a tiled layout, or out of a
// tile's size. In the Floating layout one at its own frame stays there.
static bool AlwaysFloatNeedsFloatingFrame(const Workspace& workspace, const WindowRecord& record) {
  return record.state != ManageState::Floating &&
         (workspace.Layout() != TileLayout::Floating || record.sizeOrigin == Model::SizeOrigin::Tile);
}

// Transfers one managed record between repositories while allowing Workspace to
// rebase its layout-specific logical slot/weight at the destination. A pin stays
// with its workspace (Workspace::AdmitMigrated): false, moving nothing.
static bool MigrateManagedWindow(
    HWND hwnd, const DesktopMonitorKey& sourceKey, const DesktopMonitorKey& targetKey) {
  if (!hwnd || sourceKey == targetKey) return false;

  Workspace source;
  if (!g_workspaces.Load(sourceKey, &source)) return false;
  if (const WindowRecord* record = source.Find(hwnd); record && record->pinned) return false;
  const TileLayout sourceLayout = source.Layout();
  const bool wasFocused = source.LastFocusedWindow() == hwnd;

  WindowRecord record;
  if (!source.ExtractForMigration(hwnd, &record)) return false;
  const bool needsFloatingFrame = ArrivalNeedsFloatingFrame(sourceLayout, record);
  g_workspaces.Save(sourceKey, source);

  Workspace target;
  if (!g_workspaces.Load(targetKey, &target)) {
    target = MakeDefaultWorkspace(targetKey);
  }

  HWND insertionAnchor = nullptr;
  if (InsertsAfterFocusedWindow(RuntimeLifecycle::IsAutomaticMode())) {
    insertionAnchor = target.LastFocusedTiledWindow();
    if (insertionAnchor == hwnd) insertionAnchor = nullptr;
  }

  target.AdmitMigrated(std::move(record), insertionAnchor);
  if (wasFocused) target.RememberFocusedWindow(hwnd);

  if (needsFloatingFrame && target.Layout() == TileLayout::Floating) {
    const MoveSizeGesture gesture = Gestures::PeekMoveSizeGesture(hwnd);
    Placement::FloatingPlacementHint hint = Placement::MakeFloatingPlacementHintFromGesture(gesture);
    // Automatic migration owns passive geometry. Manual cross-desktop moves
    // never reach this path; same-desktop Manual monitor drags may repair only
    // when the completed user gesture supplies an explicit anchor.
    if (RuntimeLifecycle::IsAutomaticMode() ||
        hint.intent == Placement::FloatingPlacementIntent::PreserveAnchor) {
      // Arrangement places it. A desktop move can be reconciled before the
      // switch that follows it, while the window is still cloaked and its
      // desktop inactive, so placing it here could be refused for good.
      target.AwaitFloatingPlacement(hwnd, hint);
      // The hint holds the drop point now. Clear the gesture so a deferred
      // desktop migration cannot leave an old drag sample behind.
      if (hint.intent == Placement::FloatingPlacementIntent::PreserveAnchor) Gestures::ClearMoveSizeSamples(hwnd);
    }
  }

  g_workspaces.Save(targetKey, target);
  ++Diagnostics::g_runtime.counters.workspaceMigrations;
  Diagnostics::RecordEvent(
      L"workspace migration hwnd=%p sourceDesktop=%08X targetDesktop=%08X sourceMonitorId=%ls targetMonitorId=%ls",
      hwnd, sourceKey.desktopId.Data1, targetKey.desktopId.Data1,
      sourceKey.monitor.deviceId.c_str(), targetKey.monitor.deviceId.c_str());
  return true;
}

// Reconcile one tracked HWND to a single logical workspace. This mirrors the
// mature WM model: physical ownership is queried/observed globally, while the
// layout tree keeps one logical owner. If an older path already duplicated the
// HWND, prefer the record that is already in the observed workspace and remove
// every stale copy.
static bool EnsureUniqueWindowOwnership(
    HWND hwnd, const DesktopMonitorKey& targetKey,
    std::vector<DesktopMonitorKey>* changedKeys) {
  if (Platform::VirtualDesktop::IsPinnedDesktopId(targetKey.desktopId)) return false;
  const std::vector<DesktopMonitorKey> owners = g_workspaces.OwnersOf(hwnd);
  if (owners.empty()) return false;

  const bool targetAlreadyOwns = std::any_of(
      owners.begin(), owners.end(), [&](const DesktopMonitorKey& key) {
        return key == targetKey;
      });

  bool changed = false;
  if (!targetAlreadyOwns) {
    if (!g_workspaces.OwnersWhereRecord(hwnd, [](const WindowRecord& record) { return record.pinned; }).empty()) {
      return false;
    }
    const DesktopMonitorKey sourceKey = owners.front();
    if (!MigrateManagedWindow(hwnd, sourceKey, targetKey)) {
      Wh_Log(L"Failed to reconcile HWND %p to observed workspace", hwnd);
      return false;
    }

    changed = true;
    if (changedKeys) {
      AddUniqueWorkspaceKey(*changedKeys, sourceKey);
      AddUniqueWorkspaceKey(*changedKeys, targetKey);
    }
  }

  // MigrateManagedWindow removes its selected source and any pre-existing
  // destination record, but an old bug may have left more than two copies.
  // Remove every remaining non-target owner explicitly.
  g_workspaces.UpdateEach(
      owners,
      [&](const DesktopMonitorKey& ownerKey, Workspace& ownerState) {
        return ownerKey != targetKey && ownerState.Forget(hwnd);
      },
      [&](const DesktopMonitorKey& ownerKey) {
        changed = true;
        if (changedKeys) AddUniqueWorkspaceKey(*changedKeys, ownerKey);
      });

  if (owners.size() > 1) {
    Wh_Log(L"Repaired duplicate HWND ownership for %p (%zu logical owners)",
           hwnd, owners.size());
  }

  return changed;
}

static void ForgetWindowFromOwners(
    HWND hwnd, const std::vector<DesktopMonitorKey>& ownerKeys,
    std::vector<DesktopMonitorKey>* changedKeys) {
  g_workspaces.UpdateEach(
      ownerKeys,
      [&](const DesktopMonitorKey&, Workspace& workspace) { return workspace.Forget(hwnd); },
      [&](const DesktopMonitorKey& ownerKey) {
        if (changedKeys) AddUniqueWorkspaceKey(*changedKeys, ownerKey);
      });
  Gestures::ClearMoveSizeSamples(hwnd);
  // At once, not at the next discovery sweep: the same pass may admit it again.
  if (!g_workspaces.IsTracked(hwnd)) g_wm.ruleRuns.StoppedManaging(hwnd);
}

static std::vector<DesktopMonitorKey> ReconcileWindowOwnership(
    HWND hwnd, ReconcileScope scope,
    std::vector<DesktopMonitorKey> ownerKeys,
    std::vector<DesktopMonitorKey>* changedKeys) {
  const ReconcileScope ownershipScope = scope & (ReconcileScope::Desktop | ReconcileScope::Monitor);
  if (ownershipScope == ReconcileScope::None || ownerKeys.empty()) return ownerKeys;

  DesktopMonitorKey observedKey = ownerKeys.front();
  bool observedAnything = false;
  GUID desktopId{};
  // A newly shown window can report GUID_NULL until the shell assigns it a desktop.
  if (HasReconcileScope(ownershipScope, ReconcileScope::Desktop) &&
      Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &desktopId) &&
      !IsEqualGUID(desktopId, GUID_NULL)) {
    const bool pinned = Platform::VirtualDesktop::IsPinnedDesktopId(desktopId);
    const auto changedOwners = g_workspaces.OwnersWhereRecord(
        hwnd, [&](const WindowRecord& record) { return record.pinned != pinned; });
    if (pinned && !changedOwners.empty()) Gestures::ClearMoveSizeSamples(hwnd);
    g_workspaces.UpdateEach(
        changedOwners,
        [&](const DesktopMonitorKey&, Workspace& workspace) { return workspace.SetPinned(hwnd, pinned); },
        [&](const DesktopMonitorKey& key) {
          if (changedKeys) AddUniqueWorkspaceKey(*changedKeys, key);
        });
    if (pinned) {
      if (ownerKeys.size() > 1) {
        EnsureUniqueWindowOwnership(hwnd, ownerKeys.front(), changedKeys);
        ownerKeys.resize(1);
      }
      return ownerKeys;
    }
    observedKey.desktopId = desktopId;
    observedAnything = true;
  }

  if (HasReconcileScope(ownershipScope, ReconcileScope::Monitor)) {
    HMONITOR monitor = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
    Model::MonitorId monitorId;
    if (monitor && Model::MonitorId::FromHMonitor(monitor, &monitorId)) {
      observedKey.monitor = std::move(monitorId);
      observedAnything = true;
    }
  }

  if (observedAnything && observedKey.monitor) {
    // Manual groups are deliberately inert. Moving a member to another virtual
    // desktop breaks its membership instead of transplanting it into that
    // desktop's workspace. Monitor-only moves retain the existing migration
    // behavior; Automatic mode continues to migrate across both dimensions.
    if (RuntimeLifecycle::IsManualMode() && !IsEqualGUID(ownerKeys.front().desktopId, observedKey.desktopId)) {
      ForgetWindowFromOwners(hwnd, ownerKeys, changedKeys);
      return {};
    }

    EnsureUniqueWindowOwnership(hwnd, observedKey, changedKeys);
    ownerKeys = g_workspaces.OwnersOf(hwnd);
  }
  return ownerKeys;
}

// True when a suspended window that is visible again is on another desktop than
// `ownerKey`'s, or has no desktop yet (GUID_NULL, just after it is shown). It is
// leaving that workspace: restoring it there would place it at that workspace's
// geometry first, a visible jump (a tray app restored on another desktop flashed
// at its old Floating-layout frame before its new tile, traced). A failed query
// can't tell, so it holds nothing back.
static bool AwaitsDesktopOwnership(HWND hwnd, const DesktopMonitorKey& ownerKey) {
  GUID desktopId{};
  if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &desktopId)) return false;
  return IsEqualGUID(desktopId, GUID_NULL) || !IsEqualGUID(desktopId, ownerKey.desktopId);
}

// The suspension reason that applies to `hwnd`, a member of `workspace` in
// `state`, given its physical one. A borderless tile can legitimately cover the
// monitor when the configured work area has no visible insets or gaps: a tiled
// window that only looks fullscreen because it sits exactly on its own tile is
// not maximized. Native queries; plans `workspace` without changing it.
static SuspensionReason EffectiveSuspensionReason(
    const DesktopMonitorKey& key, const Workspace& workspace, HWND hwnd, ManageState state,
    SuspensionReason physicalReason) {
  if (physicalReason != SuspensionReason::Maximized || IsZoomed(hwnd) || state != ManageState::Tiled) {
    return physicalReason;
  }
  RECT authoritative{};
  RECT current{};
  if (Placement::GetCurrentAuthoritativeTiledRect(key, workspace, hwnd, &authoritative) &&
      Platform::Windows::GetWindowFrameRect(hwnd, &current) && Layout::RectsNear(current, authoritative)) {
    return SuspensionReason::None;
  }
  return physicalReason;
}

// How many settled passes a restored window still waiting for its desktop may
// schedule (each ReconcileDelayMs apart). The shell assigns one in about 10 ms.
inline constexpr unsigned kMaxDesktopOwnershipWaits = 5;

static void ReconcileWindowParticipation(
    HWND hwnd, const std::vector<DesktopMonitorKey>& ownerKeys,
    std::vector<DesktopMonitorKey>* changedKeys) {
  const SuspensionReason physicalReason = Platform::Windows::GetPhysicalSuspensionReason(hwnd);

  // In Manual mode, minimizing is an explicit departure from the managed group.
  // Forget the logical member entirely; restoring the HWND won't re-admit it
  // because Manual discovery remains closed. Maximization is intentionally
  // different: suspend it so restore returns to the exact saved slot/weight.
  if (RuntimeLifecycle::IsManualMode() && physicalReason == SuspensionReason::Minimized) {
    ForgetWindowFromOwners(hwnd, ownerKeys, changedKeys);
    return;
  }

  for (const auto& ownerKey : ownerKeys) {
    Workspace workspace;
    if (!g_workspaces.Load(ownerKey, &workspace)) continue;

    const WindowRecord* record = workspace.Find(hwnd);
    if (!record) continue;

    SuspensionReason reason =
        EffectiveSuspensionReason(ownerKey, workspace, hwnd, record->state, physicalReason);
    if (reason == SuspensionReason::None && record->pinned) reason = SuspensionReason::Pinned;

    bool changed = false;
    const bool settlingBeforeSuspension =
        record->state == ManageState::Tiled &&
        record->settling;
    // A pin still at its tile's size gets the frame Float would give it (ADR 0006).
    const bool pinLeavesTile = reason == SuspensionReason::Pinned && record->sizeOrigin == Model::SizeOrigin::Tile &&
        (record->state == ManageState::Tiled ||
         (record->state == ManageState::Suspended && record->suspensionReason != SuspensionReason::Pinned));

    if (record->state == ManageState::Tiled &&
        reason != SuspensionReason::None) {
      Gestures::ClearMoveSizeSamples(hwnd);
      const bool suspended = workspace.Suspend(hwnd, reason);
      changed |= suspended;
      if (suspended && settlingBeforeSuspension) {
        changed |= Placement::RestorePendingSettlingRecoveryAfterSuspension(
            ownerKey, hwnd, &workspace);
      }
    } else if (record->state == ManageState::Suspended) {
      if (reason == SuspensionReason::None) {
        if (AwaitsDesktopOwnership(hwnd, ownerKey)) {
          // The next settled pass moves it to its desktop's workspace first,
          // then restores it there (ReconcileSettledKnownWindows). Schedule
          // that pass rather than wait for an unrelated event, a few times:
          // a window that never reports a desktop must not poll forever.
          unsigned& waits = g_wm.lifecycle.desktopOwnershipWaits[hwnd];
          if (waits < kMaxDesktopOwnershipWaits) {
            ++waits;
            ScheduleLifecycleReconcile(hwnd);
          } else {
            RequeueDirtyWindows({hwnd});
          }
          continue;
        }
        g_wm.lifecycle.desktopOwnershipWaits.erase(hwnd);
        // Keep where the pin was left, if its size actually changed from the tile's.
        RECT pinFrame{};
        if (record->suspensionReason == SuspensionReason::Pinned && record->sizeOrigin != Model::SizeOrigin::Tile &&
            Platform::Windows::GetDisplayedWindowFrameRect(hwnd, &pinFrame)) {
          changed |= workspace.RememberFloatingGeometry(
              hwnd, pinFrame,
              Platform::Monitors::GetMonitorEffectiveDpi(Platform::Windows::GetWindowPhysicalMonitor(hwnd)));
        }
        // In the Floating layout it now waits for its floating frame, which
        // arranging its workspace applies.
        changed |= workspace.Restore(hwnd);
      } else {
        if (workspace.Suspend(hwnd, reason)) {
          changed = true;
        }
      }
    }
    const WindowRecord* suspended = workspace.Find(hwnd);
    if (pinLeavesTile && suspended && suspended->state == ManageState::Suspended &&
        suspended->suspensionReason == SuspensionReason::Pinned) {
      changed |= workspace.AwaitFloatingPlacement(hwnd, {Placement::FloatingPlacementIntent::CenterWithFloatingSize});
    }

    if (changed) {
      g_workspaces.Save(ownerKey, workspace);
      if (changedKeys) AddUniqueWorkspaceKey(*changedKeys, ownerKey);
    }
  }
}

static void ReconcileKnownWindow(
    HWND hwnd, ReconcileScope scope,
    std::vector<DesktopMonitorKey>* changedKeys) {
  std::vector<DesktopMonitorKey> ownerKeys = g_workspaces.OwnersOf(hwnd);
  if (ownerKeys.empty()) return;

  if (!IsWindow(hwnd) || Platform::Windows::IsWindowExcludedByRules(hwnd)) {
    ForgetWindowFromOwners(hwnd, ownerKeys, changedKeys);
    return;
  }

  // HWND values are reusable. A destroy event can be missed during a brief hook/
  // shell lifecycle gap and the numeric handle may later identify another process.
  // Never let the old logical record silently attach itself to that new window.
  DWORD livePid = 0;
  GetWindowThreadProcessId(hwnd, &livePid);
  bool pidMismatch = false;
  for (const auto& ownerKey : ownerKeys) {
    Workspace workspace;
    if (!g_workspaces.Load(ownerKey, &workspace)) continue;
    const WindowRecord* record = workspace.Find(hwnd);
    if (record && record->pid != 0 && livePid != 0 && record->pid != livePid) {
      pidMismatch = true;
      break;
    }
  }
  if (pidMismatch) {
    Diagnostics::RecordEvent(
        L"discarded stale HWND ownership after PID reuse hwnd=%p livePid=%lu",
        hwnd, livePid);
    ForgetWindowFromOwners(hwnd, ownerKeys, changedKeys);
    return;
  }

  ownerKeys = ReconcileWindowOwnership(hwnd, scope, std::move(ownerKeys), changedKeys);
  if (ownerKeys.empty()) return;

  // Always Float follows the match. Clear the flag when the match ends so
  // the window can be tiled later. Only owners whose record would change are
  // updated: this runs for every known window on a desktop switch, and
  // updating means copying the workspace.
  if (Platform::Windows::ShouldWindowAlwaysFloat(hwnd)) {
    g_workspaces.UpdateEach(
        g_workspaces.OwnersWhereRecord(
            hwnd, [](const WindowRecord& record) {
              return !record.pinned && (!record.alwaysFloating || record.state != ManageState::Floating);
            }),
        [&](const DesktopMonitorKey&, Workspace& workspace) {
          const WindowRecord* record = workspace.Find(hwnd);
          const bool needsFloatingFrame = record && AlwaysFloatNeedsFloatingFrame(workspace, *record);
          if (!workspace.EnforceAlwaysFloating(hwnd)) return false;
          if (needsFloatingFrame) {
            workspace.AwaitFloatingPlacement(hwnd, {Placement::FloatingPlacementIntent::RuleFloatedCenter});
          }
          return true;
        },
        [&](const DesktopMonitorKey& ownerKey) {
          if (changedKeys) AddUniqueWorkspaceKey(*changedKeys, ownerKey);
        });
  } else {
    g_workspaces.UpdateEach(
        g_workspaces.OwnersWhereRecord(hwnd, [](const WindowRecord& record) { return record.alwaysFloating; }),
        [&](const DesktopMonitorKey&, Workspace& workspace) { return workspace.ClearAlwaysFloating(hwnd); });
  }

  if (HasReconcileScope(scope, ReconcileScope::Participation)) {
    ReconcileWindowParticipation(hwnd, ownerKeys, changedKeys);
  }
}

// Orchestration only: choose the known HWND set, then run the explicitly scoped
// ownership/participation phases for each one.
static void ReconcileKnownWindows(
    ReconcileScope scope, std::vector<DesktopMonitorKey>* changedKeys,
    HWND onlyHwnd) {
  ++Diagnostics::g_runtime.counters.reconcileCalls;
  const std::vector<HWND> known = onlyHwnd
                                      ? std::vector<HWND>{onlyHwnd}
                                      : g_workspaces.KnownWindows();
  Diagnostics::g_runtime.counters.reconcileWindowsExamined += known.size();
  for (HWND hwnd : known) ReconcileKnownWindow(hwnd, scope, changedKeys);
}

static void AddUniqueMonitor(std::vector<HMONITOR>& monitors, HMONITOR monitor) {
  if (Platform::Monitors::IsLiveMonitorHandle(monitor) &&
      std::find(monitors.begin(), monitors.end(), monitor) == monitors.end()) {
    monitors.push_back(monitor);
  }
}

static void AddPendingWorkspaceArrange(const GUID& desktopId, HMONITOR monitor) {
  if (!Platform::Monitors::IsLiveMonitorHandle(monitor)) return;
  // Only if not scheduled already
  auto it = std::find_if(
      g_wm.lifecycle.pendingArranges.begin(), g_wm.lifecycle.pendingArranges.end(),
      [&](const PendingWorkspaceArrange& pending) {
        return pending.monitor == monitor && IsEqualGUID(pending.desktopId, desktopId);
      });
  if (it == g_wm.lifecycle.pendingArranges.end()) {
    g_wm.lifecycle.pendingArranges.push_back({desktopId, monitor});
  }
}

static std::vector<std::vector<HWND>> CollectDirtySuspendedWindowsForMonitors(
    const std::vector<HWND>& dirtyWindows,
    const std::vector<HMONITOR>& monitors,
    const GUID& desktopId) {
  std::vector<std::vector<HWND>> snapshots(monitors.size());
  if (!RuntimeLifecycle::IsAutomaticMode() || dirtyWindows.empty() || monitors.empty()) {
    return snapshots;
  }

  for (HWND hwnd : dirtyWindows) {
    if (!hwnd || !IsWindow(hwnd) || Platform::Windows::IsWindowTrackedInAnyState(hwnd)) continue;
    if (!IsWindowVisible(hwnd) || !Platform::Windows::WindowCanBeManaged(hwnd) || !IsWindowEnabled(hwnd)) {
      continue;
    }

    const SuspensionReason reason = Platform::Windows::GetPhysicalSuspensionReason(hwnd);
    if (reason != SuspensionReason::Minimized &&
        reason != SuspensionReason::Maximized) {
      continue;
    }

    GUID windowDesktop{};
    if (!Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &windowDesktop) ||
        !IsEqualGUID(windowDesktop, desktopId)) {
      continue;
    }

    const HMONITOR monitor = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
    auto it = std::find(monitors.begin(), monitors.end(), monitor);
    if (it == monitors.end()) continue;

    snapshots[static_cast<size_t>(it - monitors.begin())].push_back(hwnd);
  }

  return snapshots;
}

enum class WorkspaceDiscoveryStatus { Unavailable, DesktopChanged, Unchanged, Saved };

struct WorkspaceDiscovery {
  DesktopMonitorKey key{}; // Resolved unless status is Unavailable.
  WorkspaceDiscoveryStatus status = WorkspaceDiscoveryStatus::Unavailable;
  // Ownership repair may save other workspaces even when this one is Unchanged.
  std::vector<DesktopMonitorKey> ownershipChanges;
};

// WM thread only. Merges a desktop-bound snapshot; absence never removes a record.
// Tracked ownership is verified separately from Automatic-only new admission.
// DesktopChanged schedules a retry without importing this snapshot. Other outcomes
// may query native windows and save ownership repairs; nothing is placed here
// (arrangement places new floating windows). Saved means the requested workspace
// itself was saved. Input snapshots are never retained. With
// `rememberArrivalFrames` (as a pause ends), each window it newly tiles keeps
// its current frame, where it was before it was tiled, for the next pause to
// return it to (RememberFramesBeforeTiling).
static WorkspaceDiscovery DiscoverWorkspaceWindows(
    HMONITOR monitor, const GUID& desktopId, const std::vector<HWND>& snapshot,
    const std::vector<HWND>* suspendedSnapshot = nullptr, bool rememberArrivalFrames = false) {
  WorkspaceDiscovery result;
  if (!Platform::Monitors::IsLiveMonitorHandle(monitor)) return result;

  DesktopMonitorKey& key = result.key;
  if (!DesktopMonitorKey::FromHMonitor(desktopId, monitor, &key)) return result;

  const bool admitUntracked = RuntimeLifecycle::IsAutomaticMode();
  const bool initializing = admitUntracked && !g_workspaces.Contains(key);
  const std::vector<HWND> initialSnapshot = initializing
      ? Platform::Windows::CollectWorkspaceWindowsForInitialization(monitor, desktopId)
      : std::vector<HWND>{};

  if (!ValidateSnapshotDesktop(desktopId)) {
    result.status = WorkspaceDiscoveryStatus::DesktopChanged;
    return result;
  }
  result.status = WorkspaceDiscoveryStatus::Unchanged;
  bool changed = ReconcileTrackedSnapshotOwnership(
      key, initializing ? initialSnapshot : snapshot, &result.ownershipChanges);

  Workspace workspace;
  bool hasState = g_workspaces.Load(key, &workspace);
  if (!hasState) workspace = MakeDefaultWorkspace(key);
  std::unordered_set<HWND> known;
  if (rememberArrivalFrames) {
    for (const auto& [hwnd, record] : workspace.Records()) known.insert(hwnd);
  }

  if (initializing &&
      SeedInitialSnapshot(workspace, initialSnapshot, true)) {
    hasState = true;
    changed = true;
  }
  changed |= RestoreSuspendedSnapshot(workspace, snapshot);

  std::vector<HWND> newlyAdmittedWindows;
  if (AdmitUntrackedSnapshot(
          workspace, snapshot, admitUntracked, true,
          &newlyAdmittedWindows)) {
    hasState = true;
    changed = true;
  }
  if (suspendedSnapshot &&
      AdmitUntrackedSuspendedSnapshot(
          workspace, *suspendedSnapshot, admitUntracked, true)) {
    hasState = true;
    changed = true;
  }
  if (rememberArrivalFrames && !newlyAdmittedWindows.empty()) {
    RememberFramesBeforeTiling(workspace, known, Platform::Monitors::GetMonitorEffectiveDpi(monitor));
  }

  // Automatic discovery owns the first floating geometry of a genuinely new
  // window; arrangement applies it. A rule-floated admission already waits to be
  // centered (MakeFloatingAdmissionRecord), including when the whole workspace is
  // Floating. Other Floating-layout admissions get the configured sizing policy.
  if (workspace.Layout() == TileLayout::Floating) {
    for (HWND hwnd : newlyAdmittedWindows) {
      const WindowRecord* record = workspace.Find(hwnd);
      if (record && record->state == ManageState::Tiled && !record->pendingFloatingPlacement) {
        workspace.AwaitFloatingPlacement(
            hwnd, Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::NewWindowCenter});
      }
    }
  }

  // Selection used the retained pre-admission focus. Once membership is stable,
  // let a newly admitted foreground HWND become the next retained focus anchor.
  HWND foreground = Platform::Windows::ReadForegroundWindow();
  if (foreground && workspace.HasRecord(foreground)) {
    workspace.RememberFocusedWindow(foreground);
  }

  if (!hasState || !changed) return result;
  g_workspaces.Save(key, workspace);
  result.status = WorkspaceDiscoveryStatus::Saved;
  return result;
}

// Runs the normal discovery path for one monitor. The pipeline is always active;
// DiscoverWorkspaceWindows() alone decides whether unknown HWNDs may be admitted;
// Manual-mode retention decisions are handled by the reconciliation policy.
// `rememberArrivalFrames`: see DiscoverWorkspaceWindows.
static bool DiscoverCurrentWorkspaceOnMonitor(HMONITOR monitor, bool rememberArrivalFrames = false) {
  if (!monitor) return false;

  GUID currentDesktop{};
  if (!Platform::VirtualDesktop::InitializeVirtualDesktopAPI() || !Platform::VirtualDesktop::GetCurrentDesktopId(&currentDesktop)) {
    return false;
  }

  std::vector<HMONITOR> monitors{monitor};
  RouteNewWindows(monitors);
  const auto snapshots = Platform::Windows::CollectTileWindowsForMonitors(monitors, currentDesktop);
  bool arranged = false;
  std::vector<DesktopMonitorKey> arrangedKeys;
  std::vector<DesktopMonitorKey> ownershipChanged;
  for (size_t i = 0; i < monitors.size(); ++i) {
    DesktopMonitorKey key{};
    if (!DesktopMonitorKey::FromHMonitor(currentDesktop, monitors[i], &key)) continue;
    const auto discovery =
        DiscoverWorkspaceWindows(monitors[i], currentDesktop, snapshots[i], nullptr, rememberArrivalFrames);
    for (const auto& changed : discovery.ownershipChanges) AddUniqueWorkspaceKey(ownershipChanged, changed);
    // Before arranging, as in DiscoverAndArrangeMonitors: Make master places a
    // window once.
    if (discovery.status == WorkspaceDiscoveryStatus::Saved) RunDiscoveredWindowRules();

    // An unchanged workspace may still need its existing layout reinforced.
    if (discovery.status != WorkspaceDiscoveryStatus::Saved && !g_workspaces.Contains(key)) continue;
    Placement::ArrangeWorkspace(key);
    AddUniqueWorkspaceKey(arrangedKeys, key);
    arranged = true;
  }
  // A workspace ownership repair took a window from would keep its gap until
  // its next event; the settled pass arranges these too (globallyChanged).
  for (const DesktopMonitorKey& changed : ownershipChanged) {
    if (std::find(arrangedKeys.begin(), arrangedKeys.end(), changed) != arrangedKeys.end()) continue;
    Placement::ArrangeWorkspace(changed);
    arranged = true;
  }
  return arranged;
}

static void EnumerateCurrentMonitors(std::vector<HMONITOR>& monitors) {
  // This helper means "current OS topology", not "merge more monitor handles".
  monitors.clear();
  EnumDisplayMonitors(
      nullptr, nullptr,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM lParam) WINAPI -> BOOL {
        auto* list = reinterpret_cast<std::vector<HMONITOR>*>(lParam);
        AddUniqueMonitor(*list, monitor);
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&monitors));
}

// During a virtual-desktop switch, DWM cloaks and uncloaks windows one at a time.
// Snapshot otherwise eligible windows by desktop GUID while deliberately ignoring
// that transient cloak bit. Known membership therefore survives the transition;
// the admission boundary defers unknown cloaked HWNDs to the settled pass.
static std::vector<HWND> GetTileWindowsAfterDesktopSwitch(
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

        if (Platform::Windows::GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None) return TRUE;
        if (!Platform::Windows::WindowCanBeManaged(hwnd)) return TRUE;
        if (!Platform::Windows::IsWindowTrackedInAnyState(hwnd) && !IsWindowEnabled(hwnd)) return TRUE;

        // Monitor first: it is a local read, while the desktop query is a
        // synchronous call into the shell. Each window is on one monitor, so a
        // per-monitor scan asks the shell about it once, not once per monitor.
        if (Platform::Windows::GetWindowPhysicalMonitor(hwnd) != ctx->targetMonitor) return TRUE;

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

// Native CurrentVirtualDesktopChanged is the authoritative workspace transition
// signal. The cloak-insensitive snapshot is used only to discover new incoming
// windows; known WindowRecord membership is never rebuilt from shell visibility.
static void HandleVirtualDesktopChanged() {
  InterlockedExchange(&g_vd.changeQueued, 0);
  ++Diagnostics::g_runtime.counters.virtualDesktopChangesProcessed;

  GUID currentDesktop{};
  if (!Platform::VirtualDesktop::InitializeVirtualDesktopAPI() || !Platform::VirtualDesktop::GetCurrentDesktopId(&currentDesktop)) {
    // The native callback is an authoritative transition signal, but without a
    // current GUID we cannot prove that an existing placement lease still belongs
    // to the active desktop. Drop those short-lived contracts and retry normally.
    Placement::DiscardAllPendingProofs();
    Wh_Log(L"Native VD change received but current desktop query failed");
    Diagnostics::RecordEvent(L"virtual desktop notification: current desktop query failed");
    ScheduleLifecycleReconcile(nullptr);
    return;
  }

  Diagnostics::RecordEvent(
      L"virtual desktop changed currentDesktop=%08X", currentDesktop.Data1);
  // Duplicate callbacks for the desktop already reconciled are not a switch, so
  // they queue no second toast. The incoming settled pass establishes fresh
  // leases for any placements it has to issue.
  ObserveCurrentDesktop(currentDesktop, true);

  // A native VD transition is an authoritative reason to repair desktop ownership.
  // Do not infer monitor migration here; defer visibility/window-state participation
  // until the shell's cloak/show burst has settled.
  std::vector<DesktopMonitorKey> changedKeys;
  ReconcileKnownWindows(ReconcileScope::Desktop, &changedKeys);
  for (const auto& key : changedKeys) {
    if (IsEqualGUID(key.desktopId, currentDesktop)) {
      AddPendingWorkspaceArrange(key.desktopId, key.ResolveMonitor());
    }
  }

  std::vector<HMONITOR> monitors;
  EnumerateCurrentMonitors(monitors);

  // FancyWM refreshes ownership and then unconditionally invalidates the incoming
  // desktop layout. Do the equivalent here, but defer actual placement until the
  // shell's cloak/uncloak burst settles. Existing workspaces are reinforced even
  // when their bookkeeping did not change.
  for (HMONITOR monitor : monitors) {
    DesktopMonitorKey knownKey{};
    if (!DesktopMonitorKey::FromHMonitor(currentDesktop, monitor, &knownKey)) continue;
    if (g_workspaces.Contains(knownKey)) {
      AddPendingWorkspaceArrange(currentDesktop, monitor);
    }
  }

  for (HMONITOR monitor : monitors) {
    std::vector<HWND> snapshot = GetTileWindowsAfterDesktopSwitch(monitor, currentDesktop);
    const auto discovery = DiscoverWorkspaceWindows(monitor, currentDesktop, snapshot);
    if (discovery.status == WorkspaceDiscoveryStatus::Saved) {
      // New/migrated membership is also reinforced by the same settled pass.
      AddPendingWorkspaceArrange(currentDesktop, monitor);
    }
  }

  // Coalesce the remaining shell burst for discovery/fallback and the unconditional
  // incoming-desktop reinforcement. The settled pass may also repair physical state.
  ScheduleLifecycleReconcile(nullptr);
}

static void HandleViewVirtualDesktopChanged() {
  InterlockedExchange(&g_vd.viewChangeQueued, 0);
  // Pinning an app can change the desktop reported for several known windows.
  RequeueDirtyWindows(g_workspaces.KnownWindows());
  g_wm.borders.pinsChanged = true;  // Of any window, managed or not.
  g_wm.ruleRuns.pinsChanged = true;
  ScheduleLifecycleReconcile(nullptr);
}

// Coalesce shell visibility bursts for discovery and deferred placement. Generic
// lifecycle events are dirty signals: after the settle delay we may re-query
// desktop ownership for the affected tracked HWND, but never infer ownership
// directly from HIDE/SHOW/CLOAK itself.
static void ScheduleLifecycleReconcile(HWND hwnd) {
  ++Diagnostics::g_runtime.counters.lifecycleScheduleRequests;
  // HotkeyThreadProc owns this vector/timer; no additional lock is required.
  if (hwnd && std::find(g_wm.lifecycle.dirtyWindows.begin(), g_wm.lifecycle.dirtyWindows.end(), hwnd) ==
                  g_wm.lifecycle.dirtyWindows.end()) {
    g_wm.lifecycle.dirtyWindows.push_back(hwnd);
  }

  if (g_wm.timers.lifecycle) ++Diagnostics::g_runtime.counters.lifecycleTimerResets;
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);

  g_wm.timers.lifecycle = SetTimer(nullptr, 0, g_settings.reconcileDelayMs, nullptr);
  if (!g_wm.timers.lifecycle) {
    Wh_Log(L"Failed to schedule lifecycle timer; queueing immediate reconciliation");
    const DWORD threadId = g_wm.threadId.load(std::memory_order_acquire);
    if (threadId) {
      PostThreadMessage(threadId, WM_APP_RECONCILE_NOW, 0, 0);
    }
  }
}

static void ScheduleNextDiscoveryRetryTimer() {
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.discoveryRetry);
  if (g_wm.lifecycle.discoveryRetries.empty()) return;

  const ULONGLONG now = GetTickCount64();
  ULONGLONG earliestDue = g_wm.lifecycle.discoveryRetries.front().dueTickMs;
  for (const auto& pending : g_wm.lifecycle.discoveryRetries) {
    earliestDue = std::min(earliestDue, pending.dueTickMs);
  }
  const UINT delayMs = earliestDue > now
                           ? static_cast<UINT>(earliestDue - now)
                           : 1;
  g_wm.timers.discoveryRetry = SetTimer(nullptr, 0, delayMs, nullptr);
  if (!g_wm.timers.discoveryRetry) {
    Wh_Log(L"Failed to schedule slow-application discovery timer");
    g_wm.lifecycle.discoveryRetries.clear();
  }
}

// This stage owns only untracked HWNDs. Once discovery succeeds,
// ArrangeWorkspace establishes any needed post-placement conformance lease.
static void ProcessDiscoveryRetryTimer() {
  RuntimeLifecycle::AssertWmThread(L"ProcessDiscoveryRetryTimer");
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.discoveryRetry);
  if (!RuntimeLifecycle::IsAutomaticMode() && !g_wm.routing.ready) {
    g_wm.lifecycle.discoveryRetries.clear();
    return;
  }

  const ULONGLONG now = GetTickCount64();
  std::vector<PendingDiscoveryRetry> due;
  g_wm.lifecycle.discoveryRetries.erase(
      std::remove_if(
          g_wm.lifecycle.discoveryRetries.begin(),
          g_wm.lifecycle.discoveryRetries.end(),
          [&](const PendingDiscoveryRetry& pending) {
            if (pending.dueTickMs > now) return false;
            due.push_back(pending);
            return true;
          }),
      g_wm.lifecycle.discoveryRetries.end());
  ScheduleNextDiscoveryRetryTimer();

  std::vector<HMONITOR> monitors;
  for (const auto& pending : due) {
    if (!pending.hwnd || !pending.processId ||
        !Platform::Windows::IsSameLiveWindow(pending.hwnd, pending.processId) ||
        Platform::Windows::IsWindowTrackedInAnyState(pending.hwnd)) {
      continue;
    }
    AddUniqueMonitor(monitors,
                     Platform::Windows::GetCurrentManagedWindowMonitor(pending.hwnd));
  }
  RouteNewWindows(monitors);
  for (HMONITOR monitor : monitors) DiscoverCurrentWorkspaceOnMonitor(monitor);
  if (!g_wm.overflow.queue.empty()) ScheduleLifecycleReconcile(nullptr);
}

// --- Settled lifecycle pass: stages ------------------------------------------

// Puts dirty windows back so the next pass handles them again (no duplicates).
static void RequeueDirtyWindows(const std::vector<HWND>& dirtyWindows) {
  for (HWND hwnd : dirtyWindows) {
    if (hwnd && !Model::ContainsWindow(g_wm.lifecycle.dirtyWindows, hwnd)) {
      g_wm.lifecycle.dirtyWindows.push_back(hwnd);
    }
  }
}

// Native notifications are primary, but a settled cloak/uncloak burst can
// independently detect a missed subscription/callback. ObserveCurrentDesktop has
// already made the switch take effect; this records that the notification missed it.
static void RecordMissedDesktopSwitch(const GUID& currentDesktop) {
  ++Diagnostics::g_runtime.counters.virtualDesktopFallbackChanges;
  Diagnostics::RecordEvent(
      L"virtual desktop change recovered from settled WinEvents currentDesktop=%08X",
      currentDesktop.Data1);
  // A missed native callback is also a high-confidence signal that an exhausted
  // subscription retry burst deserves one fresh attempt sequence.
  if (g_vd.abi.notification.methodCount > 0 && !g_vd.notificationsRegistered) {
    RuntimeLifecycle::RequestMaintenance(true);
  }
}

// True for an unknown window this pass's discovery can't admit, told by local
// reads alone: hidden, not its own top-level root, or a tool window or shell
// surface (WindowCanBeManaged rejects these whatever the rules say). It can't
// start a workspace, so there is no need to ask the shell where it is. Explorer
// shows such windows at every desktop switch. A window still acquiring its final
// styles is looked at again by its discovery retry.
static bool CannotStartWorkspace(HWND hwnd) {
  return !IsWindowVisible(hwnd) || SharedRules::RejectNonTopLevel(hwnd) ||
         SharedRules::RejectToolOrShellWindow(hwnd);
}

// Chooses the monitors this pass must discover on. After a desktop switch or a
// display change, that is every connected monitor (and existing workspaces are
// re-arranged); otherwise only monitors with a known workspace. Either way, add
// monitors showing a dirty window, so a new desktop+monitor workspace can start:
// a tracked one, or an unknown one that could be admitted (CannotStartWorkspace).
// May reconcile monitor ownership (topology changes) into `globallyChanged`.
static std::vector<HMONITOR> CollectMonitorsForPass(
    const GUID& currentDesktop, bool desktopSwitched, const std::vector<HWND>& dirtyWindows,
    std::vector<DesktopMonitorKey>* globallyChanged) {
  std::vector<HMONITOR> monitors;
  if (desktopSwitched || g_wm.lifecycle.forceMonitorReconcile) {
    // Authoritative desktop/topology passes derive their boundary set from the OS,
    // not from whatever workspace keys happened to exist before the transition.
    EnumerateCurrentMonitors(monitors);
    for (HMONITOR monitor : monitors) {
      DesktopMonitorKey key{};
      if (!DesktopMonitorKey::FromHMonitor(currentDesktop, monitor, &key)) continue;
      if (g_workspaces.Contains(key)) AddPendingWorkspaceArrange(currentDesktop, monitor);
    }
  } else {
    monitors = g_workspaces.MonitorsOnDesktop(currentDesktop);
  }

  if (g_wm.lifecycle.forceMonitorReconcile) {
    ReconcileKnownWindows(ReconcileScope::Monitor, globallyChanged);
    g_wm.lifecycle.forceMonitorReconcile = false;
  }

  for (HWND hwnd : dirtyWindows) {
    if (!hwnd || !IsWindow(hwnd)) continue;
    // Local reads first: the desktop query is a synchronous call into the shell.
    if (!Platform::Windows::IsWindowTrackedInAnyState(hwnd) && CannotStartWorkspace(hwnd)) continue;
    BOOL onCurrent = FALSE;
    if (!Platform::VirtualDesktop::IsWindowOnCurrentDesktopSafe(hwnd, &onCurrent) || !onCurrent) continue;
    AddUniqueMonitor(monitors, Platform::Windows::GetWindowPhysicalMonitor(hwnd));
  }
  return monitors;
}

// Runs discovery for each monitor's snapshot and arranges every workspace that
// was saved or has a pending arrange request. Returns the keys it arranged;
// ownership repairs found along the way are added to `globallyChanged`.
static std::vector<DesktopMonitorKey> DiscoverAndArrangeMonitors(
    const GUID& currentDesktop, const std::vector<HMONITOR>& monitors,
    const std::vector<std::vector<HWND>>& snapshots,
    const std::vector<std::vector<HWND>>& suspendedSnapshots,
    std::vector<DesktopMonitorKey>* globallyChanged) {
  std::vector<DesktopMonitorKey> arrangedKeys;
  for (size_t monitorIndex = 0; monitorIndex < monitors.size(); ++monitorIndex) {
    const HMONITOR monitor = monitors[monitorIndex];
    const auto discovery = DiscoverWorkspaceWindows(
        monitor, currentDesktop, snapshots[monitorIndex], &suspendedSnapshots[monitorIndex]);
    for (const auto& key : discovery.ownershipChanges) AddUniqueWorkspaceKey(*globallyChanged, key);
    // New windows run their Discovered actions before the first arrangement,
    // so Make master places a window once, in the master slot, rather than
    // moving it there afterwards.
    if (discovery.status == WorkspaceDiscoveryStatus::Saved) RunDiscoveredWindowRules();
    const bool pendingArrange = std::any_of(
        g_wm.lifecycle.pendingArranges.begin(), g_wm.lifecycle.pendingArranges.end(),
        [&](const PendingWorkspaceArrange& pending) {
          return pending.monitor == monitor && IsEqualGUID(pending.desktopId, currentDesktop);
        });
    if (discovery.status == WorkspaceDiscoveryStatus::Saved || pendingArrange) {
      Placement::ArrangeWorkspace(discovery.key);
      AddUniqueWorkspaceKey(arrangedKeys, discovery.key);
    }
  }
  return arrangedKeys;
}

// Admission is intentionally decided only after the settled snapshot. If a
// plausible candidate is still unknown, its first observation may have raced
// application initialization or shell desktop registration. Give it one
// independent re-observation after SlowApplicationDelayMs, without polling.
static void ScheduleDiscoveryRetries(const std::vector<HWND>& dirtyWindows) {
  if (!(RuntimeLifecycle::IsAutomaticMode() || g_wm.routing.ready) ||
      !g_settings.slowApplicationDelayMs) {
    return;
  }
  bool addedRetry = false;
  const ULONGLONG dueTickMs = GetTickCount64() + g_settings.slowApplicationDelayMs;
  for (HWND hwnd : dirtyWindows) {
    if (!hwnd || !IsWindow(hwnd) || Platform::Windows::IsWindowTrackedInAnyState(hwnd) ||
        !(RuntimeLifecycle::IsAutomaticMode() || !g_wm.routing.evaluated.count(hwnd)) ||
        Platform::Windows::GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None ||
        GetAncestor(hwnd, GA_ROOT) != hwnd) {
      continue;
    }
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (!processId) continue;

    auto existing = std::find_if(
        g_wm.lifecycle.discoveryRetries.begin(), g_wm.lifecycle.discoveryRetries.end(),
        [&](const PendingDiscoveryRetry& pending) { return pending.hwnd == hwnd; });
    if (existing != g_wm.lifecycle.discoveryRetries.end()) {
      if (existing->processId == processId) continue;
      *existing = {hwnd, processId, dueTickMs};
    } else {
      g_wm.lifecycle.discoveryRetries.push_back({hwnd, processId, dueTickMs});
    }
    addedRetry = true;
  }
  if (addedRetry) ScheduleNextDiscoveryRetryTimer();
}

// The settled pass's known-window step. Desktop ownership comes first: dirty
// tracked HWNDs (every known one after a missed switch) get a desktop check,
// since per-window moves emit no desktop change. A hidden window shown on
// another desktop then moves to that desktop's workspace before participation
// restores it there, never at its old workspace's geometry first.
static void ReconcileSettledKnownWindows(
    const std::vector<HWND>& dirtyWindows, bool desktopSwitched,
    std::vector<DesktopMonitorKey>* changedKeys) {
  if (desktopSwitched) ReconcileKnownWindows(ReconcileScope::Desktop, changedKeys);
  for (HWND hwnd : dirtyWindows) {
    if (!hwnd || !Platform::Windows::IsWindowTrackedInAnyState(hwnd)) continue;
    ReconcileKnownWindows(ReconcileScope::Desktop, changedKeys, hwnd);
  }
  ReconcileKnownWindows(ReconcileScope::Participation, changedKeys);
  // A dirty window still waiting for a floating placement (it was cloaked when
  // its workspace was last arranged, say) may be placeable now. Arranging its
  // workspace tries again; its own events are the retries, so nothing polls.
  if (!changedKeys) return;
  for (HWND hwnd : dirtyWindows) {
    for (const auto& key : g_workspaces.OwnersAwaitingFloatingPlacement(hwnd)) {
      AddUniqueWorkspaceKey(*changedKeys, key);
    }
  }
}

// After a lifecycle burst settles, reconcile tracked-window physical and desktop
// state, discover eligible windows only on the current desktop, then arrange each
// changed or pending workspace once and refresh the tray.
//
// If the active desktop changes while this runs, the pass stops and requeues its
// work; nothing it already committed is lost. WM thread only.
static void ReconcileDeferredLifecycle() {
  ++Diagnostics::g_runtime.counters.lifecycleReconciles;
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);

  std::vector<HWND> dirtyWindows;
  dirtyWindows.swap(g_wm.lifecycle.dirtyWindows);
  Diagnostics::RecordLifecycleBurst(dirtyWindows.size(), g_wm.lifecycle.pendingArranges.size());

  // 1. Resolve desktop identity before mutating model state. If Explorer is still
  // coming up (or restarting), preserve the dirty set and let the single runtime
  // maintenance owner recover COM before this exact work is retried.
  GUID currentDesktop{};
  if (!Platform::VirtualDesktop::InitializeVirtualDesktopAPI() ||
      !Platform::VirtualDesktop::GetCurrentDesktopId(&currentDesktop)) {
    RequeueDirtyWindows(dirtyWindows);
    g_wm.lifecycle.retryAfterPlatformRecovery = true;
    RuntimeLifecycle::RequestMaintenance(false);
    Wh_Log(L"Lifecycle reconcile deferred: current virtual desktop unavailable");
    return;
  }
  Diagnostics::g_runtime.counters.lifecycleDirtyWindowsProcessed += dirtyWindows.size();

  // A switch the native notification already observed is not seen again here.
  // Leases created on the old desktop are dropped before ownership repair and
  // incoming-workspace work.
  const bool missedDesktopSwitch = ObserveCurrentDesktop(currentDesktop, false);
  if (missedDesktopSwitch) RecordMissedDesktopSwitch(currentDesktop);

  // 2. Repair ownership, liveness/exclusions and participation globally before
  // doing current-desktop discovery.
  std::vector<DesktopMonitorKey> globallyChanged;
  ReconcileSettledKnownWindows(dirtyWindows, missedDesktopSwitch, &globallyChanged);

  // 3. Snapshot the monitors involved (one top-level enumeration for all).
  std::vector<HMONITOR> monitors =
      CollectMonitorsForPass(currentDesktop, missedDesktopSwitch, dirtyWindows, &globallyChanged);
  RouteNewWindows(monitors);
  const std::vector<std::vector<HWND>> snapshots =
      Platform::Windows::CollectTileWindowsForMonitors(monitors, currentDesktop);
  const std::vector<std::vector<HWND>> suspendedSnapshots =
      CollectDirtySuspendedWindowsForMonitors(dirtyWindows, monitors, currentDesktop);

  // The snapshots are only valid while the desktop has not changed. On a change,
  // retain dirty suspended admissions and already-committed ownership changes.
  auto snapshotStillCurrent = [&] {
    if (ValidateSnapshotDesktop(currentDesktop)) return true;
    RequeueDirtyWindows(dirtyWindows);
    for (const auto& key : globallyChanged) AddPendingWorkspaceArrange(key.desktopId, key.ResolveMonitor());
    return false;
  };
  if (!snapshotStillCurrent()) return;

  // 4. Discover, arrange, and give slow new windows one more look.
  // A now-active window's queued rule can change its first restored frame.
  RunPendingRuleEvents();
  if (!snapshotStillCurrent()) return;
  const std::vector<DesktopMonitorKey> arrangedKeys = DiscoverAndArrangeMonitors(
      currentDesktop, monitors, snapshots, suspendedSnapshots, &globallyChanged);
  ScheduleDiscoveryRetries(dirtyWindows);
  for (const auto& key : globallyChanged) {
    if (std::none_of(arrangedKeys.begin(), arrangedKeys.end(),
                     [&](const DesktopMonitorKey& arranged) { return arranged == key; })) {
      Placement::ArrangeWorkspace(key);
    }
  }

  // 5. Discovery/placement can itself take time. Do not consume pending work for
  // a pass overtaken by another switch.
  if (!snapshotStillCurrent()) return;
  std::erase_if(g_wm.lifecycle.pendingArranges, [&](const PendingWorkspaceArrange& pending) {
    return IsEqualGUID(pending.desktopId, currentDesktop);
  });

  g_wm.lifecycle.retryAfterPlatformRecovery = false;
  if (g_wm.desktop.pendingSwitchToasts) {
    g_wm.desktop.pendingSwitchToasts = false;
    TrayUi::ShowDesktopSwitchToasts(currentDesktop);
  }
  ProcessWindowOverflow();
  FollowInitiallyPlacedWindow();
  RunDiscoveredWindowRules();
  KeepPinnedWindowsOnTopAfterSettledPass(dirtyWindows);
  WindowBorders::RefreshAfterSettledPass(dirtyWindows);
  // Ordinary lifecycle work updates the icon/tooltip for the monitor the tray is
  // already representing. Only a foreground event or explicit workspace command
  // retargets that single shell icon to another monitor.
  TrayUi::RefreshDisplayedMonitor();
}
static void ReconcileManagedWindowStateNow(
    HWND hwnd, ReconcileScope scope = ReconcileScope::Participation) {
  std::vector<DesktopMonitorKey> changedKeys;
  ReconcileKnownWindows(scope, &changedKeys, hwnd);
  if (!changedKeys.empty() && g_wm.ruleRuns.pendingEvents.contains(hwnd)) RunPendingRuleEvents(hwnd);
  for (const auto& key : changedKeys) Placement::ArrangeWorkspace(key);
}

// True when Exclude or Always Float now decide differently for the managed
// window `hwnd` than its records say. Checked without copying a workspace, so
// a title that keeps changing costs only rule matching.
static bool TitleChangeAffectsProperties(HWND hwnd) {
  if (Platform::Windows::IsWindowExcludedByRules(hwnd)) return true;
  const bool alwaysFloat = Platform::Windows::ShouldWindowAlwaysFloat(hwnd);
  return !g_workspaces
              .OwnersWhereRecord(hwnd,
                                 [&](const WindowRecord& record) {
                                   return record.alwaysFloating != alwaysFloat ||
                                          (alwaysFloat && record.state != ManageState::Floating);
                                 })
              .empty();
}

// Records whether the unmanaged window `hwnd` could be managed after a title
// change. True the first time it can, and whenever it can after it couldn't:
// only then is discovery worth running again.
static bool BecameManageableAfterTitleChange(HWND hwnd, bool manageable) {
  const auto [entry, first] = g_wm.ruleRuns.titleManageable.try_emplace(hwnd, manageable);
  const bool became = manageable && (first || !entry->second);
  entry->second = manageable;
  return became;
}

// A title change can make a window match a rule or stop matching one. A managed
// window is reconciled first if that changes Exclude or Always Float, so its
// title-change actions see the window as those properties left it; an excluded
// one runs none. Keep on Top is checked either way. An unmanaged window is
// discovered again the first time, and when it could be managed but couldn't
// before (its title stopped matching an Exclude rule, say); its title-change
// actions run once it is admitted (RunDiscoveredCommandsOnce).
static void HandleWindowTitleChange(HWND hwnd) {
  if (!IsWindow(hwnd)) return;
  if (Platform::Windows::IsWindowTrackedInAnyState(hwnd)) {
    g_wm.ruleRuns.titleManageable.erase(hwnd);
    if (TitleChangeAffectsProperties(hwnd)) ReconcileManagedWindowStateNow(hwnd);
    if (Platform::Windows::IsWindowTrackedInAnyState(hwnd)) RunWindowRules(hwnd, kRuleOnTitleChange);
    ApplyKeepOnTop(hwnd);
    return;
  }
  if (!RuntimeLifecycle::IsAutomaticMode() || !IsWindowVisible(hwnd) || Platform::Windows::IsWindowCloaked(hwnd)) {
    return;
  }
  if (BecameManageableAfterTitleChange(hwnd, Platform::Windows::WindowCanBeManaged(hwnd))) {
    ScheduleLifecycleReconcile(hwnd);
  }
}

// Ends a title-change cooldown: handles the windows whose title changed during
// it, and starts another cooldown if there were any.
static void ProcessTitleChangeTimer() {
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.titleChanges);
  std::vector<HWND> windows;
  windows.swap(g_wm.lifecycle.titleChanges);
  if (windows.empty()) return;
  for (HWND hwnd : windows) HandleWindowTitleChange(hwnd);
  g_wm.timers.titleChanges = SetTimer(nullptr, 0, g_settings.reconcileDelayMs, nullptr);
}

// Handles a title change at once, then batches the ones that follow for
// ReconcileDelayMs, so rules see a single change without delay while a title
// that keeps changing (a terminal's progress) is handled once per delay.
static void QueueWindowTitleChange(HWND hwnd) {
  if (g_wm.timers.titleChanges) {
    std::vector<HWND>& windows = g_wm.lifecycle.titleChanges;
    if (std::find(windows.begin(), windows.end(), hwnd) == windows.end()) windows.push_back(hwnd);
    return;
  }
  HandleWindowTitleChange(hwnd);
  g_wm.timers.titleChanges = SetTimer(nullptr, 0, g_settings.reconcileDelayMs, nullptr);
}

// Records an app resize once a floating window or pin is free to size itself.
static void RecordUnheldAppResize(HWND hwnd) {
  const auto owners = g_workspaces.OwnersOf(hwnd);
  RECT current{};
  if (owners.empty() || Platform::Windows::IsSuspendedOrCloaked(hwnd) || Platform::Windows::GhostWindowOf(hwnd) ||
      !Platform::Windows::GetWindowFrameRect(hwnd, &current)) {
    return;
  }
  g_workspaces.UpdateEach(owners, [&](const DesktopMonitorKey&, Workspace& workspace) {
    const WindowRecord* record = workspace.Find(hwnd);
    if (record->pendingFloatingPlacement || (!record->pinned && !Placement::IsFloatingPlacementMember(workspace, *record)) ||
        !Placement::ConformanceWindowMatchesRecordIdentity(hwnd, *record)) return false;
    if (!IsRectEmpty(&record->lastObservedRect)) {
      return workspace.AcceptSizeChange(hwnd, record->lastObservedRect, current, Model::SizeOrigin::App);
    }
    if (record->appFrame) {
      return workspace.AcceptSizeChange(hwnd, record->appFrame->frame, current, Model::SizeOrigin::App);
    }
    workspace.ObserveAppFrame(hwnd, {current, GetDpiForWindow(hwnd)});
    return true;
  });
}

// Converts queued lifecycle events into model actions: destruction is authoritative,
// state changes get immediate and settled reconciliation, while visibility and
// cloak events remain dirty signals until shell state stabilizes.
static void ProcessWindowLifecycleEvent(DWORD event, HWND hwnd) {
  ++Diagnostics::g_runtime.counters.lifecycleEventsProcessed;
  switch (event) {
    case EVENT_OBJECT_DESTROY:
      ++Diagnostics::g_runtime.counters.lifecycleDestroy;
      break;
    case EVENT_SYSTEM_MINIMIZESTART:
      ++Diagnostics::g_runtime.counters.lifecycleMinimizeStart;
      break;
    case EVENT_SYSTEM_MINIMIZEEND:
      ++Diagnostics::g_runtime.counters.lifecycleMinimizeEnd;
      break;
    case EVENT_OBJECT_STATECHANGE:
      ++Diagnostics::g_runtime.counters.lifecycleStateChange;
      break;
    case EVENT_OBJECT_LOCATIONCHANGE:
      ++Diagnostics::g_runtime.counters.lifecycleLocationChange;
      break;
    case EVENT_OBJECT_HIDE:
      ++Diagnostics::g_runtime.counters.lifecycleHide;
      break;
    case EVENT_OBJECT_SHOW:
      ++Diagnostics::g_runtime.counters.lifecycleShow;
      break;
    case EVENT_OBJECT_CLOAKED:
      ++Diagnostics::g_runtime.counters.lifecycleCloaked;
      break;
    case EVENT_OBJECT_UNCLOAKED:
      ++Diagnostics::g_runtime.counters.lifecycleUncloaked;
      break;
    case EVENT_OBJECT_NAMECHANGE:
      ++Diagnostics::g_runtime.counters.lifecycleTitleChange;
      break;
  }

  switch (event) {
    case EVENT_OBJECT_DESTROY:
      ForgetManagedWindow(hwnd);
      break;

    case EVENT_OBJECT_NAMECHANGE:
      QueueWindowTitleChange(hwnd);
      break;

    case EVENT_SYSTEM_MINIMIZESTART:
      if (RuntimeLifecycle::IsManualMode()) {
        // Minimize is an explicit exit from an inert Manual group. Act on
        // the event itself so a very fast minimize/restore cannot outrun the
        // settled IsIconic() check and accidentally retain membership.
        ForgetManagedWindow(hwnd);
      } else {
        ReconcileManagedWindowStateNow(hwnd);
        ScheduleLifecycleReconcile(hwnd);
      }
      break;

    case EVENT_OBJECT_LOCATIONCHANGE:
      // Cross-monitor movement remains ownership migration, not conformance
      // drift, unless a lease holds the window: a move other than the user's
      // drag (which cancels the lease) is then the app's, which the lease puts
      // back, as on its own monitor. Otherwise a tiled HWND that leaves its
      // authoritative rectangle opens or reuses one bounded lease; expected
      // SetWindowPos echoes are consumed there.
      // A native drag remains authoritative until MOVESIZEEND reconciles monitor
      // ownership for this HWND. Never probe or migrate underneath the user.
      if (Gestures::IsMoveSizeGestureInProgress(hwnd)) break;
      if ((!Platform::WindowEvents::HasTrackedMonitorOwnershipMismatch(hwnd) ||
           Placement::HasActiveConformanceLease(hwnd)) &&
          Placement::HandleTiledWindowLocationChange(hwnd)) {
        break;
      }

      RecordUnheldAppResize(hwnd);

      // Non-tiled/state transitions and monitor migration retain ordinary
      // participation/ownership reconciliation.
      ReconcileManagedWindowStateNow(
          hwnd, ReconcileScope::Participation | ReconcileScope::Monitor);
      ScheduleLifecycleReconcile(hwnd);
      break;

    case EVENT_SYSTEM_MINIMIZEEND:
    case EVENT_OBJECT_STATECHANGE:
      // These are prompts to query actual physical state. In Automatic mode,
      // minimize/maximize/fullscreen transitions preserve membership through a
      // saved slot. Run immediately and after settle.
      ReconcileManagedWindowStateNow(hwnd);
      // Ghost creation, size changes and recovery can change tile geometry
      // without changing participation.
      if (event == EVENT_OBJECT_STATECHANGE && Platform::Windows::IsWindowTrackedInAnyState(hwnd)) {
        const auto owner = Placement::LoadConformanceWorkspace(hwnd);
        const WindowRecord* record = owner ? owner->workspace.Find(hwnd) : nullptr;
        if (record && owner->workspace.IsTiled(hwnd) &&
            owner->workspace.Layout() != TileLayout::Floating) {
          const SIZE size = Platform::Windows::GetRestoredGhostSize(hwnd);
          if (!Gestures::IsMoveSizeGestureInProgress(hwnd) &&
              (size.cx != record->ghostSize.cx || size.cy != record->ghostSize.cy ||
               (!size.cx && record->lastPlacementResult == PlacementResult::Unresponsive &&
                !IsHungAppWindow(hwnd)))) {
            Placement::ArrangeWorkspace(owner->key);
          }
        }
      }
      ScheduleLifecycleReconcile(hwnd);
      break;

    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_CLOAKED:
    case EVENT_OBJECT_UNCLOAKED:
      // These are dirty signals, not ownership decisions. The settled lifecycle
      // pass re-queries physical state and may repair this tracked HWND's VD.
      ScheduleLifecycleReconcile(hwnd);
      break;
  }
}

}  // namespace Reconcile

