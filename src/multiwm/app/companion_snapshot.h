// Publishes the read-only snapshot that the MultiWM Companion mod reads before a
// new window is first shown (layout in shared/companion_snapshot.h).
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.
//
// One-way by design: MultiWM writes and the companion reads. MultiWM also reads the
// app frame the companion leaves on a window (AppFrame), but needs none. If the section cannot be created, MultiWM runs
// exactly as without it.

namespace CompanionSnapshot {

// One window's invisible resize borders, measured while it was tiled and restored.
// They are valid only while the window's own DPI and frame styles are unchanged:
// both decide the system-drawn borders.
struct MeasuredFrameMargins {
  DWORD processId = 0;  // Guards against a reused HWND value.
  RECT margins{};       // GetWindowRect minus the DWM frame, per side, physical pixels.
  UINT dpi = 0;         // Monitor DPI at measurement; published for the companion's check.
  UINT windowDpi = 0;   // GetDpiForWindow at measurement.
  LONG_PTR style = 0;   // GWL_STYLE and GWL_EXSTYLE at measurement.
  LONG_PTR exStyle = 0;
};

// Saved restored borders survive show-state, enabled-state and stacking changes, and
// layering, which the animations use for a moment as a Store app opens.
// Keep checking all other style bits and DPI conservatively. Cheap user-mode
// reads; no message is sent to the window.
static bool FrameInputsUnchanged(HWND hwnd, const MeasuredFrameMargins& measured) {
  constexpr LONG_PTR transientStyle = WS_VISIBLE | WS_MINIMIZE | WS_MAXIMIZE | WS_DISABLED;
  constexpr LONG_PTR transientExStyle = WS_EX_TOPMOST | WS_EX_LAYERED;
  return GetDpiForWindow(hwnd) == measured.windowDpi &&
         ((GetWindowLongPtrW(hwnd, GWL_STYLE) ^ measured.style) & ~transientStyle) == 0 &&
         ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) ^ measured.exStyle) & ~transientExStyle) == 0;
}

struct Publisher {
  HANDLE section = nullptr;
  HANDLE aliveEvent = nullptr;
  CompanionAbi::SnapshotSection* view = nullptr;
  // The next body is built here, compared with the published one, and copied in
  // only when it differs.
  std::unique_ptr<CompanionAbi::SnapshotBody> staging;
  uint64_t generation = 0;

  // Inputs of the last build; a change triggers a rebuild. Model changes all go
  // through WorkspaceRepository::Save (revision). Work-area, DPI and monitor
  // changes don't, so the tray window's display notifications set
  // `displayChanged`. Settings reloads restart the WM thread, which clears
  // `published` through PublishStopped.
  bool published = false;
  uint64_t repositoryRevision = 0;
  uint64_t leaseRevision = 0;  // Placement::PendingProofs::LeaseRevision
  std::vector<HWND> masterOnRestore;
  std::unordered_map<HWND, uint8_t> pendingRuleEvents;
  ManagementMode mode = ManagementMode::Manual;
  GUID desktop{};
  bool displayChanged = false;
  // A suspended window moved or resized: its floating restore frame can depend on
  // its frame and the app's frame the companion published, which aren't the model.
  bool suspendedFrameChanged = false;
  bool overflowRoutes = false;  // AutomaticOverflowRoutes: settings, hook health and monitor count.

  // Borders of tracked windows, kept while MultiWM knows them, so a window that
  // is minimized or maximized now still has the values from its restored state.
  std::unordered_map<HWND, MeasuredFrameMargins> frameMargins;
};

// Process-wide: the section outlives WM-thread restarts on settings reload.
static Publisher g_publisher;

// --- Building one body ---------------------------------------------------------

// Measures the resize borders of the workspace's tiled windows that are restored
// and visible. The companion needs them to restore a window into its slot
// exactly. Nothing a minimized or maximized window reports matches them.
// Measured at 192 DPI on a captioned window with 11 px borders: 0 px at the
// bottom while minimized, 13 px on every side while maximized, and 13 px from
// SM_CXSIZEFRAME + SM_CXPADDEDBORDER. Errors of that size fall inside
// kPlacementTolerancePx, so MultiWM would never correct them.
//
// A window is measured again when its own DPI or frame styles change, not only
// when the monitor's DPI does: after a move to another monitor, the window's DPI
// (and with it the borders) changes only when the app handles WM_DPICHANGED.
// A measurement taken while DPI or any style/state bit changed is discarded.
// Three cheap reads per cached window per rebuild; two native queries per new
// measurement. Floating windows are measured too: MultiWM publishes where it
// places one that waits for a floating placement.
static void RememberFrameMargins(const Workspace& workspace, UINT dpi) {
  std::vector<HWND> windows = workspace.TiledWindows();
  for (const auto& member : workspace.Records()) {
    if (!member.second.pinned && member.second.state == ManageState::Floating) windows.push_back(member.first);
  }
  for (HWND hwnd : windows) {
    const WindowRecord* record = workspace.Find(hwnd);
    if (!record) continue;
    const auto cached = g_publisher.frameMargins.find(hwnd);
    if (cached != g_publisher.frameMargins.end() && cached->second.processId == record->pid &&
        cached->second.dpi == dpi && FrameInputsUnchanged(hwnd, cached->second)) {
      continue;
    }
    MeasuredFrameMargins measured;
    measured.processId = record->pid;
    measured.dpi = dpi;
    measured.windowDpi = GetDpiForWindow(hwnd);
    measured.style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    measured.exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    RECT windowRect{};
    RECT frame{};
    if (!measured.windowDpi || !IsWindowVisible(hwnd) || IsIconic(hwnd) || IsZoomed(hwnd) ||
        !GetWindowRect(hwnd, &windowRect) ||
        FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) ||
        frame.right <= frame.left || frame.bottom <= frame.top ||
        // Unlike reusing restored borders, taking a fresh measurement requires
        // the window to stay in the same visible, restored state throughout.
        GetDpiForWindow(hwnd) != measured.windowDpi ||
        GetWindowLongPtrW(hwnd, GWL_STYLE) != measured.style ||
        GetWindowLongPtrW(hwnd, GWL_EXSTYLE) != measured.exStyle) {
      // Unmeasurable now (or changing under us): drop a stale entry rather than
      // keep borders that no longer belong to this window.
      if (cached != g_publisher.frameMargins.end()) g_publisher.frameMargins.erase(cached);
      continue;
    }
    measured.margins = SharedGeometry::FrameMargins(windowRect, frame);
    const RECT& margins = measured.margins;
    if (margins.left < 0 || margins.top < 0 || margins.right < 0 || margins.bottom < 0) {
      if (cached != g_publisher.frameMargins.end()) g_publisher.frameMargins.erase(cached);
      continue;
    }
    g_publisher.frameMargins[hwnd] = measured;
  }
}

static bool RestoreHintWaitsForRules(HWND hwnd) {
  return g_wm.ruleRuns.pendingEvents.contains(hwnd) ||
         std::ranges::find(g_wm.ruleRuns.masterOnRestore, hwnd) != g_wm.ruleRuns.masterOnRestore.end();
}

// Ownership and treatment survive hiding and migration. Border measurements are
// shared by restore and arrival hints, including owners on inactive desktops.
static CompanionAbi::TrackedWindowHint MakeTrackedWindowHint(
    const WindowRecord& record, const GUID& desktop, const RECT& monitorRect) {
  CompanionAbi::TrackedWindowHint hint{};
  hint.hwnd = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(record.hwnd));
  hint.processId = record.pid;
  hint.restorePendingRules = RestoreHintWaitsForRules(record.hwnd);
  Placement::ConformanceLease lease;
  if (Placement::ReadConformanceLease(record.hwnd, &lease) == Placement::ConformanceLeaseReadResult::Active) {
    hint.leaseUntilTick = lease.expiresAtTickMs;
    hint.holdAppSize = lease.followAppSize;
    hint.leaseFrame = lease.expectedRect;
  }
  using CompanionAbi::WindowTreatment;
  if (record.pinned) {
    hint.treatment = WindowTreatment::Floating;
    return hint;
  }
  hint.desktopId = desktop;
  hint.monitorRect = monitorRect;
  if (record.state == ManageState::Tiled || record.state == ManageState::Suspended) {
    hint.treatment = WindowTreatment::Tiled;
  } else if (record.state == ManageState::Floating) hint.treatment = WindowTreatment::Floating;
  const auto measured = g_publisher.frameMargins.find(record.hwnd);
  if (measured != g_publisher.frameMargins.end() && measured->second.processId == record.pid &&
      FrameInputsUnchanged(record.hwnd, measured->second)) {
    hint.frameMargins = measured->second.margins;
    hint.marginsDpi = measured->second.dpi;
  }
  return hint;
}

static uint32_t HintHwnd(HWND hwnd) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd)); }

// Writes a floating placement MultiWM planned (Placement::PredictFloatingTarget)
// as a RestoreWindowHint frame. Returns 1 when there is one, for the entry's
// has-frame field.
static uint32_t SetFloatingFrame(const std::optional<Placement::FloatingTarget>& target, RECT* frame,
                                 CompanionAbi::RestoreFrameKind* kind) {
  if (!target) return 0;
  *frame = target->frame;
  *kind = target->moveOnly ? CompanionAbi::RestoreFrameKind::FloatingAppSize
                           : CompanionAbi::RestoreFrameKind::Floating;
  return 1;
}

// Where `hwnd`, a suspended member of `workspace` in the Floating layout, is
// placed when it is restored: Restore on a copy queues its remembered frame,
// unless it already waits for another placement.
static std::optional<Placement::FloatingTarget> PredictFloatingRestore(
    const Workspace& workspace, HWND hwnd, HMONITOR monitor, const Platform::Monitors::WorkspaceMetrics& metrics) {
  Workspace trial = workspace;
  if (!trial.Restore(hwnd)) return std::nullopt;
  const WindowRecord* record = trial.Find(hwnd);
  if (!record || !record->pendingFloatingPlacement) return std::nullopt;
  const Placement::FloatingPlacementHint hint = *record->pendingFloatingPlacement;
  return Placement::PredictFloatingTarget(trial, hwnd, hint, monitor, metrics);
}

// Where `hwnd`, a suspended member of `workspace`, goes if an Always Float rule
// matches it by the time it is restored: MultiWM floats it then, before it
// would restore it (Reconcile::ReconcileKnownWindow), and centres it unless it
// keeps its frame (Reconcile::AlwaysFloatNeedsFloatingFrame).
static std::optional<Placement::FloatingTarget> PredictAlwaysFloatTarget(
    const Workspace& workspace, HWND hwnd, HMONITOR monitor, const Platform::Monitors::WorkspaceMetrics& metrics) {
  Workspace trial = workspace;
  const WindowRecord* record = trial.Find(hwnd);
  const Placement::FloatingPlacementHint hint{Placement::FloatingPlacementIntent::RuleFloatedCenter};
  if (!record || !Reconcile::AlwaysFloatNeedsFloatingFrame(trial, *record) || !trial.EnforceAlwaysFloating(hwnd) ||
      !trial.AwaitFloatingPlacement(hwnd, hint)) {
    return std::nullopt;
  }
  return Placement::PredictFloatingTarget(trial, hwnd, hint, monitor, metrics);
}

// The tile of a new window that a Make master rule promotes. Its Discovered
// actions run before its first arrangement, so it is placed once: admission,
// then the rule's promotion (Reconcile::PromoteRuleWindow), planned. The
// admission tile when the promotion changes nothing. No value when admission
// gives no tile or the promoted plan fails.
static std::optional<RECT> PredictMasterFrame(
    const Workspace& workspace, const Platform::Monitors::WorkspaceMetrics& metrics, HMONITOR monitor,
    bool insertAfterFocused, const Placement::AdmissionPrediction& admission) {
  if (!admission.tiledFrame) return std::nullopt;
  Workspace trial = workspace;
  if (!Placement::AdmitPredictedWindow(trial, insertAfterFocused)) return std::nullopt;
  if (!Reconcile::PromoteRuleWindow(trial, Placement::kPredictedWindow, monitor)) return admission.tiledFrame;
  std::vector<RECT> rects;
  if (Layout::PlanOrTurnNewBspSplit(trial, metrics.workArea, metrics.gap, &rects) != Layout::LayoutPlanStatus::Success) {
    return std::nullopt;
  }
  const size_t index = trial.TiledIndex(Placement::kPredictedWindow);
  if (index >= rects.size()) return std::nullopt;
  return rects[index];
}

static bool AnyRuleTreats(WindowRuleTreatment treatment) {
  return std::ranges::any_of(g_settings.windowRules,
                             [&](const WindowRule& rule) { return rule.treatment == treatment; });
}

// The rule outcomes a floating plan for `hwnd` reads from its title
// (Placement::PlanFloatingTarget: its Floating Size rule, and RulesPreserveAppSize),
// for the companion to match again at the show.
static void SetRuleOutcomes(HWND hwnd, CompanionAbi::RestoreWindowHint* entry) {
  SharedRules::LazyWindowFacts facts(hwnd, Platform::Windows::GetWindowProcessName);
  entry->sizeRule = CompanionAbi::RuleOrdinal(
      g_settings.windowRules,
      Platform::Windows::FindMatchingWindowRule(facts, WindowRuleTreatment::FloatingPlacementOverride));
  entry->startsFloating = Platform::Windows::ShouldWindowStartFloating(facts, nullptr) ? 1 : 0;
}

// Adds one exact frame per window MultiWM will place when it shows or is
// restored on `workspace`, published as `workspaceIndex`: a dry run of that
// placement. Each suspended member's restore, and each floating window's
// waiting placement. About a microsecond per window per rebuild. Records are
// visited in HWND order so equal models publish equal bytes.
static void AppendRestoreHints(const Workspace& workspace, uint32_t workspaceIndex, HMONITOR monitor,
                               const Platform::Monitors::WorkspaceMetrics& metrics, bool alwaysFloatRules,
                               CompanionAbi::SnapshotBody* body) {
  const bool floatingLayout = workspace.Layout() == TileLayout::Floating;
  std::vector<const WindowRecord*> placed;
  for (const auto& member : workspace.Records()) {
    const WindowRecord& record = member.second;
    if (!record.pinned && (record.state == ManageState::Suspended ||
                           (record.state == ManageState::Floating && record.pendingFloatingPlacement))) {
      placed.push_back(&record);
    }
  }
  std::sort(placed.begin(), placed.end(), [](const auto* left, const auto* right) {
    return reinterpret_cast<uintptr_t>(left->hwnd) < reinterpret_cast<uintptr_t>(right->hwnd);
  });
  for (const WindowRecord* record : placed) {
    if (body->restoreWindowCount == CompanionAbi::kMaxRestoreWindows) break;
    CompanionAbi::RestoreWindowHint entry{HintHwnd(record->hwnd), record->pid, workspaceIndex};
    if (!RestoreHintWaitsForRules(record->hwnd)) {
      // A window that can't resize keeps the size it has when shown, which
      // isn't known here: MultiWM places it.
      const bool floats = record->canResize;
      if (record->state == ManageState::Floating) {
        if (floats) {
          Workspace trial = workspace;
          entry.hasFrame = SetFloatingFrame(
              Placement::PredictFloatingTarget(trial, record->hwnd, *record->pendingFloatingPlacement, monitor,
                                               metrics),
              &entry.frame, &entry.frameKind);
        }
      } else if (floatingLayout) {
        if (floats) {
          entry.hasFrame = SetFloatingFrame(PredictFloatingRestore(workspace, record->hwnd, monitor, metrics),
                                            &entry.frame, &entry.frameKind);
        }
      } else if (const auto frame = Placement::PredictRestoredFrame(workspace, record->hwnd, metrics)) {
        entry.frame = *frame;
        entry.hasFrame = 1;
      }
      if (floats && alwaysFloatRules && record->state == ManageState::Suspended) {
        entry.hasAlwaysFloatFrame =
            SetFloatingFrame(PredictAlwaysFloatTarget(workspace, record->hwnd, monitor, metrics),
                             &entry.alwaysFloatFrame, &entry.alwaysFloatKind);
      }
      if ((entry.hasFrame && entry.frameKind != CompanionAbi::RestoreFrameKind::Tile) || entry.hasAlwaysFloatFrame) {
        SetRuleOutcomes(record->hwnd, &entry);
      }
    }
    body->restoreWindows[body->restoreWindowCount++] = entry;
  }
}

// Adds one entry per current monitor, for its workspace on `desktop`. One nothing
// has created yet is published as its first window will create it, but isn't
// created here. Its layout can depend on the desktop's name and number: renaming
// or reordering desktops doesn't publish again, so until the next rebuild that
// first window can open in the old layout's place, and MultiWM then moves it.
// Paused workspaces use the same placement hints as the Floating layout.
static void AppendWorkspaceHints(const GUID& desktop, CompanionAbi::SnapshotBody* body) {
  std::vector<HMONITOR> monitors;
  Reconcile::EnumerateCurrentMonitors(monitors);
  // Where Automatic discovery puts a new window (Reconcile::InsertsAfterFocusedWindow).
  const bool insertAfterFocused = Reconcile::InsertsAfterFocusedWindow(true);
  // Plans only a rule can call for are skipped when no rule does.
  const bool makeMasterRules = AnyRuleTreats(WindowRuleTreatment::MakeMaster);
  const bool alwaysFloatRules = AnyRuleTreats(WindowRuleTreatment::AlwaysFloating);

  for (HMONITOR monitor : monitors) {
    if (body->workspaceCount == CompanionAbi::kMaxWorkspaces) break;
    DesktopMonitorKey key{};
    Workspace workspace;
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    Platform::Monitors::WorkspaceMetrics metrics;
    if (!DesktopMonitorKey::FromHMonitor(desktop, monitor, &key) ||
        !GetMonitorInfoW(monitor, &monitorInfo) || !Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) {
      continue;
    }
    if (!g_workspaces.Load(key, &workspace)) workspace = Reconcile::UnusedWorkspace(key);

    // Same count as enforcement, so a hint is never given for a window that
    // the limit will release. Free when no limit is configured.
    const bool limitReached = Placement::WouldExceedAutomaticWindowLimit(key, workspace, monitor);
    const Placement::AdmissionPrediction prediction =
        Placement::PredictAutomaticAdmission(workspace, metrics, limitReached, insertAfterFocused);
    RememberFrameMargins(workspace, metrics.dpi);

    const uint32_t workspaceIndex = body->workspaceCount++;
    // The tiles a BSP arrival tries, so the companion can pick the one that
    // fits the window's own minimum. None past the limit: the window floats.
    body->bspArrivals[workspaceIndex] = limitReached
        ? CompanionAbi::BspArrivalTiles{}
        : Placement::PredictBspArrivalTiles(workspace, metrics, insertAfterFocused);
    if (workspace.Layout() == TileLayout::Bsp) body->bspWorkspaces |= static_cast<uint16_t>(1u << workspaceIndex);
    CompanionAbi::WorkspaceHint& hint = body->workspaces[workspaceIndex];
    hint.monitorRect = monitorInfo.rcMonitor;
    hint.workArea = metrics.workArea;
    hint.dpi = metrics.dpi;
    hint.floatingLayout = workspace.Layout() == TileLayout::Floating ? 1 : 0;
    if (prediction.tiledFrame) {
      hint.tiledFrame = *prediction.tiledFrame;
      hint.hasTiledFrame = 1;
    }
    if (prediction.floatingFrame) {
      hint.floatingFrame = *prediction.floatingFrame;
      hint.hasFloatingFrame = 1;
    }
    hint.newWindowFloats = prediction.newWindowFloats ? 1 : 0;
    if (makeMasterRules) {
      if (const auto master = PredictMasterFrame(workspace, metrics, monitor, insertAfterFocused, prediction)) {
        hint.masterFrame = *master;
        hint.hasMasterFrame = 1;
      }
    }
    AppendRestoreHints(workspace, workspaceIndex, monitor, metrics, alwaysFloatRules, body);
  }
}

// Adds the restores of windows on desktops other than `desktop`, with the
// workspaces they return to, in the entries the current desktop left. Windows
// restores a minimized window on its own desktop before it switches there, so
// nothing published after the switch would be in time. Restores only: a new or
// arriving window comes to the current desktop.
static void AppendInactiveRestoreHints(const GUID& desktop, CompanionAbi::SnapshotBody* body) {
  const auto workspaces = g_workspaces.Snapshot();
  std::vector<const std::pair<DesktopMonitorKey, Workspace>*> inactive;
  for (const auto& entry : workspaces) {
    if (!IsEqualGUID(entry.first.desktopId, desktop)) inactive.push_back(&entry);
  }
  // A stable order, so equal models publish equal bytes.
  std::sort(inactive.begin(), inactive.end(), [](const auto* left, const auto* right) {
    const int order = std::memcmp(&left->first.desktopId, &right->first.desktopId, sizeof(GUID));
    return order ? order < 0 : left->first.monitor.deviceId < right->first.monitor.deviceId;
  });
  const bool alwaysFloatRules = AnyRuleTreats(WindowRuleTreatment::AlwaysFloating);
  for (const auto* entry : inactive) {
    if (body->inactiveWorkspaceCount == CompanionAbi::kMaxInactiveWorkspaces) break;
    const Workspace& workspace = entry->second;
    const HMONITOR monitor = entry->first.ResolveMonitor();
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    Platform::Monitors::WorkspaceMetrics metrics;
    if (!monitor || !GetMonitorInfoW(monitor, &monitorInfo) ||
        !Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) {
      continue;
    }
    const uint32_t published = body->restoreWindowCount;
    AppendRestoreHints(workspace, CompanionAbi::kMaxWorkspaces + body->inactiveWorkspaceCount, monitor, metrics,
                       alwaysFloatRules, body);
    if (body->restoreWindowCount == published) continue;
    CompanionAbi::InactiveWorkspaceHint& hint = body->inactiveWorkspaces[body->inactiveWorkspaceCount++];
    hint.desktopId = entry->first.desktopId;
    hint.monitorRect = monitorInfo.rcMonitor;
    hint.workArea = metrics.workArea;
    hint.dpi = metrics.dpi;
    hint.floatingLayout = workspace.Layout() == TileLayout::Floating ? 1 : 0;
    hint.bspLayout = workspace.Layout() == TileLayout::Bsp ? 1 : 0;
  }
}

// Adds what a tiled window of a `layout` workspace needs to be placed as it
// arrives on a Floating-layout workspace (TrackedWindowHint::floatingFrame):
// its own data, as for a tiled arrival, never a plan.
static void SetFloatingArrival(const WindowRecord& record, TileLayout layout, CompanionAbi::TrackedWindowHint* hint) {
  if (hint->treatment != CompanionAbi::WindowTreatment::Tiled) return;
  hint->floatingArrival = Reconcile::ArrivalNeedsFloatingFrame(layout, record) ? 1 : 0;
  hint->canResize = record.canResize ? 1 : 0;
  hint->hasAppFrame = record.appFrame ? 1 : 0;
  if (record.floatingFrame) {
    hint->floatingFrame = record.floatingFrame->rect;
    hint->floatingDpi = record.floatingFrame->dpi;
  }
}

// Lists every known window's model ownership and treatment. This is metadata
// work only: no plan is run for it.
static void AppendTrackedWindows(CompanionAbi::SnapshotBody* body) {
  std::vector<CompanionAbi::TrackedWindowHint> values;
  for (const auto& [key, workspace] : g_workspaces.Snapshot()) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const HMONITOR monitor = key.ResolveMonitor();
    const RECT monitorRect = monitor && GetMonitorInfoW(monitor, &info) ? info.rcMonitor : RECT{};
    for (const auto& [hwnd, record] : workspace.Records()) {
      values.push_back(MakeTrackedWindowHint(record, key.desktopId, monitorRect));
      SetFloatingArrival(record, workspace.Layout(), &values.back());
    }
  }
  std::sort(values.begin(), values.end(), [](const auto& left, const auto& right) { return left.hwnd < right.hwnd; });
  if (values.size() > CompanionAbi::kMaxTrackedWindows) {
    values.resize(CompanionAbi::kMaxTrackedWindows);
  } else {
    body->flags |= CompanionAbi::kFlagTrackedComplete;
  }
  for (const auto& hint : values) body->trackedWindows[body->trackedCount++] = hint;
}

// Fills `*body` from current model state. Zeroes it first so unused entries
// compare equal between builds. Reads only; WM thread.
static void BuildBody(const GUID& desktop, CompanionAbi::SnapshotBody* body) {
  std::memset(body, 0, sizeof(*body));
  body->desktopId = desktop;
  body->flags = CompanionAbi::kFlagRunning;
  if (g_settings.borderColorsEnabled) body->flags |= CompanionAbi::kFlagBorderColors;
  body->holdMs = static_cast<uint16_t>(std::min<UINT>(g_settings.conformanceLeaseMs, UINT16_MAX));
  if (RuntimeLifecycle::IsAutomaticMode()) {
    body->flags |= CompanionAbi::kFlagAutomaticMode;
    if (!Placement::AutomaticOverflowRoutes()) body->flags |= CompanionAbi::kFlagOverflowCentersFloat;
  }

  AppendWorkspaceHints(desktop, body);
  AppendInactiveRestoreHints(desktop, body);
  AppendTrackedWindows(body);
  // Forget borders of windows MultiWM no longer knows; a reused HWND value is
  // also caught by the process check.
  std::erase_if(g_publisher.frameMargins,
                [](const auto& entry) { return !g_workspaces.IsTracked(entry.first); });

  bool rulesComplete = false;
  body->rulesBytes = CompanionAbi::SerializeRules(
      g_settings.windowRules, body->rules, CompanionAbi::kRulesCapacity, &rulesComplete);
  if (rulesComplete) body->flags |= CompanionAbi::kFlagRulesComplete;
}

static void WriteBody(const CompanionAbi::SnapshotBody& body) {
  CompanionAbi::BeginWrite(g_publisher.view);
  std::memcpy(&g_publisher.view->body, &body, sizeof(body));
  g_publisher.view->body.generation = ++g_publisher.generation;
  CompanionAbi::EndWrite(g_publisher.view);
}

// Keeps a summary of what was just written for the diagnostic report.
static void RecordPublishedState(const CompanionAbi::SnapshotBody& body) {
  auto& state = Diagnostics::g_runtime.companion;
  state.sectionOpen = g_publisher.view != nullptr;
  state.aliveEventOpen = g_publisher.aliveEvent != nullptr;
  state.published = g_publisher.published;
  state.generation = g_publisher.generation;
  state.flags = body.flags;
  state.trackedCount = body.trackedCount;
  state.restoreWindowCount = body.restoreWindowCount;
  state.rulesBytes = body.rulesBytes;
  state.measuredMarginWindows = g_publisher.frameMargins.size();
  const uint32_t count = std::min(body.workspaceCount, CompanionAbi::kMaxWorkspaces);
  state.workspaces.assign(body.workspaces, body.workspaces + count);
}

// --- Lifetime ----------------------------------------------------------------------

// An object that already exists (a reader kept it alive across a restart, or an
// older build created it) keeps the descriptor it was made with. Reapplies ours:
// its DACL, and an empty label list, which removes an older build's Low label.
// MultiWM owns the object, so its handle has WRITE_DAC and WRITE_OWNER.
static void ReapplyDescriptor(HANDLE handle, PSECURITY_DESCRIPTOR descriptor) {
  BOOL present = FALSE;
  BOOL defaulted = FALSE;
  PACL dacl = nullptr;
  ACL noLabel{};
  DWORD error = ERROR_SUCCESS;
  if (!GetSecurityDescriptorDacl(descriptor, &present, &dacl, &defaulted) ||
      !InitializeAcl(&noLabel, sizeof(noLabel), ACL_REVISION)) {
    error = GetLastError();
  } else {
    error = SetSecurityInfo(handle, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION | LABEL_SECURITY_INFORMATION,
                            nullptr, nullptr, dacl, &noLabel);
  }
  if (error != ERROR_SUCCESS) Wh_Log(L"Companion snapshot: couldn't reapply security: %lu", error);
}

static HANDLE CreateNamedObject(const wchar_t* sddl, const auto& create) {
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr)) {
    Wh_Log(L"Companion snapshot: security descriptor failed: %lu", GetLastError());
    return nullptr;
  }
  SECURITY_ATTRIBUTES attributes{sizeof(attributes), descriptor, FALSE};
  const HANDLE handle = create(&attributes);
  const DWORD error = GetLastError();
  if (handle && error == ERROR_ALREADY_EXISTS) ReapplyDescriptor(handle, descriptor);
  LocalFree(descriptor);
  SetLastError(error);
  return handle;
}

// True when `view` is a whole snapshot's worth of committed, writable memory. A
// section left by a different build with the same name could be smaller, and
// one created by another process could be reserved (SEC_RESERVE) rather than
// committed: writing the header there would crash this process.
static bool IsWritableSnapshotView(const void* view) {
  MEMORY_BASIC_INFORMATION region{};
  return view && VirtualQuery(view, &region, sizeof(region)) &&
         region.RegionSize >= sizeof(CompanionAbi::SnapshotSection) && region.State == MEM_COMMIT &&
         (region.Protect & PAGE_READWRITE) != 0;
}

// Creates (or, after a restart, reopens) the section and the liveness event and
// marks the snapshot as not running yet. Process start, before the WM thread.
// Returns false and leaves nothing open on failure; MultiWM works without it.
static bool Open() {
  if (g_publisher.view) return true;

  g_publisher.section = CreateNamedObject(CompanionAbi::kSectionSddl, [](SECURITY_ATTRIBUTES* attributes) {
    return CreateFileMappingW(INVALID_HANDLE_VALUE, attributes, PAGE_READWRITE, 0,
                              sizeof(CompanionAbi::SnapshotSection), CompanionAbi::kSectionName);
  });
  if (!g_publisher.section) {
    Wh_Log(L"Companion snapshot: CreateFileMapping failed: %lu", GetLastError());
    return false;
  }

  auto* view = static_cast<CompanionAbi::SnapshotSection*>(
      MapViewOfFile(g_publisher.section, FILE_MAP_WRITE, 0, 0, 0));
  if (!IsWritableSnapshotView(view)) {
    Wh_Log(L"Companion snapshot: unusable section (%lu)", GetLastError());
    if (view) UnmapViewOfFile(view);
    CloseHandle(g_publisher.section);
    g_publisher.section = nullptr;
    return false;
  }

  g_publisher.aliveEvent = CreateNamedObject(CompanionAbi::kAliveEventSddl, [](SECURITY_ATTRIBUTES* attributes) {
    return CreateEventW(attributes, TRUE, FALSE, CompanionAbi::kAliveEventName);
  });
  if (!g_publisher.aliveEvent) {
    Wh_Log(L"Companion snapshot: liveness event failed: %lu", GetLastError());
  }

  g_publisher.view = view;
  g_publisher.staging = std::make_unique<CompanionAbi::SnapshotBody>();
  CompanionAbi::BeginWrite(view);
  view->magic = CompanionAbi::kMagic;
  view->abiMajor = CompanionAbi::kAbiMajor;
  view->abiMinor = CompanionAbi::kAbiMinor;
  view->sectionSize = sizeof(CompanionAbi::SnapshotSection);
  view->writerPid = GetCurrentProcessId();
  std::memset(&view->body, 0, sizeof(view->body));
  CompanionAbi::EndWrite(view);
  Diagnostics::g_runtime.companion.sectionOpen = true;
  Diagnostics::g_runtime.companion.aliveEventOpen = g_publisher.aliveEvent != nullptr;
  return true;
}

// Tells readers the WM thread stopped (settings reload or shutdown), so they stop
// hinting from stale state. WM thread cleanup, or process shutdown.
static void PublishStopped() {
  if (!g_publisher.view) return;
  std::memset(g_publisher.staging.get(), 0, sizeof(CompanionAbi::SnapshotBody));
  WriteBody(*g_publisher.staging);
  g_publisher.published = false;
  RecordPublishedState(*g_publisher.staging);
}

// Process shutdown, after the WM thread has stopped.
static void Close() {
  if (!g_publisher.view) return;
  PublishStopped();
  UnmapViewOfFile(g_publisher.view);
  g_publisher.view = nullptr;
  CloseHandle(g_publisher.section);
  g_publisher.section = nullptr;
  if (g_publisher.aliveEvent) CloseHandle(g_publisher.aliveEvent);
  g_publisher.aliveEvent = nullptr;
  g_publisher.staging.reset();
  g_publisher.frameMargins.clear();
  Diagnostics::g_runtime.companion = {};
}

// --- Publishing ---------------------------------------------------------------------

// Monitors, work areas or DPI changed: rebuild at the next PublishIfChanged.
// Called from RuntimeLifecycle::NotifyDisplayTopologyChanged on the WM thread.
static void NotifyDisplayChanged() {
  g_publisher.displayChanged = true;
}

// A window MultiWM holds suspended changed its frame: rebuild at the next
// PublishIfChanged. Called from WindowEvents::OnWindowLocationChanged, a
// WinEvent callback, so a message wakes the loop for it.
static void NotifySuspendedFrameChanged() {
  if (std::exchange(g_publisher.suspendedFrameChanged, true)) return;
  if (const DWORD threadId = g_wm.threadId.load(std::memory_order_acquire)) {
    PostThreadMessageW(threadId, WM_APP_SUSPENDED_FRAME_CHANGED, 0, 0);
  }
}

// Rebuilds the snapshot when one of its inputs changed and writes it when the
// content differs from what is published. Event-driven; never polls.
// WM thread only, between messages: never from a callback that can run while
// another WM operation is waiting on a native call.
//
// Keeps the previous snapshot while the current desktop is not settled; a hint
// from it may be wrong for a moment, and MultiWM corrects such a window as usual.
static void PublishIfChanged() {
  RuntimeLifecycle::AssertWmThread(L"CompanionSnapshot::PublishIfChanged");
  if (!g_publisher.view || g_wm.desktop.state != ReconciledDesktopState::Settled) return;

  const uint64_t revision = g_workspaces.Revision();
  const uint64_t leaseRevision = Placement::g_pendingProofs.LeaseRevision();
  const ManagementMode mode = g_wm.managementMode;
  const GUID desktop = g_wm.desktop.reconciled;
  const bool overflowRoutes = Placement::AutomaticOverflowRoutes();
  const bool inputsChanged = !g_publisher.published || g_publisher.displayChanged ||
                             g_publisher.suspendedFrameChanged ||
                             revision != g_publisher.repositoryRevision ||
                             leaseRevision != g_publisher.leaseRevision || mode != g_publisher.mode ||
                             g_publisher.masterOnRestore != g_wm.ruleRuns.masterOnRestore ||
                             g_publisher.pendingRuleEvents != g_wm.ruleRuns.pendingEvents ||
                             !IsEqualGUID(desktop, g_publisher.desktop) ||
                             overflowRoutes != g_publisher.overflowRoutes;
  if (!inputsChanged) return;

  g_publisher.repositoryRevision = revision;
  g_publisher.leaseRevision = leaseRevision;
  g_publisher.masterOnRestore = g_wm.ruleRuns.masterOnRestore;
  g_publisher.pendingRuleEvents = g_wm.ruleRuns.pendingEvents;
  g_publisher.mode = mode;
  g_publisher.desktop = desktop;
  g_publisher.displayChanged = false;
  g_publisher.suspendedFrameChanged = false;
  g_publisher.overflowRoutes = overflowRoutes;

  // Measured for the diagnostic report: two QueryPerformanceCounter reads and a
  // tick read per rebuild.
  auto& counters = Diagnostics::g_runtime.counters;
  auto& state = Diagnostics::g_runtime.companion;
  const ULONGLONG now = GetTickCount64();
  ++counters.companionRebuilds;
  if (state.lastRebuildTickMs && now - state.lastRebuildTickMs < Diagnostics::kCompanionBurstWindowMs) {
    ++counters.companionBurstRebuilds;
  }
  state.lastRebuildTickMs = now;
  LARGE_INTEGER frequency{}, start{}, end{};
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&start);

  CompanionAbi::SnapshotBody& next = *g_publisher.staging;
  BuildBody(desktop, &next);
  // Only this thread writes the section, so reading it back needs no seqlock.
  const size_t compared = offsetof(CompanionAbi::SnapshotBody, desktopId);
  const bool unchanged =
      g_publisher.published &&
      std::memcmp(reinterpret_cast<const uint8_t*>(&next) + compared,
                  reinterpret_cast<const uint8_t*>(&g_publisher.view->body) + compared,
                  sizeof(next) - compared) == 0;

  QueryPerformanceCounter(&end);
  const uint64_t microseconds =
      frequency.QuadPart ? static_cast<uint64_t>((end.QuadPart - start.QuadPart) * 1000000 / frequency.QuadPart) : 0;
  counters.companionRebuildMicroseconds += microseconds;
  state.slowestRebuildMicroseconds = std::max(state.slowestRebuildMicroseconds, microseconds);
  if (unchanged) {
    ++counters.companionUnchangedRebuilds;
    return;
  }
  WriteBody(next);
  ++counters.companionWrites;
  g_publisher.published = true;
  RecordPublishedState(next);
}

}  // namespace CompanionSnapshot
