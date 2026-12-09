// Leased placements: every frame MultiWM gives a workspace's window, tiled or
// floating, goes through PlaceUnderLease. It places the window, folds the result
// into its record, and starts, retries or ends the conformance lease that holds
// it there (the rules are at the top of placement/conformance.h). A window that
// leaves its place loses that lease when its workspace is saved
// (DiscardProofsOfDepartures).
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

//-----------------------------------------------------------------------------
// AnswerWatch members (declared in core/runtime_state.h)
//-----------------------------------------------------------------------------

bool AnswerWatch::Await(HWND hwnd) {
  const auto retries = retries_.find(hwnd);
  if (retries != retries_.end() && retries->second >= kMaxRetries) return false;
  return awaiting_.insert(hwnd).second;
}

void AnswerWatch::Answered(HWND hwnd, bool retrying) {
  awaiting_.erase(hwnd);
  if (retrying) ++retries_[hwnd];
}

void AnswerWatch::Placed(HWND hwnd) { retries_.erase(hwnd); }

void AnswerWatch::Forget(HWND hwnd) {
  awaiting_.erase(hwnd);
  retries_.erase(hwnd);
}

bool AnswerWatch::IsAwaiting(HWND hwnd) const { return awaiting_.count(hwnd) != 0; }

unsigned AnswerWatch::RetriesOf(HWND hwnd) const {
  const auto it = retries_.find(hwnd);
  return it == retries_.end() ? 0 : it->second;
}

namespace Placement {

// --- The window's side -------------------------------------------------------

// Where leased placements meet the window: placing it, and asking its size
// limits, which is also how MultiWM learns whether the app answers. Windows
// in production (Platform::Windows); tests put a scripted window here
// (ScriptedWindows in tests/reconciliation_tests.cpp), which can refuse, adjust
// or not answer on cue. Reading where a window is stays with Windows.
struct WindowPort {
  // Platform::Windows::PlaceWindowChecked.
  PlacementObservation (*place)(HWND hwnd, bool canMove, const RECT& target, bool positionOnly,
                                const WindowConstraints* limitsQuery);
  // Platform::Windows::ProbeWindowConstraints.
  WindowConstraints (*askLimits)(HWND hwnd);
};
static WindowPort g_windowPort{Platform::Windows::PlaceWindowChecked, Platform::Windows::ProbeWindowConstraints};

// --- Learning that a busy app answers again ----------------------------------
//
// A window that doesn't answer a placement or a size-limit query in time gets
// one WM_NULL through SendMessageCallback. The call returns at once; Windows
// calls back on this thread once the app has processed the message, however
// long that takes, and the callback posts WM_APP_WINDOW_ANSWERED so the WM
// thread retries what waited on the window (RetryAfterAnswer). Nothing runs
// while the app is busy, and an app Windows never marks hung is caught too. As
// Linux window managers' ping, but per window and only after a timeout.
// Callbacks arrive only while this thread retrieves messages, so none can
// outlive the WM thread.

static VOID CALLBACK OnWindowAnswered(HWND hwnd, UINT, ULONG_PTR, LRESULT) {
  PostThreadMessageW(GetCurrentThreadId(), WM_APP_WINDOW_ANSWERED, 0, reinterpret_cast<LPARAM>(hwnd));
}

// Watches for `hwnd`'s answer, which MultiWM just didn't get (AnswerWatch).
// A window of this thread can't keep MultiWM waiting, so it isn't watched.
static void WatchForAnswer(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"WatchForAnswer");
  if (!hwnd || GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) return;
  if (!g_wm.lifecycle.answers.Await(hwnd)) return;
  if (!SendMessageCallbackW(hwnd, WM_NULL, 0, 0, OnWindowAnswered, 0)) g_wm.lifecycle.answers.Answered(hwnd, false);
}

// --- The lease store ---------------------------------------------------------

// What leases measure time by, in milliseconds: GetTickCount64 in production.
// Tests move it forward to reach a repair or a deadline (AdvanceLeaseClockTo
// in tests/reconciliation_tests.cpp).
static ULONGLONG (*g_leaseClock)() = [] { return GetTickCount64(); };

// Reads lease state without consuming expiry. Expired leases stay present until
// the WM actor performs the final passive conformance verdict; WinEvent
// observations must never silently erase the evidence needed for that action.
static ConformanceLeaseReadResult ReadConformanceLease(
    HWND hwnd, ConformanceLease* outLease) {
  RuntimeLifecycle::AssertWmThread(L"ReadConformanceLease");
  if (!hwnd) return ConformanceLeaseReadResult::Missing;
  return g_pendingProofs.ReadLease(hwnd, g_leaseClock(), outLease);
}

// generation==0 means an unconditional cancellation (explicit user intent,
// topology/lifecycle teardown, migration, etc.). A nonzero generation lets a
// stale WM-thread observation avoid deleting a newer lease.
static bool CancelConformanceLease(HWND hwnd, uint64_t generation = 0) {
  RuntimeLifecycle::AssertWmThread(L"CancelConformanceLease");
  if (!hwnd) return false;
  return g_pendingProofs.CancelLease(hwnd, generation);
}

static void ScheduleNextConformanceTimer() {
  RuntimeLifecycle::AssertWmThread(L"ScheduleNextConformanceTimer");
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.conformance);

  const ULONGLONG now = g_leaseClock();
  const ULONGLONG earliestDue = g_pendingProofs.NextLeaseDeadline();
  if (!earliestDue) return;
  const ULONGLONG remaining = earliestDue > now ? earliestDue - now : 1;
  const UINT delayMs = static_cast<UINT>(std::min<ULONGLONG>(remaining, 0x7FFFFFFFULL));
  g_wm.timers.conformance = SetTimer(nullptr, 0, std::max<UINT>(1, delayMs), nullptr);
  if (!g_wm.timers.conformance) {
    Wh_Log(L"Failed to schedule conformance repair/deadline timer");
  }
}

static bool DeferConformanceLeaseRepair(
    HWND hwnd, uint64_t generation, ULONGLONG dueTickMs) {
  RuntimeLifecycle::AssertWmThread(L"DeferConformanceLeaseRepair");
  if (!hwnd) return false;
  const bool retained = g_pendingProofs.DeferLeaseRepair(
      hwnd, generation, dueTickMs, g_leaseClock());
  if (retained) ScheduleNextConformanceTimer();
  return retained;
}

static void BeginConformanceLease(
    HWND hwnd, const RECT& expectedRect, bool scheduleRepair = false,
    HWND preferredTiledWindow = nullptr, ConformanceLeaseKind kind = ConformanceLeaseKind::Tiled,
    bool followAppSize = false) {
  RuntimeLifecycle::AssertWmThread(L"BeginConformanceLease");
  if (!hwnd || g_settings.conformanceLeaseMs == 0 ||
      expectedRect.right <= expectedRect.left ||
      expectedRect.bottom <= expectedRect.top) {
    CancelConformanceLease(hwnd);
    return;
  }

  const ConformanceLeaseTiming timing{g_settings.conformanceLeaseMs,
                                      g_settings.conformanceRepairIntervalMs};
  if (g_pendingProofs.BeginLease(hwnd, kind, expectedRect, preferredTiledWindow,
                                 scheduleRepair, g_leaseClock(), timing, followAppSize)) {
    ++Diagnostics::g_runtime.counters.conformanceLeasesStarted;
  }
  ScheduleNextConformanceTimer();
}

static bool RecordConformanceLeaseAttempt(
    HWND hwnd, uint64_t generation, unsigned* outAttemptNumber = nullptr) {
  RuntimeLifecycle::AssertWmThread(L"RecordConformanceLeaseAttempt");
  if (!hwnd) return false;
  return g_pendingProofs.RecordLeaseAttempt(
      hwnd, generation, g_leaseClock(), outAttemptNumber);
}

// How long until a lease's next repair after attempt `attemptNumber` gave
// `result`: the repair interval, doubled after each attempt the window didn't
// answer (up to 16 times the interval), since each costs a response timeout.
static ULONGLONG ConformanceRetryDelayMs(PlacementResult result, unsigned attemptNumber) {
  const ULONGLONG interval = g_settings.conformanceRepairIntervalMs;
  if (result != PlacementResult::Unresponsive) return interval;
  return interval << std::min(attemptNumber, 4u);
}

// A placement at `target` didn't land: the app didn't answer, refused, or (a
// tile) adjusted it. A lease of `kind` retries it at the repair cadence,
// backing off while the app doesn't answer: the lease already holding the
// window there, or a new one. A retry that fails again keeps the deadline.
static void ScheduleLeaseRetry(
    HWND hwnd, ConformanceLeaseKind kind, const RECT& target, PlacementResult result, HWND preferredTiledWindow,
    bool followAppSize) {
  ConformanceLease lease;
  if (ReadConformanceLease(hwnd, &lease) == ConformanceLeaseReadResult::Active && lease.kind == kind &&
      EqualRect(&lease.expectedRect, &target)) {
    if (lease.followAppSize != followAppSize) {
      BeginConformanceLease(hwnd, target, false, preferredTiledWindow, kind, followAppSize);
    }
    DeferConformanceLeaseRepair(
        hwnd, lease.generation,
        std::min(lease.expiresAtTickMs, g_leaseClock() + ConformanceRetryDelayMs(result, lease.attempts)));
    return;
  }
  BeginConformanceLease(hwnd, target, true, preferredTiledWindow, kind, followAppSize);
}

// --- Where a workspace places a window ---------------------------------------

// True when `workspace` places `record` as a floating window: a per-window float
// or a member of the Floating layout. Not a pin, which is placed only once, as
// it leaves its tile.
static bool IsFloatingPlacementMember(const Workspace& workspace, const WindowRecord& record) {
  if (record.pinned) return false;
  return record.state == ManageState::Floating ||
         (record.state == ManageState::Tiled && workspace.Layout() == TileLayout::Floating);
}

// The kind of lease that can hold `hwnd` where `workspace` places it: Tiled on
// a tile, Floating as a floating member, none when the workspace doesn't place
// it (no record, suspended, or a pin).
static std::optional<ConformanceLeaseKind> PlacementLeaseKind(const Workspace& workspace, HWND hwnd) {
  const WindowRecord* record = workspace.Find(hwnd);
  if (!record) return std::nullopt;
  if (IsFloatingPlacementMember(workspace, *record)) return ConformanceLeaseKind::Floating;
  if (record->state == ManageState::Tiled && !record->pinned) return ConformanceLeaseKind::Tiled;
  return std::nullopt;
}

// Called by WorkspaceRepository::Save, after it saved `after` over `before`.
// A window that left its place there (its tile, its floating place, or the
// workspace) loses the proofs tied to that place: a lease of another kind than
// its new place takes (rule 2), and, off a tile, its settling recovery. A
// window that left this workspace but another still owns keeps them: that
// owner's saves decide.
static void DiscardProofsOfDepartures(
    const Workspace& before, const Workspace& after, const WorkspaceRepository& repository) {
  for (const auto& [hwnd, record] : before.Records()) {
    const std::optional<ConformanceLeaseKind> was = PlacementLeaseKind(before, hwnd);
    const std::optional<ConformanceLeaseKind> now = PlacementLeaseKind(after, hwnd);
    if (!was || was == now) continue;
    if (!after.HasRecord(hwnd) && repository.IsTracked(hwnd)) continue;
    ConformanceLease lease;
    if (ReadConformanceLease(hwnd, &lease) != ConformanceLeaseReadResult::Missing && lease.kind != now) {
      CancelConformanceLease(hwnd, lease.generation);
    }
    if (was == ConformanceLeaseKind::Tiled) g_pendingProofs.DiscardSettlingRecovery(hwnd);
  }
}

// --- Size limits -------------------------------------------------------------

// A window's answer to a size-limit query, merged with what its record held.
struct ConstraintProbeRefresh {
  WindowConstraints fresh;     // The reply itself: invalid when the app didn't answer.
  WindowConstraints merged;    // What the record should hold now.
  bool reportChanged = false;  // A valid fresh report changed the cached limits.
};

// Probes `hwnd`'s native size limits and merges the reply with `cached`: a failed
// probe keeps the last valid report. The probe sends WM_GETMINMAXINFO, which runs
// application code, so callers recheck identity/physical state when that matters.
// Changes nothing but the answer watch; callers store `merged` with
// Workspace::UpdateConstraints. A window that doesn't answer is asked again
// once it answers (WatchForAnswer).
static ConstraintProbeRefresh ProbeConstraintsAgainstCache(HWND hwnd, WindowConstraints cached) {
  ConstraintProbeRefresh refresh;
  refresh.fresh = g_windowPort.askLimits(hwnd);
  if (refresh.fresh.lastProbeError == ERROR_TIMEOUT) WatchForAnswer(hwnd);
  refresh.merged = Model::MergeConstraintProbeWithCache(cached, refresh.fresh);
  refresh.reportChanged = refresh.fresh.valid && !Model::SameConstraintGeometry(cached, refresh.merged);
  return refresh;
}

// Asks `hwnd`, a member of `workspace`, for its size limits and stores the
// answer in its record. Pass the result to a placement right after
// (LeasedPlacementRequest::limits). The query runs application code.
static ConstraintProbeRefresh AskSizeLimits(Workspace& workspace, HWND hwnd) {
  const WindowRecord* record = workspace.Find(hwnd);
  ConstraintProbeRefresh answer = ProbeConstraintsAgainstCache(hwnd, record ? record->constraints : WindowConstraints{});
  if (record) workspace.UpdateConstraints(hwnd, answer.merged);
  return answer;
}

// True when placing `hwnd` at `target` changes its size. Such a placement asks
// the window for its size limits first: an app can raise its minimum at any
// time, and SWP_NOSENDCHANGING skips Windows' own clamp, so a cached report
// would let MultiWM force the window below it.
static bool PlacementResizes(HWND hwnd, const RECT& target) {
  RECT current{};
  if (!Platform::Windows::GetWindowFrameRect(hwnd, &current)) return true;
  return std::abs(Layout::RectWidth(current) - Layout::RectWidth(target)) > Model::kPlacementTolerancePx ||
         std::abs(Layout::RectHeight(current) - Layout::RectHeight(target)) > Model::kPlacementTolerancePx;
}

// --- Placing a window under a lease ------------------------------------------

struct LeasedPlacementRequest {
  RECT target{};
  // The lease that holds the window at `target`. None places it unheld: a pin,
  // placed once as it leaves its tile (ADR 0006).
  std::optional<ConformanceLeaseKind> lease;
  bool positionOnly = false;
  bool followAppSize = false;
  // The window's size limits, asked just before (AskSizeLimits). Required when
  // the placement resizes it (PlacementResizes); also taken as the check that
  // the app answers.
  const ConstraintProbeRefresh* limits = nullptr;
  HWND preferredTiledWindow = nullptr;  // Tiled: whom the deadline's arrangement prefers.
  // The lease this placement repairs, which counts the attempt. None for a new
  // placement.
  const ConformanceLease* repairing = nullptr;
  // False for a placement tried before: one that fails schedules no new retry.
  // One that lands is held, also after its first lease ended, as a tile is.
  bool mayRetry = true;
};

struct LeasedPlacementOutcome {
  PlacementObservation observation;
  std::optional<RECT> centeredAppFrame;  // A synchronous app resize can need another move.
  // What the caller does with the window: Float or Forget it when MultiWM may
  // not move it or it is gone. Its lease has ended then.
  Workspace::PlacementAction action = Workspace::PlacementAction::None;
};

// Places `hwnd`, a member of `workspace`, as `request` asks, records the result
// on its record and settles its lease:
//  - placed where asked: a new placement starts a lease, which holds it there,
//    also a window's first one that finds it there already;
//  - not answered, refused, or (a tile) adjusted by the app: the lease retries
//    it at the repair cadence, backing off while the app doesn't answer;
//  - a floating window the app adjusted keeps the app's frame. An app resize
//    during a center-only placement keeps its lease and is centered again;
//  - may not be moved, or gone: the lease ends.
// A window being dragged must not be passed: the caller leaves it alone.
// WM thread only; physical screen pixels. Doesn't save `workspace`.
static LeasedPlacementOutcome PlaceUnderLease(
    Workspace& workspace, HWND hwnd, const LeasedPlacementRequest& request) {
  const WindowRecord* record = workspace.Find(hwnd);
  if (!record) return {.action = Workspace::PlacementAction::Forget};
  // MultiWM never placed it: a new window. Already where it goes (the companion
  // put it there before it showed), it is held there all the same, as the app
  // may still move it to where it last closed. A later placement that moves
  // nothing starts no lease, or a floating window would be held for good.
  const bool firstPlacement = IsRectEmpty(&record->lastRequestedRect);
  if (firstPlacement && !AppFrame::HasCompanionPlacement(hwnd)) {
    AppFrame::Sample sample{{}, GetDpiForWindow(hwnd)};
    if (!record->appFrame && !Platform::Windows::IsSuspendedOrCloaked(hwnd) &&
        Platform::Windows::GetWindowFrameRect(hwnd, &sample.frame) && AppFrame::IsUsefulLaunchFrame(sample)) {
      workspace.ImportAppFrame(hwnd);
      if (!record->appFrame) workspace.ObserveAppFrame(hwnd, sample);
    }
  }
  LeasedPlacementOutcome outcome;
  outcome.observation = g_windowPort.place(
      hwnd, record->canMove, request.target, request.positionOnly,
      request.limits ? &request.limits->fresh : nullptr);
  const PlacementResult result = outcome.observation.result;
  if (result == PlacementResult::Unresponsive) {
    WatchForAnswer(hwnd);
  } else if ((result == PlacementResult::Success || result == PlacementResult::AdjustedByWindow) &&
             outcome.observation.placementIssued) {
    // It answers placements again. One that found it in place sent it nothing,
    // which proves nothing: counting afresh then, a window whose size limits
    // never come in time would be asked again after every answer.
    g_wm.lifecycle.answers.Placed(hwnd);
  }

  unsigned attemptNumber = 0;
  bool leaseRetained = false;
  if (request.repairing) {
    // Every issued repair counts, not only one that lands. It doesn't extend
    // the deadline.
    attemptNumber = request.repairing->attempts + 1;
    leaseRetained = RecordConformanceLeaseAttempt(hwnd, request.repairing->generation, &attemptNumber);
  }
  const RECT& observed = outcome.observation.observed;
  const RECT& before = outcome.observation.before;
  const bool sizeChanged = !IsRectEmpty(&before) && !IsRectEmpty(&observed) &&
                           !SharedGeometry::SameSize(before, observed);
  const bool acceptedAppResize = result == PlacementResult::AdjustedByWindow &&
      request.lease != ConformanceLeaseKind::Tiled && !SharedGeometry::SameSize(request.target, observed) &&
      !Platform::Windows::IsSuspendedOrCloaked(hwnd);

  std::optional<Model::SizeOrigin> origin;
  if (result == PlacementResult::Success) {
    // It has the size asked for, also when it had it before: the companion can
    // give a new window its frame first.
    if (request.lease == ConformanceLeaseKind::Tiled) {
      origin = Model::SizeOrigin::Tile;
    } else if (request.followAppSize) {
      origin = Model::SizeOrigin::App;
    } else if (!request.positionOnly) {
      origin = Model::SizeOrigin::Chosen;
    } else if (sizeChanged) {
      origin = Model::SizeOrigin::App;
    }
  } else if (sizeChanged && acceptedAppResize) {
    origin = Model::SizeOrigin::App;
  } else if (sizeChanged && result == PlacementResult::AdjustedByWindow &&
             request.lease == ConformanceLeaseKind::Tiled) {
    // Resized in answer to its tile, to a size near it (whole text cells, say):
    // still the tile's size, not one the app chose.
    origin = Model::SizeOrigin::Tile;
  }
  outcome.action = workspace.ApplyPlacementObservation(hwnd, outcome.observation, origin);
  if (acceptedAppResize && sizeChanged && !IsRectEmpty(&observed)) {
    workspace.ObserveAppFrame(hwnd, {observed, GetDpiForWindow(hwnd)});
  }
  if (request.repairing) {
    ++Diagnostics::g_runtime.counters.conformanceLeaseRepairs;
    Diagnostics::RecordEvent(
        request.lease == ConformanceLeaseKind::Floating ? L"floating lease reinforced hwnd=%p attempt=%u result=%d"
                                                        : L"conformance lease reinforced hwnd=%p attempt=%u result=%d",
        hwnd, attemptNumber, static_cast<int>(result));
  }

  if (outcome.action != Workspace::PlacementAction::None) {
    CancelConformanceLease(hwnd);
    return outcome;
  }
  if (!request.lease) return outcome;
  const ConformanceLeaseKind kind = *request.lease;
  if (acceptedAppResize && kind == ConformanceLeaseKind::Floating && g_settings.conformanceLeaseMs &&
      request.followAppSize && !IsRectEmpty(&observed)) {
    outcome.centeredAppFrame = SharedGeometry::CenteredRect(
        SharedGeometry::RectCenter(request.target), Layout::RectWidth(observed), Layout::RectHeight(observed));
  }

  if (result == PlacementResult::Success || outcome.centeredAppFrame) {
    const RECT frame = outcome.centeredAppFrame.value_or(request.target);
    const bool needsRepair = outcome.centeredAppFrame && !Layout::RectsNear(observed, frame);
    if (leaseRetained) {
      g_pendingProofs.SettleLeaseFrame(hwnd, request.repairing->generation, frame);
      if (needsRepair) {
        DeferConformanceLeaseRepair(hwnd, request.repairing->generation,
            std::min(request.repairing->expiresAtTickMs, g_leaseClock() + g_settings.conformanceRepairIntervalMs));
      }
    } else if (!request.repairing) {
      ConformanceLease current;
      const bool replacingHold = ReadConformanceLease(hwnd, &current) == ConformanceLeaseReadResult::Active &&
        (current.kind != kind || current.followAppSize != request.followAppSize ||
         !EqualRect(&current.expectedRect, &frame));
      if (outcome.observation.placementIssued || firstPlacement || replacingHold) {
        BeginConformanceLease(hwnd, frame, needsRepair, request.preferredTiledWindow, kind, request.followAppSize);
      }
    }
    return outcome;
  }

  switch (result) {
    case PlacementResult::Success:
      break;
    case PlacementResult::AdjustedByWindow:
      // A floating window's answer to its placement is the app's own frame.
      if (kind == ConformanceLeaseKind::Floating) {
        CancelConformanceLease(hwnd);
        break;
      }
      [[fallthrough]];
    case PlacementResult::Refused:
    case PlacementResult::Unresponsive:
      // The app may already sit at the frame it chose, so no later move of its
      // own will prompt another try: schedule one.
      if (!request.repairing && request.mayRetry) {
        ScheduleLeaseRetry(hwnd, kind, request.target, result, request.preferredTiledWindow, request.followAppSize);
      } else if (leaseRetained) {
        DeferConformanceLeaseRepair(
            hwnd, request.repairing->generation,
            std::min(request.repairing->expiresAtTickMs,
                     g_leaseClock() + ConformanceRetryDelayMs(result, attemptNumber)));
      }
      break;
    case PlacementResult::SuppressedByPhysicalState:
    case PlacementResult::AccessDenied:
    case PlacementResult::Dead:
      break;
  }
  return outcome;
}

} // namespace Placement
