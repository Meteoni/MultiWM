// Shared WM actor state, diagnostic recording and thread-affinity policy.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

#include <chrono>

namespace Diagnostics {

// Lifetime counters are deliberately cheap increments on the serialized WM
// actor, or on the controller only after that actor has been joined. They are
// never flushed continuously; the diagnostic hotkey snapshots them into a
// report, preserving the mod's event-driven/idle-zero-cost design.
struct Counters {
  uint64_t wmSessionStarts = 0;
  uint64_t settingsReloads = 0;

  uint64_t lifecycleEventsProcessed = 0;
  uint64_t lifecycleDestroy = 0;
  uint64_t lifecycleMinimizeStart = 0;
  uint64_t lifecycleMinimizeEnd = 0;
  uint64_t lifecycleStateChange = 0;
  uint64_t lifecycleLocationChange = 0;
  uint64_t lifecycleHide = 0;
  uint64_t lifecycleShow = 0;
  uint64_t lifecycleCloaked = 0;
  uint64_t lifecycleUncloaked = 0;
  uint64_t lifecycleTitleChange = 0;
  uint64_t lifecycleScheduleRequests = 0;
  uint64_t lifecycleTimerResets = 0;
  uint64_t lifecycleReconciles = 0;
  uint64_t lifecycleDirtyWindowsProcessed = 0;
  uint64_t moveSizeEndMessages = 0;
  uint64_t trayRefreshMessages = 0;
  uint64_t userMoveGestures = 0;
  uint64_t userResizeGestures = 0;
  uint64_t userNoopGestures = 0;
  uint64_t floatingGeometryUserUpdates = 0;
  uint64_t tiledSwapActions = 0;
  uint64_t tiledFloatActions = 0;
  uint64_t dividerUpdates = 0;
  uint64_t rejectedResizeGestures = 0;

  uint64_t reconcileCalls = 0;
  uint64_t reconcileWindowsExamined = 0;
  uint64_t workspaceSaves = 0;
  uint64_t workspaceMigrations = 0;

  uint64_t enumWindowsPasses = 0;
  uint64_t enumWindowsVisited = 0;
  uint64_t tileCandidatesCollected = 0;

  uint64_t arrangeCalls = 0;
  uint64_t arrangePasses = 0;
  uint64_t layoutPlansBuilt = 0;

  uint64_t placementChecks = 0;
  uint64_t placementNoOps = 0;
  uint64_t placementPreflightStops = 0;
  uint64_t setWindowPosCalls = 0;
  uint64_t placementSuccess = 0;
  uint64_t placementSuppressedByPhysicalState = 0;
  uint64_t placementAdjusted = 0;
  uint64_t placementAccessDenied = 0;
  uint64_t placementRefused = 0;
  uint64_t placementDead = 0;
  uint64_t placementUnresponsive = 0;
  uint64_t floatingGeometryRepairs = 0;

  uint64_t constraintProbeAttempts = 0;
  uint64_t constraintProbeSuccesses = 0;
  uint64_t constraintProbeTimeouts = 0;
  uint64_t constraintProbeFailures = 0;
  uint64_t constraintUnsatisfiablePlans = 0;
  uint64_t constraintFloats = 0;

  uint64_t virtualDesktopChangesProcessed = 0;
  uint64_t virtualDesktopFallbackChanges = 0;
  uint64_t vdApiInitAttempts = 0;
  uint64_t vdApiInitSuccesses = 0;
  uint64_t vdApiInitFailures = 0;
  uint64_t vdApiReinitializations = 0;
  uint64_t vdNotificationRegisterAttempts = 0;
  uint64_t vdNotificationRegisterSuccesses = 0;
  uint64_t vdNotificationRegisterFailures = 0;
  uint64_t runtimeMaintenanceRuns = 0;
  uint64_t runtimeMaintenanceRetries = 0;
  uint64_t runtimeMaintenanceExhausted = 0;
  uint64_t shellRestartSignals = 0;
  uint64_t displayTopologySignals = 0;
  uint64_t winEventHookInstallFailures = 0;

  uint64_t conformanceLeasesStarted = 0;
  uint64_t conformanceLeaseRepairs = 0;
  uint64_t conformanceLeaseDeferredRepairs = 0;
  uint64_t conformanceLeaseExpiredCompliant = 0;
  uint64_t conformanceLeaseExpiredFloats = 0;
  uint64_t conformanceLeaseExpiredAdopted = 0;
  uint64_t conformanceLeaseExpiredStale = 0;

  uint64_t tileCommands = 0;
  uint64_t pauseCommands = 0;
  uint64_t layoutCycleCommands = 0;
  uint64_t floatFocusedCommands = 0;
  uint64_t swapMasterCommands = 0;
  uint64_t windowRuleCommands = 0;
  uint64_t promoteWindowCommands = 0;
  uint64_t demoteWindowCommands = 0;
  uint64_t growWindowCommands = 0;
  uint64_t shrinkWindowCommands = 0;
  uint64_t resetWindowSizeCommands = 0;
  uint64_t arrowFocusCommands = 0;
  uint64_t arrowMoveCommands = 0;
  uint64_t arrowResizeCommands = 0;
  uint64_t droppedHotkeyRepeats = 0;  // Repeats of a held key that piled up (DropQueuedRepeats).
  uint64_t rejectedOrderCommands = 0;
  uint64_t rejectedLayoutChanges = 0;

  // Companion snapshot publisher (app/companion_snapshot.h).
  uint64_t companionRebuilds = 0;
  // Rebuilds within kCompanionBurstWindowMs of the previous one: what coalescing
  // rebuilds until the message queue is idle could save at most.
  uint64_t companionBurstRebuilds = 0;
  uint64_t companionUnchangedRebuilds = 0;  // Built, compared equal, not written.
  uint64_t companionWrites = 0;
  uint64_t companionRebuildMicroseconds = 0;  // Build plus compare, summed.

  uint64_t reportsWritten = 0;
  uint64_t reportWriteFailures = 0;
};

inline constexpr ULONGLONG kCompanionBurstWindowMs = 16;

// What the companion snapshot last published, for the diagnostic report. Kept
// here because the report is compiled before the publisher.
struct CompanionPublishState {
  bool sectionOpen = false;
  bool aliveEventOpen = false;
  bool published = false;
  uint64_t generation = 0;
  uint32_t flags = 0;
  uint32_t trackedCount = 0;
  uint32_t restoreWindowCount = 0;
  uint32_t rulesBytes = 0;
  size_t measuredMarginWindows = 0;
  uint64_t slowestRebuildMicroseconds = 0;
  ULONGLONG lastRebuildTickMs = 0;
  std::vector<CompanionAbi::WorkspaceHint> workspaces;
};

struct RecentEvent {
  ULONGLONG tickMs = 0;
  std::wstring text;
};

struct LifecycleBurst {
  ULONGLONG tickMs = 0;
  size_t dirtyWindows = 0;
  size_t arrangeDue = 0;
};

struct DiagnosticCost {
  uint64_t attempts = 0;
  ULONGLONG wallMs = 0;
  uint64_t processCpu100ns = 0;
  uint64_t wmCpu100ns = 0;
};

struct Runtime {
  ULONGLONG processStartedTickMs = 0;
  ULONGLONG wmSessionStartedTickMs = 0;
  ULONGLONG lastReportTickMs = 0;
  uint64_t reportSequence = 0;
  Counters counters{};
  Counters lastReportCounters{};
  DiagnosticCost lifetimeDiagnosticCost{};
  DiagnosticCost wmSessionDiagnosticCost{};
  std::deque<RecentEvent> significantEvents;
  std::deque<LifecycleBurst> lifecycleBursts;
  CompanionPublishState companion;
};

static Runtime g_runtime;
static constexpr size_t kRecentEventLimit = 64;
static constexpr size_t kLifecycleBurstLimit = 16;

static void InitializeProcessRuntime() {
  if (!g_runtime.processStartedTickMs) {
    g_runtime.processStartedTickMs = GetTickCount64();
  }
}

static void RecordEvent(const wchar_t* format, ...) {
  InitializeProcessRuntime();
  wchar_t buffer[768]{};
  va_list args;
  va_start(args, format);
  int written = vswprintf(buffer, ARRAYSIZE(buffer), format, args);
  va_end(args);
  if (written < 0) {
    const wchar_t fallback[] = L"<diagnostic event formatting failed>";
    wcsncpy(buffer, fallback, ARRAYSIZE(buffer) - 1);
  }

  g_runtime.significantEvents.push_back({GetTickCount64(), buffer});
  while (g_runtime.significantEvents.size() > kRecentEventLimit) {
    g_runtime.significantEvents.pop_front();
  }
}

static void RecordLifecycleBurst(size_t dirtyWindows, size_t arrangeDue) {
  InitializeProcessRuntime();
  g_runtime.lifecycleBursts.push_back(
      {GetTickCount64(), dirtyWindows, arrangeDue});
  while (g_runtime.lifecycleBursts.size() > kLifecycleBurstLimit) {
    g_runtime.lifecycleBursts.pop_front();
  }
}

static void BeginWmSession() {
  InitializeProcessRuntime();
  g_runtime.wmSessionStartedTickMs = GetTickCount64();
  g_runtime.wmSessionDiagnosticCost = {};
  ++g_runtime.counters.wmSessionStarts;
  RecordEvent(L"WM session started");
}

}  // namespace Diagnostics

// Serialized actor state and thread-affinity policy.

enum class SpaceFloatReason { CannotFit, CountLimit };

// The one of a window's minimums that kept it out of every tile, so a toast can
// say which (Placement::FindShortSide). Unknown when both or neither did.
enum class ShortSide { Unknown, Width, Height };

struct SpaceFloat {
  HWND window;
  SpaceFloatReason reason;
  // Toasted even outside a user command. Automatic overflow floats quietly, as
  // it was set up to; BSP's can't-fit floats and Manual mode's floats say so.
  bool announce = true;
  ShortSide shortSide = ShortSide::Unknown;  // CannotFit only.
};

struct PendingWindowOverflow {
  HWND hwnd = nullptr;
  DWORD processId = 0;
  GUID sourceDesktop{};
  std::wstring sourceMonitorId;
  bool monitorFixed = false;
  uint64_t tilingGeneration = 0;
  SpaceFloatReason reason = SpaceFloatReason::CannotFit;
  bool announceLocalFloat = false;  // SpaceFloat::announce if routing ends in a local float.
  ShortSide shortSide = ShortSide::Unknown;  // SpaceFloat::shortSide, likewise.
};

// A requested switch to the desktop a window was moved to, cancelled if the
// user acts first (input tick changes) or the deadline passes.
struct PendingDesktopFollow {
  HWND hwnd = nullptr;
  DWORD processId = 0;
  GUID sourceDesktop{};
  GUID targetDesktop{};
  RECT sourceFrame{};
  ULONGLONG deadlineTickMs = 0;
  DWORD inputTickMs = 0;
};

struct PendingDiscoveryRetry {
  HWND hwnd = nullptr;
  DWORD processId = 0;
  ULONGLONG dueTickMs = 0;
};

// Whether MultiWM awaits a window's answer after getting none
// (Placement::WatchForAnswer), and how often its answer has retried what waited
// on it since a placement of it last went through.
struct AnswerWatch {
  // Answers that can retry a window before a placement of it goes through
  // again. An app that answers each message, but always too slowly for a
  // placement, would otherwise cost a timeout per answer forever.
  static constexpr unsigned kMaxRetries = 3;

  bool awaiting = false;
  unsigned retries = 0;

  // Starts awaiting the answer. False, changing nothing, when it is awaited
  // already or the window's answers have run out.
  bool Await() {
    if (retries >= kMaxRetries) return false;
    return !std::exchange(awaiting, true);
  }
  // The window answered, or can't be awaited after all: no longer awaited.
  // `retrying`: the answer retries what waited on it, which counts.
  void Answered(bool retrying) {
    awaiting = false;
    if (retrying) ++retries;
  }
};

// Private virtual-desktop COM state. This entire object belongs to the STA WM
// thread; callback entry points only post work back to that same thread.
struct VirtualDesktopRuntime {
  IServiceProvider* serviceProvider = nullptr;
  Platform::VirtualDesktop::IVirtualDesktopManagerInternal* managerInternal = nullptr;
  IVirtualDesktopManager* desktopManager = nullptr;
  Platform::VirtualDesktop::IVirtualDesktopNotificationService* notificationService = nullptr;
  Platform::VirtualDesktop::VirtualDesktopNotificationObject* notificationObject = nullptr;
  DWORD notificationCookie = 0;
  bool notificationsRegistered = false;
  HRESULT notificationLastHr = S_OK;
  DWORD shellPid = 0;
  ULONGLONG notificationLastAttemptTickMs = 0;
  ULONGLONG notificationLastSuccessTickMs = 0;
  DWORD explorerBuild = 0;
  DWORD explorerRevision = 0;
  Platform::VirtualDesktop::VirtualDesktopAbiProfile abi{};
  bool abiResolved = false;
  LONG changeQueued = 0;
  LONG viewChangeQueued = 0;
  GUID lastKnownDesktop{};
  bool lastKnownDesktopValid = false;
  bool initialized = false;
};

enum class ReconciledDesktopState {
  Unknown,
  Settled,
  TransitionPending,
};

// A rule's Move action frozen for one window: where it should go and
// whether to follow it there. Values are copied when the rule first matches.
struct PendingWindowRoute {
  DWORD processId = 0;
  GUID sourceDesktop{};
  GUID targetDesktop{};
  RuleMonitor monitor = RuleMonitor::Any;
  std::wstring monitorId;
  bool followWindow = false;
  uint64_t visibleGeneration = 0;  // Counts a maximized arrival without admitting it.
};

// What MultiWM keeps about one window, managed or not, for as long as its handle
// lives (WmRuntime::windows). A window with no entry is one with every field at
// its default. What a managed window's workspace knows is in its WindowRecord.
struct WindowSession {
  // Rules' actions (Reconcile::RunWindowRules). As in GlazeWM, a settings reload
  // runs every managed window's Discovered actions again, while `ran` keeps each
  // Run once rule by its content, so only a new or edited rule runs then.
  bool discovered = false;    // Discovered actions have run.
  std::vector<uint64_t> ran;  // Run once rules accepted, by runKey.
  // Managed before the last settings reload: its Discovered actions run again,
  // but admission didn't apply Float or Tile for it.
  bool managedBeforeReload = false;
  // Its title changed while it wasn't managed, and whether MultiWM could manage
  // it then: a later change looks again only if that becomes true. When true at
  // admission, its title-change actions run then.
  std::optional<bool> titleManageable;

  // Keep on Top (Reconcile::ApplyKeepOnTop).
  bool onTop = false;  // MultiWM made it always-on-top; only then does it make it ordinary again.
  // MultiWM asked it to be ordinary and its app hasn't answered since: the ask
  // may be waiting in a busy app's queue. The number of the latest ask, so an
  // answer to an older one is ignored; 0 when none waits.
  ULONG_PTR leavingTop = 0;

  // Rules' Move actions (Reconcile::ProcessInitialWindowRoute).
  bool routeEvaluated = false;              // Rules already checked for it.
  std::optional<PendingWindowRoute> route;  // Where a rule sends it, until it gets there.
  bool monitorPlaced = false;               // A Move rule confirmed its requested monitor.

  // Settled passes it has scheduled while restored and waiting for its desktop
  // (Reconcile::kMaxDesktopOwnershipWaits at most); 0 again once it restores.
  unsigned desktopOwnershipWaits = 0;
  AnswerWatch answers;

  // Border colors (WindowBorders).
  bool borderColored = false;  // Given a color by MultiWM.
  std::optional<std::chrono::steady_clock::time_point> borderRewriteDue;  // Its final rewrite.

  // The monitors changed and MultiWM hasn't placed it since. Windows moves
  // windows around then, so until MultiWM has placed it, or the user drags it,
  // the monitor it is on doesn't change its workspace.
  bool heldByDisplayChange = false;

  // MultiWM stopped managing it: if it comes back, it is discovered afresh, as
  // GlazeWM treats a managed-again window as new. `onTop` stays, so
  // ApplyKeepOnTop can still undo what MultiWM set.
  void ForgetRuleRuns() {
    discovered = false;
    ran.clear();
    managedBeforeReload = false;
  }

  // A settings reload keeps only the Run once history and what MultiWM did to
  // the window itself and must be able to undo.
  void StartAfterReload() {
    WindowSession kept;
    kept.managedBeforeReload = managedBeforeReload || discovered;
    kept.ran = std::move(ran);
    kept.onTop = onTop;
    kept.leavingTop = leavingTop;
    kept.borderColored = borderColored;
    kept.heldByDisplayChange = heldByDisplayChange;
    *this = std::move(kept);
  }
};

// A workspace whose monitor was disconnected, and where its windows went
// (Reconcile::ApplyDisplayChange). Kept until that monitor is connected again.
struct DisplayMove {
  DesktopMonitorKey home;
  DesktopMonitorKey host;
  // The host had no windows, so the two workspaces traded places: `home` holds
  // the host's own, empty one. Otherwise the windows joined the host's workspace.
  bool whole = false;
  // `home`'s workspace as it was, without the windows that were closed or moved
  // elsewhere since (Reconcile::LeaveSavedArrangements).
  Workspace saved;
};

namespace RuntimeLifecycle {
// Kills an actor timer created with SetTimer(nullptr, ...) and marks it
// unscheduled. Does nothing when the timer is not scheduled.
static void CancelActorTimer(UINT_PTR& timer) {
  if (!timer) return;
  KillTimer(nullptr, timer);
  timer = 0;
}
}  // namespace RuntimeLifecycle

// State of the WM thread (the "actor"): everything below is read and written
// only on that thread, except `threadId`, which callbacks read to post messages.
// Management mode affects admission/retention policy only; observation,
// reconciliation, resize learning, and arrangement run in both modes.
struct WmRuntime {
  HANDLE thread = nullptr;
  std::atomic<DWORD> threadId{0};
  HANDLE readyEvent = nullptr;
  bool comInitialized = false;
  ManagementMode managementMode = ManagementMode::Automatic;

  // Each window MultiWM knows something about. RetireWindow drops an entry when
  // its window is destroyed, which can happen during a native call: don't hold a
  // reference into an entry across one. Read with Window(), which adds no entry.
  std::unordered_map<HWND, WindowSession> windows;

  // Thread timers created with SetTimer(nullptr, ...). 0 means not scheduled.
  struct Timers {
    UINT_PTR lifecycle = 0;       // Settles a burst of window events (ReconcileDelayMs).
    UINT_PTR discoveryRetry = 0;  // Re-checks slow new windows (SlowApplicationDelayMs).
    UINT_PTR overflow = 0;        // Checks desktop arrival, without activating HWNDs.
    UINT_PTR maintenance = 0;     // Retries virtual-desktop COM / notification setup.
    UINT_PTR conformance = 0;     // Next conformance-lease repair or deadline.
    UINT_PTR titleChanges = 0;    // Handles a batch of title changes (ReconcileDelayMs).
    UINT_PTR foreground = 0;      // Checks whether foreground settled after an activation signal.
    UINT_PTR borders = 0;         // Writes border colors again after the apps answer.
  } timers;

  // Work collected from window events, processed by the settled lifecycle pass.
  struct Lifecycle {
    std::vector<HWND> dirtyWindows;
    // Workspaces changed since they were last arranged (Placement::MarkArrangeDue).
    // One on an inactive desktop waits here until its desktop is active.
    std::vector<DesktopMonitorKey> arrangeDue;
    // The desktop was switched or its monitors changed: the next settled pass
    // arranges every workspace on it, changed or not. Arranging one sooner
    // doesn't count, since its windows may still be cloaked.
    bool rearrangeDesktop = false;
    std::vector<PendingDiscoveryRetry> discoveryRetries;
    std::vector<HWND> titleChanges;  // Windows whose title changed since the batch began.
    bool retryAfterPlatformRecovery = false;  // Last pass was deferred until COM recovers.
    bool forceMonitorReconcile = false;       // Display topology changed.
  } lifecycle;

  // The monitors the workspaces were last brought in line with, and the
  // workspaces away from theirs (Reconcile::FollowDisplays). Outlives a settings
  // reload, as the workspaces do.
  struct Displays {
    std::vector<Model::MonitorId> connected;
    std::vector<DisplayMove> moves;  // Oldest first.
  } displays;

  // The virtual desktop the model was last reconciled against.
  struct DesktopTracking {
    GUID reconciled{};
    ReconciledDesktopState state = ReconciledDesktopState::Unknown;
    bool pendingSwitchToasts = false;  // Show each monitor's layout toast after the next pass.
  } desktop;

  struct Maintenance {
    UINT attempts = 0;
    bool running = false;
    bool failureReported = false;  // Warned once; cleared when recovery succeeds.
  } maintenance;

  // Automatic overflow: windows that exceeded a limit and are waiting to move.
  // A request stays queued until it is settled, and a follow is kept until the
  // desktop arrives or the move is rolled back. A drag, a command or the
  // window's destruction cancels a move by removing them, which the work in
  // progress sees (HasPendingOverflow, IsOverflowMoveWanted).
  struct Overflow {
    std::vector<PendingWindowOverflow> queue;
    PendingDesktopFollow follow{};  // Switch to the desktop a window overflowed to.
  } overflow;

  // Rules' Move actions (InitialPlacement in code). Independent of
  // management mode, so it also works in Manual mode.
  struct Routing {
    bool ready = false;             // Hooks needed for routing are installed.
    PendingDesktopFollow follow{};  // "Follow window" desktop switch.
  } routing;

  // Ghosts DWM shows for hung managed windows, mapped to the window each stands
  // in for (Platform::Windows::GhostWindowOf). Their events are the window's.
  std::unordered_map<HWND, HWND> ghosts;

  // Window rules' actions and Keep on Top (Reconcile::RunWindowRules,
  // ApplyKeepOnTop): the work that waits, which companion hints also depend on,
  // and what concerns every window. The rest is in WindowSession.
  struct RuleRuns {
    ULONG_PTR notOnTopAsks = 0;  // Numbers the asks in WindowSession::leavingTop.
    bool onTopChecked = false;  // Every managed window checked this session.
    // A pin may have changed, or the session just started: every window is
    // checked for Keep Pinned Windows on Top after the next settled pass.
    bool pinsChanged = true;
    // An unmanaged window that came to the front: its focus actions run once
    // MultiWM manages it, as the focus event found it unmanaged.
    HWND pendingFocus = nullptr;
    // Events (WindowRuleEvent bits) whose actions waited because the window's
    // desktop wasn't active; they run once it is.
    std::unordered_map<HWND, uint8_t> pendingEvents;
    // Minimized or maximized windows a Make master action ran on: each gets the
    // master slot once it is restored. Kept across a settings reload, as `ran` is:
    // a Run once rule wouldn't ask again.
    std::vector<HWND> masterOnRestore;
    // During Reconcile::RunDiscoveredWindowRules: the active desktop, asked
    // for once when first needed (a zero GUID if it couldn't be).
    bool sweeping = false;
    std::optional<GUID> sweepDesktop;
  } ruleRuns;

  // Window border colors (WindowBorders); which windows have one is in WindowSession.
  struct Borders {
    HWND focused = nullptr;            // The foreground window, as last told.
    COLORREF focusedColor = 0;         // The colors in use, set by WindowBorders::RefreshAll.
    COLORREF pinnedColor = 0;
    COLORREF unfocusedColor = 0;
    // A pin may have changed (no window event says so, ADR 0006): every window
    // is recolored after the next settled pass.
    bool pinsChanged = false;
  } borders;

  // Local space-related floats batched by the current user command, if any.
  std::vector<SpaceFloat>* commandReleases = nullptr;

  // The arrow-key hotkeys are unregistered while the task switcher, or a window
  // a Leave Arrow Keys to App property matches, has focus, so Alt+Arrow
  // reaches it; the close hotkey likewise for Leave Close Key to App
  // (RuntimeLifecycle::FollowForegroundKeys).
  bool arrowHotkeysPaused = false;
  bool closeHotkeyPaused = false;

  // The window in front, as focus was last followed
  // (RuntimeLifecycle::FollowForeground), whether border colors are on or not.
  // When it hides, cloaks, minimizes or closes, the WM thread asks what's in
  // front (WM_APP_FOCUSED_WINDOW_GONE).
  HWND front = nullptr;

  // What is known about `hwnd`; every field at its default when nothing is.
  const WindowSession& Window(HWND hwnd) const {
    static const WindowSession kUnknown;
    const auto entry = windows.find(hwnd);
    return entry == windows.end() ? kUnknown : entry->second;
  }

  // `hwnd` was destroyed. Drops everything kept about it at once, managed or
  // not: Windows can give its HWND value to a new window, which starts afresh.
  // Its workspace, leases and drag samples go when the WM thread handles the
  // posted destroy event.
  void RetireWindow(HWND hwnd) {
    CancelPendingWindowMoves(hwnd);
    windows.erase(hwnd);
    std::erase_if(ghosts, [hwnd](const auto& ghost) { return ghost.second == hwnd; });
    std::erase(lifecycle.titleChanges, hwnd);
    ruleRuns.pendingEvents.erase(hwnd);
    std::erase(ruleRuns.masterOnRestore, hwnd);
    if (ruleRuns.pendingFocus == hwnd) ruleRuns.pendingFocus = nullptr;
    if (borders.focused == hwnd) borders.focused = nullptr;
    if (front == hwnd) front = nullptr;
  }

  // MultiWM stopped managing `hwnd`, which still exists.
  void StoppedManaging(HWND hwnd) {
    if (const auto entry = windows.find(hwnd); entry != windows.end()) entry->second.ForgetRuleRuns();
    EndDisplayHold(hwnd);
    ruleRuns.pendingEvents.erase(hwnd);
    std::erase(ruleRuns.masterOnRestore, hwnd);
  }

  // The monitor `hwnd` is on says again which workspace it belongs to.
  void EndDisplayHold(HWND hwnd) {
    if (const auto entry = windows.find(hwnd); entry != windows.end()) entry->second.heldByDisplayChange = false;
  }

  // A settings reload: every managed window runs its Discovered actions again.
  // Events still waiting (for a desktop, or for admission) are dropped, so the
  // reloaded rules act only on events that come after them.
  void StartWindowsAfterReload() {
    for (auto& [hwnd, window] : windows) window.StartAfterReload();
    ruleRuns.pendingEvents.clear();
    ruleRuns.pendingFocus = nullptr;
  }

  // True when `hwnd` has a queued overflow request that isn't settled yet.
  bool HasPendingOverflow(HWND hwnd) const {
    return std::any_of(overflow.queue.begin(), overflow.queue.end(),
                       [hwnd](const PendingWindowOverflow& request) { return request.hwnd == hwnd; });
  }

  // True while nothing cancelled the overflow move of `hwnd`: it is queued, or
  // done and its desktop is being followed.
  bool IsOverflowMoveWanted(HWND hwnd) const { return HasPendingOverflow(hwnd) || overflow.follow.hwnd == hwnd; }

  // Drops any queued overflow request for `hwnd`. Does not touch desktop switches.
  void CancelPendingOverflow(HWND hwnd) {
    std::erase_if(overflow.queue,
                  [hwnd](const PendingWindowOverflow& request) { return request.hwnd == hwnd; });
  }

  // Drops queued overflow plus any desktop switch that would follow `hwnd`.
  // Used when the window is destroyed or the user starts dragging it.
  void CancelPendingWindowMoves(HWND hwnd) {
    CancelPendingOverflow(hwnd);
    if (overflow.follow.hwnd == hwnd) overflow.follow = {};
    if (routing.follow.hwnd == hwnd) routing.follow = {};
  }

  // Ends one WM session: kills every actor timer and drops all queued and
  // per-session work. Keeps the thread identity, COM state, management mode and
  // `displays`, which outlive a settings reload.
  void ResetSession() {
    for (UINT_PTR* timer : {&timers.lifecycle, &timers.discoveryRetry, &timers.overflow,
                            &timers.maintenance, &timers.conformance, &timers.titleChanges,
                            &timers.foreground, &timers.borders}) {
      RuntimeLifecycle::CancelActorTimer(*timer);
    }
    lifecycle = {};
    desktop = {};
    maintenance = {};
    overflow = {};
    routing = {};
    ghosts.clear();
    StartWindowsAfterReload();
    ruleRuns.onTopChecked = false;
    ruleRuns.pinsChanged = true;
    borders.focused = nullptr;
    borders.pinsChanged = false;
    arrowHotkeysPaused = false;
    closeHotkeyPaused = false;
    front = nullptr;
  }
};
static SettingsState g_settings;
static VirtualDesktopRuntime g_vd;
static WmRuntime g_wm;

namespace RuntimeLifecycle {
static bool IsManualMode() {
  return g_wm.managementMode == ManagementMode::Manual;
}

static bool IsAutomaticMode() {
  return g_wm.managementMode == ManagementMode::Automatic;
}

// The active virtual desktop: the one the model was last reconciled against
// while that state is settled, else a live shell query (one COM call, which may
// deliver messages). False when the query fails.
static bool GetActiveDesktopId(GUID* outDesktop) {
  if (g_wm.desktop.state == ReconciledDesktopState::Settled) {
    *outDesktop = g_wm.desktop.reconciled;
    return true;
  }
  return Platform::VirtualDesktop::GetCurrentDesktopId(outDesktop);
}

// The reconciled desktop is the one place a desktop switch takes effect: only
// these two functions and Reconcile::ObserveCurrentDesktop write it.

// The active desktop may have changed since it was last reconciled, so
// active-desktop checks query the shell until the next observation. Does
// nothing before the first observation, which has nothing to go stale.
static void MarkDesktopTransitionPending() {
  if (g_wm.desktop.state != ReconciledDesktopState::Unknown) {
    g_wm.desktop.state = ReconciledDesktopState::TransitionPending;
  }
}

// Forgets the reconciled desktop (the shell restarted), so the next
// observation is a first one rather than a switch.
static void ForgetReconciledDesktop() {
  g_wm.desktop.reconciled = {};
  g_wm.desktop.state = ReconciledDesktopState::Unknown;
}

static void AssertWmThread(const wchar_t* operation) {
  const DWORD expectedThread = g_wm.threadId.load(std::memory_order_acquire);
  if (!expectedThread) return;
  const DWORD currentThread = GetCurrentThreadId();
  if (currentThread == expectedThread) return;

  Wh_Log(
      L"WM-thread affinity violation in %s: expected=%lu actual=%lu",
      operation ? operation : L"<unknown>", expectedThread, currentThread);
  assert(currentThread == expectedThread);
}

} // namespace RuntimeLifecycle

namespace Platform::Monitors {
struct MonitorIdentityCacheEntry {
  HMONITOR monitor = nullptr;
  Model::MonitorId id;
};

// HMONITOR <-> stable monitor identity is valid for one display-topology
// generation. DPI and work-area observations deliberately aren't cached here.
static std::vector<MonitorIdentityCacheEntry> g_monitorIdentityCache;

// Where each monitor's taskbars dock, for Leave Room for Auto-hidden Taskbar:
// how far in from each edge they reach, 0 where none (MergeTaskbarDock). Tiles
// keep clear of this, not of where a bar is now, so a bar hiding, sliding or
// vanishing (as in games) never moves them. `stale` after a display, work-area
// or shell change: the next bar seen replaces it whole.
struct TaskbarDock {
  HMONITOR monitor = nullptr;
  RECT cuts{};
  bool stale = false;
};
static std::vector<TaskbarDock> g_taskbarDocks;
// A taskbar change is queued to the WM thread and not yet handled
// (WindowEvents::OnTaskbarEvent).
static bool g_taskbarChangeQueued = false;

} // namespace Platform::Monitors

// The one repository of workspace state. WM thread only.
static WorkspaceRepository g_workspaces;

namespace Gestures {
// Frame rectangles captured by the WinEvent callback at the start and end of a
// user move/resize, consumed later on the WM thread to classify the gesture.
// The three maps describe one gesture per window and are always dropped together.
struct MoveSizeTracker {
  std::unordered_map<HWND, RECT> startRects;
  std::unordered_map<HWND, RECT> endRects;
  std::unordered_map<HWND, POINT> endPoints;

  void Forget(HWND hwnd) {
    startRects.erase(hwnd);
    endRects.erase(hwnd);
    endPoints.erase(hwnd);
  }
  void Clear() noexcept {
    startRects.clear();
    endRects.clear();
    endPoints.clear();
  }
};

static MoveSizeTracker g_moveSize;
}  // namespace Gestures

namespace Platform::WindowEvents {
// Installed SetWinEventHook handles. Null means that hook is not installed.
struct WinEventHooks {
  HWINEVENTHOOK moveSize = nullptr;
  HWINEVENTHOOK minimize = nullptr;
  HWINEVENTHOOK hideDestroy = nullptr;
  HWINEVENTHOOK cloak = nullptr;
  HWINEVENTHOOK state = nullptr;
  HWINEVENTHOOK foreground = nullptr;
  HWINEVENTHOOK locationChange = nullptr;
  HWINEVENTHOOK titleChange = nullptr;  // Only while a window rule watches titles.
};

static WinEventHooks g_hooks;
}  // namespace Platform::WindowEvents

namespace Placement {

enum class UserLayoutMutationKind {
  Resize,
  Order,
  BspMerge,
  BspRotate,
  LayoutChange,
};

// A user change (resize, reorder, layout switch) that has been applied but not yet
// proven: if the windows refuse their new tiles, `previous` is restored.
struct PendingLayoutMutation {
  Workspace previous;
  Workspace candidate;
  HWND subject = nullptr;
  UserLayoutMutationKind kind = UserLayoutMutationKind::Resize;
  std::optional<RECT> bspDropEdge;
  const wchar_t* action = L"Layout mutation";
};

// Settling recovery can move a settling window and reassign siblings before
// conformance has proved the resulting arrangement. Keep the pre-recovery order
// until that window settles so a suspend/restore race cannot strand established
// members in slots chosen only for the settling window.
struct SettlingRecovery {
  DesktopMonitorKey key;
  Workspace baseline;
  uint64_t generation = 0;
};

// What a conformance lease holds a window to, and what its deadline does.
enum class ConformanceLeaseKind {
  Tiled,     // Its tile. A window still elsewhere at the deadline is floated.
  Floating,  // The frame MultiWM gave a floating window, or a placement still
             // to retry. At the deadline the window keeps wherever the app
             // left it.
};

// A bounded period after placement during which a window is pushed back onto its
// tile if it drifts (see the glossary in CONTRIBUTING.md).
struct ConformanceLease {
  ConformanceLeaseKind kind = ConformanceLeaseKind::Tiled;
  RECT expectedRect{};
  bool followAppSize = false;  // The rectangle specifies the center; the app supplies the size.
  // Preserve the user action that produced this target through asynchronous
  // constraint discovery and its subsequent arrangement.
  HWND preferredTiledWindow = nullptr;
  ULONGLONG expiresAtTickMs = 0;
  // Diagnostic only. Attempt count never controls lease lifetime or policy.
  unsigned attempts = 0;
  // Reinforcement cadence. repairDueTickMs coalesces a burst, and also schedules
  // another checked attempt when the application remains nonconforming.
  ULONGLONG lastRepairTickMs = 0;
  ULONGLONG repairDueTickMs = 0;
  // Distinguishes an old copied lease from a later replacement/cancellation.
  uint64_t generation = 0;
};

enum class ConformanceLeaseReadResult {
  Missing,
  Active,
  Expired,
};

// Durations copied from settings when a lease starts, so the store itself never
// reads g_settings.
struct ConformanceLeaseTiming {
  ULONGLONG durationMs = 0;
  ULONGLONG repairIntervalMs = 0;
};

// Expired leases and due repairs found by one timer pass. Collecting them first
// lets the caller finalize/repair without iterating the store it changes.
struct DueConformanceWork {
  struct ExpiredLease {
    HWND hwnd = nullptr;
    uint64_t generation = 0;
  };
  std::vector<ExpiredLease> expired;
  std::vector<HWND> repairs;
};

// Placement changes that have been applied but not yet proven: conformance
// leases, user layout mutations awaiting settlement, and settling-recovery
// baselines. All three describe the same unproven arrangement, so they share one
// owner and one reset (Clear). The store keeps generations and expiry rules;
// repair, rollback and float policy stay in placement/user_layout_mutation.h,
// placement/arrangement.h and placement/conformance.h (which defines these
// members). WM thread only. Callers pass `nowMs` so every decision in one
// operation uses the same tick.
class PendingProofs {
 public:
  // --- Conformance leases ---
  // Copies the lease into outLease (when non-null) without consuming expiry.
  ConformanceLeaseReadResult ReadLease(
      HWND hwnd, ULONGLONG nowMs, ConformanceLease* outLease) const;
  // Re-observing an active lease's target (same kind and rectangle) keeps its
  // original deadline and only updates the preferred window/repair time.
  // Otherwise starts a replacement with a new generation. Returns true only when
  // a new lease was started.
  bool BeginLease(HWND hwnd, ConformanceLeaseKind kind, const RECT& expectedRect,
                  HWND preferredTiledWindow, bool scheduleRepair, ULONGLONG nowMs,
                  const ConformanceLeaseTiming& timing, bool followAppSize);
  // Records the frame a placement settled on. Keeps the lease's deadline.
  void SettleLeaseFrame(HWND hwnd, uint64_t generation, const RECT& expectedRect);
  // generation==0 cancels unconditionally; otherwise only that generation.
  bool CancelLease(HWND hwnd, uint64_t generation);
  // Moves an active lease's next repair earlier (never later).
  bool DeferLeaseRepair(HWND hwnd, uint64_t generation, ULONGLONG dueTickMs,
                        ULONGLONG nowMs);
  // Counts a repair attempt on an active lease and clears its due time.
  bool RecordLeaseAttempt(HWND hwnd, uint64_t generation, ULONGLONG nowMs,
                          unsigned* outAttemptNumber);
  // Removes and returns one expired generation; a replacement or cancellation
  // that happened first wins.
  std::optional<ConformanceLease> TakeExpiredLease(
      HWND hwnd, uint64_t generation, ULONGLONG nowMs);
  // Lists expired leases and clears the due time of each repair it returns.
  DueConformanceWork TakeDueLeaseWork(ULONGLONG nowMs);
  size_t CountActiveLeases(ULONGLONG nowMs) const;
  // Earliest expiry or repair time over all leases; 0 when there are none.
  ULONGLONG NextLeaseDeadline() const;
  // Goes up whenever a lease starts or ends, or the frame or size it holds
  // changes: what the companion snapshot publishes of it.
  uint64_t LeaseRevision() const { return leaseRevision_; }

  // --- User layout mutations (one per workspace) ---
  void RememberLayoutMutation(const DesktopMonitorKey& key,
                              PendingLayoutMutation mutation);
  // The pointer is valid until the next change to this store.
  const PendingLayoutMutation* FindLayoutMutation(
      const DesktopMonitorKey& key) const;
  void DiscardLayoutMutation(const DesktopMonitorKey& key);
  size_t LayoutMutationCount() const { return mutations_.size(); }

  // --- Settling-recovery baselines (one per window) ---
  // The pointer is valid until the next change to this store.
  const SettlingRecovery* FindSettlingRecovery(HWND hwnd) const;
  void RememberSettlingRecovery(HWND hwnd, SettlingRecovery recovery);
  std::optional<SettlingRecovery> TakeSettlingRecovery(HWND hwnd);
  void DiscardSettlingRecovery(HWND hwnd);
  size_t SettlingRecoveryCount() const { return recoveries_.size(); }

  // Forgets every unproven change. Lease generations keep increasing, so an
  // observation copied before Clear can never match a later lease.
  void Clear() noexcept;

 private:
  // Defined only by the regression tests, which drive lease timing directly.
  friend struct PendingProofsTestAccess;

  uint64_t AllocateGeneration();

  std::unordered_map<HWND, ConformanceLease> leases_;
  uint64_t nextGeneration_ = 1;
  uint64_t leaseRevision_ = 0;
  std::unordered_map<DesktopMonitorKey, PendingLayoutMutation,
                     Model::DesktopMonitorKeyHash, Model::DesktopMonitorKeyEqual>
      mutations_;
  std::unordered_map<HWND, SettlingRecovery> recoveries_;
};

static PendingProofs g_pendingProofs;

}  // namespace Placement
