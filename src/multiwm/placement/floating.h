// Remembered floating geometry and placement policy.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Placement {

static FloatingPlacementHint MakeFloatingPlacementHintFromGesture(
    const MoveSizeGesture& gesture) {
  FloatingPlacementHint hint;
  if (gesture.intent != MoveSizeIntent::Move) return hint;

  hint.intent = FloatingPlacementIntent::PreserveAnchor;
  // Preserve the moved window's final center rather than the mouse pointer. The
  // pointer is usually on the title bar, so centering a repaired window on it
  // would visibly jump away from the user's chosen placement.
  if (gesture.hasRects) {
    hint.anchor = SharedGeometry::RectCenter(gesture.end);
  } else if (gesture.hasDropPoint) {
    hint.anchor = gesture.dropPoint;
  }
  return hint;
}

// Places a floating window at `target` under a floating lease, as a tile is
// placed (PlaceUnderLease); a window being dragged isn't placed. The frame it
// ends up with is remembered, captured at `dpi`. False when it wasn't placed,
// and nothing is remembered; `outResult` then says why, if a placement was
// tried. A window MultiWM may not move stops waiting for one. `limits`: its
// size limits, asked just before for a placement that resizes it.
static bool PlaceFloatingWindow(
    Workspace& workspace, HWND hwnd, UINT dpi, const RECT& target, bool positionOnly,
    PlacementResult* outResult = nullptr, const ConstraintProbeRefresh* limits = nullptr,
    const ConformanceLease* repairing = nullptr, bool followAppSize = false, bool mayRetry = true) {
  const WindowRecord* record = workspace.Find(hwnd);
  // A pin is placed only once, as it leaves its tile; a floating one never.
  if (!record || (record->pinned && record->state != ManageState::Suspended)) return false;
  // The user is dragging or resizing it: placing it now would snap it back
  // mid-gesture. The gesture's end decides where it goes.
  if (Gestures::IsMoveSizeGestureInProgress(hwnd)) return false;
  const bool member = IsFloatingPlacementMember(workspace, *record);
  const LeasedPlacementOutcome placed = PlaceUnderLease(
      workspace, hwnd,
      {.target = target,
       .lease = member ? std::optional{ConformanceLeaseKind::Floating} : std::nullopt,
       .positionOnly = positionOnly,
       .followAppSize = followAppSize,
       .limits = limits,
       .repairing = repairing,
       .mayRetry = mayRetry});
  const PlacementObservation& observation = placed.observation;
  if (outResult) *outResult = observation.result;
  if (observation.result == PlacementResult::AccessDenied) {
    workspace.ClearPendingFloatingPlacement(hwnd);
    return false;
  }
  if (observation.result != PlacementResult::Success &&
      observation.result != PlacementResult::AdjustedByWindow) {
    return false;
  }

  const RECT observed = IsRectEmpty(&observation.observed) ? target : observation.observed;
  workspace.RememberFloatingGeometry(hwnd, observed, dpi);
  ++Diagnostics::g_runtime.counters.floatingGeometryRepairs;
  return true;
}

static std::optional<SharedGeometry::FrameLimits> FloatingFrameLimits(
    WindowConstraints constraints, UINT dpi) {
  if (!constraints.valid || !constraints.dpi) return std::nullopt;
  constraints = Model::RescaleConstraintsToDpi(constraints, dpi);
  return SharedGeometry::FrameLimits{
      constraints.minWidth, constraints.minHeight, constraints.maxWidth, constraints.maxHeight};
}

// Asks `hwnd` for its size limits before a placement that resizes it
// (AskSizeLimits), and returns them as visible-frame sizes at `dpi`: the last
// ones it gave when it doesn't answer now. Pass `answer` to the placement
// (PlaceFloatingWindow's `limits`). The query runs application code.
static std::optional<SharedGeometry::FrameLimits> AskFloatingSizeLimits(
    Workspace& workspace, HWND hwnd, UINT dpi, ConstraintProbeRefresh* answer) {
  *answer = AskSizeLimits(workspace, hwnd);
  if (!workspace.Find(hwnd)) return std::nullopt;
  return FloatingFrameLimits(answer->merged, dpi);
}

// True when `frame`'s size is within `limits`.
static bool FrameWithinLimits(const RECT& frame, const SharedGeometry::FrameLimits& limits) {
  const SIZE size{Layout::RectWidth(frame), Layout::RectHeight(frame)};
  const SIZE fitted = SharedGeometry::ClampSizeToLimits(size, limits);
  return fitted.cx == size.cx && fitted.cy == size.cy;
}

static SIZE FloatingDefaultSizeAtDpi(UINT dpi) {
  return {SharedGeometry::ScaleDip(g_settings.floatingDefaultSizeDip.width, dpi),
          SharedGeometry::ScaleDip(g_settings.floatingDefaultSizeDip.height, dpi)};
}

// What `intent` sizes a floating window by (SharedGeometry::FloatingSizeSource).
static SharedGeometry::FloatingSizeSource FloatingSizeSourceFor(FloatingPlacementIntent intent) {
  switch (intent) {
    case FloatingPlacementIntent::NewWindowCenter:
      return SharedGeometry::FloatingSizeSource::Fallback;
    case FloatingPlacementIntent::RuleFloatedCenter:
      return SharedGeometry::FloatingSizeSource::Own;
    case FloatingPlacementIntent::PassiveRestore:
    case FloatingPlacementIntent::RestoreWorkspaceFrame:
    case FloatingPlacementIntent::RetryFrame:
    case FloatingPlacementIntent::PreserveAnchor:
    case FloatingPlacementIntent::CenterWithFloatingSize:
    case FloatingPlacementIntent::FailureCenter:
      break;
  }
  return SharedGeometry::FloatingSizeSource::Remembered;
}

// Whether the current rules ask to keep the app's size on restore.
static bool RulesPreserveAppSize(HWND hwnd) {
  if (!RuntimeLifecycle::IsAutomaticMode()) return false;
  const WindowRule* rule =
      Platform::Windows::FindMatchingWindowRule(hwnd, WindowRuleTreatment::FloatingPlacementOverride);
  return rule ? rule->preserveFloatingSize : Platform::Windows::ShouldWindowStartFloating(hwnd);
}

// Keep enough of the top edge reachable to drag the window, including a window
// that spans displays. Use native work areas so insets don't count as obstacles.
static bool CanGrabFloatingFrame(const RECT& frame, UINT dpi) {
  const LONG captionHeight = GetSystemMetricsForDpi(SM_CYCAPTION, dpi);
  const LONG gripY = frame.top + std::min(SharedGeometry::Height(frame), captionHeight) / 2;
  struct GripCheck {
    RECT line;
    LONG minimumWidth;
    bool reachable = false;
  } check{{frame.left, gripY, frame.right, gripY + 1},
          std::min(SharedGeometry::Width(frame), 2 * captionHeight)};
  EnumDisplayMonitors(
      nullptr, &check.line,
      [](HMONITOR monitor, HDC, LPRECT, LPARAM parameter) WINAPI -> BOOL {
        auto& grip = *reinterpret_cast<GripCheck*>(parameter);
        MONITORINFO info{sizeof(info)};
        RECT visible{};
        grip.reachable = GetMonitorInfoW(monitor, &info) && IntersectRect(&visible, &grip.line, &info.rcWork) &&
                         SharedGeometry::Width(visible) >= grip.minimumWidth;
        return !grip.reachable;
      },
      reinterpret_cast<LPARAM>(&check));
  return check.reachable;
}

// A lease's deadline gives up a floating placement refused at every retry
// (FinalizeExpiredFloatingLease). Without a lease (leases off, or a retry after
// it ended) nothing would, and each arrangement would send it again: when
// `result` is such a refusal, `hwnd` stops waiting for it. True then.
static bool GiveUpRefusalWithoutLease(Workspace& workspace, HWND hwnd, PlacementResult result) {
  ConformanceLease lease;
  if (result != PlacementResult::Refused ||
      ReadConformanceLease(hwnd, &lease) != ConformanceLeaseReadResult::Missing) {
    return false;
  }
  workspace.ClearPendingFloatingPlacement(hwnd);
  return true;
}

// Where a floating placement puts a window (PlanFloatingTarget).
struct FloatingTarget {
  RECT frame{};
  bool moveOnly = false;       // Only moved: the window keeps its size.
  bool followAppSize = false;  // Its lease keeps the app's size centred where `frame` is.
};

// Plans the floating placement `hint` (not RetryFrame) asks for `hwnd`, a
// window of `workspace` on `monitor`, by the rule both mods share
// (SharedGeometry::PlanFloatingPlacement). A drag keeps the user's drop point;
// a passive restore or a failed tile keeps a remembered frame's center on its
// own monitor. Returning to the Floating layout can reuse a reachable frame
// outside the work area. Other placements are centered on the work area.
// `sizeLimits()` gives the window's size limits as frames at `metrics.dpi`, or
// nothing; it is called only when they apply. Reads the window's frame and
// records the app's frame it learns in `workspace`, but places nothing. No
// value when the size it needs is unknown.
template <class SizeLimits>
static std::optional<FloatingTarget> PlanFloatingTarget(
    Workspace& workspace, HWND hwnd, const FloatingPlacementHint& hint, HMONITOR monitor,
    const Platform::Monitors::WorkspaceMetrics& metrics, SizeLimits&& sizeLimits) {
  const WindowRecord* record = workspace.Find(hwnd);
  if (!record) return std::nullopt;
  const RECT& workArea = metrics.workArea;
  const UINT targetDpi = metrics.dpi;

  SharedGeometry::FloatingRequest request;
  workspace.ImportAppFrame(hwnd);
  request.source = FloatingSizeSourceFor(hint.intent);
  request.workArea = workArea;
  request.canResize = record->canResize;
  request.honorPreserveSize = hint.intent != FloatingPlacementIntent::FailureCenter;
  request.defaultSize = FloatingDefaultSizeAtDpi(targetDpi);
  RECT current{};
  const bool hasCurrent = Platform::Windows::GetWindowFrameRect(hwnd, &current) && !IsRectEmpty(&current);
  const AppFrame::Sample live{current, GetDpiForWindow(hwnd)};
  if (hasCurrent && !IsIconic(hwnd) && record->sizeOrigin == Model::SizeOrigin::App &&
      !AppFrame::HasCompanionPlacement(hwnd) && AppFrame::IsUsefulLaunchFrame(live)) {
    workspace.ObserveAppFrame(hwnd, live);
  }
  if (hasCurrent && !request.canResize) {
    request.current = SIZE{SharedGeometry::Width(current), SharedGeometry::Height(current)};
  } else if (record->appFrame) {
    // Use the physical size the app asked for. The app can supply a different
    // size for the new monitor when it receives the DPI change.
    const RECT& app = record->appFrame->frame;
    request.current = SIZE{SharedGeometry::Width(app), SharedGeometry::Height(app)};
  }
  if (record->hasFloatingRect) {
    const int sourceDpi = static_cast<int>(record->floatingDpi ? record->floatingDpi : 96);
    const int dpi = static_cast<int>(targetDpi);
    request.remembered = SIZE{MulDiv(SharedGeometry::Width(record->floatingRect), dpi, sourceDpi),
                              MulDiv(SharedGeometry::Height(record->floatingRect), dpi, sourceDpi)};
  }
  // A remembered size wins over rules, so they are only looked up when needed.
  const bool usesRules =
      request.source != SharedGeometry::FloatingSizeSource::Remembered || !record->hasFloatingRect;
  if (usesRules && RuntimeLifecycle::IsAutomaticMode()) {
    if (const WindowRule* rule =
            Platform::Windows::FindMatchingWindowRule(hwnd, WindowRuleTreatment::FloatingPlacementOverride)) {
      request.rule = SharedGeometry::ResolveFloatingSizeRule(*rule, workArea, targetDpi);
    }
  }
  const bool restoreWorkspaceFrame = hint.intent == FloatingPlacementIntent::RestoreWorkspaceFrame;
  if (request.source == SharedGeometry::FloatingSizeSource::Own && !request.current) {
    request.source = request.rule && !request.rule->preserveSize ? SharedGeometry::FloatingSizeSource::Fallback
                                                                 : SharedGeometry::FloatingSizeSource::Remembered;
  }
  const bool restoresAppSize = hint.intent == FloatingPlacementIntent::RestoreWorkspaceFrame &&
      record->sizeOrigin == Model::SizeOrigin::App && request.current && RulesPreserveAppSize(hwnd);
  if (restoresAppSize) {
    request.source = SharedGeometry::FloatingSizeSource::Own;
    request.rule.reset();
  }
  std::optional<RECT> savedFrame;
  if (hint.intent == FloatingPlacementIntent::PreserveAnchor) {
    request.center = hint.anchor;
  } else if ((restoreWorkspaceFrame || hint.intent == FloatingPlacementIntent::PassiveRestore ||
              hint.intent == FloatingPlacementIntent::FailureCenter) &&
             record->hasFloatingRect &&
             MonitorFromRect(&record->floatingRect, MONITOR_DEFAULTTONULL) == monitor) {
    const POINT center = SharedGeometry::RectCenter(record->floatingRect);
    if (!restoresAppSize ||
        CanGrabFloatingFrame(SharedGeometry::CenteredRect(center, request.current->cx, request.current->cy), targetDpi)) {
      request.center = center;
    }
    if (restoreWorkspaceFrame && !restoresAppSize && record->floatingDpi == targetDpi &&
        (request.canResize || hasCurrent)) {
      savedFrame = record->floatingRect;
    }
  }

  const std::optional<SharedGeometry::FloatingPlacement> placement =
      SharedGeometry::PlanFloatingPlacement(request);
  if (!placement) return std::nullopt;
  // Fit the app's size limits, asked now (PlacementResizes): SWP_NOSENDCHANGING
  // skips Windows' own clamp, so without this the window is forced past them.
  // Only asked when they apply.
  std::optional<SharedGeometry::FrameLimits> frameLimits;
  const bool restoresAppDimensions = placement->moveOnly && request.canResize &&
                                     PlacementResizes(hwnd, placement->frame);
  if (placement->appliesLimits || restoresAppDimensions) frameLimits = sizeLimits();
  RECT target = frameLimits ? SharedGeometry::FitFloatingPlacementToLimits(*placement, *frameLimits)
                            : placement->frame;
  bool moveOnly = placement->moveOnly && !restoresAppDimensions;
  if (restoresAppDimensions && frameLimits) {
    const SIZE size = SharedGeometry::ClampSizeToLimits(*request.current, *frameLimits);
    target = SharedGeometry::CenteredRect(placement->center, size.cx, size.cy);
  }
  if (savedFrame) {
    SIZE size = request.canResize ? *request.remembered
                                  : SIZE{SharedGeometry::Width(current), SharedGeometry::Height(current)};
    if (frameLimits) size = SharedGeometry::ClampSizeToLimits(size, *frameLimits);
    savedFrame->right = savedFrame->left + size.cx;
    savedFrame->bottom = savedFrame->top + size.cy;
    if (CanGrabFloatingFrame(*savedFrame, targetDpi)) {
      target = *savedFrame;
      moveOnly = !request.canResize;
    }
  }
  return FloatingTarget{target, moveOnly, placement->moveOnly};
}

// Places a floating window as `hint` asks (PlanFloatingTarget). A retry goes
// where its placement went before (RetryFrame).
static bool PlaceFloatingWindowByHint(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd,
    const FloatingPlacementHint& hint, const ConformanceLease* repairing = nullptr) {
  const WindowRecord* record = workspace.Find(hwnd);
  // A hung window shown by its ghost can't be placed (see PlaceTiledWindow);
  // the ghost stays wherever it is, or wherever the user drags it.
  if (!record || !record->canMove || !IsWindow(hwnd) ||
      Platform::Windows::GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None ||
      Platform::Windows::GhostWindowOf(hwnd)) {
    return false;
  }

  HMONITOR monitor = key.ResolveMonitor();
  if (!monitor) return false;

  Platform::Monitors::WorkspaceMetrics metrics;
  if (!Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics)) return false;
  const UINT targetDpi = metrics.dpi;

  if (hint.intent == FloatingPlacementIntent::RetryFrame) {
    RECT target = hint.retryFrame;
    ConstraintProbeRefresh limits;
    const bool resizes = !hint.followAppSize && PlacementResizes(hwnd, target);
    if (hint.followAppSize) {
      RECT current{};
      if (!Platform::Windows::GetWindowFrameRect(hwnd, &current)) return false;
      target = SharedGeometry::CenteredRect(SharedGeometry::RectCenter(target),
                                            SharedGeometry::Width(current), SharedGeometry::Height(current));
    } else if (resizes) {
      const auto frameLimits = AskFloatingSizeLimits(workspace, hwnd, targetDpi, &limits);
      if (frameLimits && !FrameWithinLimits(target, *frameLimits)) {
        workspace.ClearPendingFloatingPlacement(hwnd);
        CancelConformanceLease(hwnd);
        return false;
      }
    }
    PlacementResult result = PlacementResult::SuppressedByPhysicalState;
    const bool placed = PlaceFloatingWindow(workspace, hwnd, targetDpi, target, hint.followAppSize, &result,
                                            resizes ? &limits : nullptr, repairing, hint.followAppSize, false);
    GiveUpRefusalWithoutLease(workspace, hwnd, result);
    return placed;
  }

  ConstraintProbeRefresh limits;
  const ConstraintProbeRefresh* asked = nullptr;
  const std::optional<FloatingTarget> target = PlanFloatingTarget(workspace, hwnd, hint, monitor, metrics, [&] {
    asked = &limits;
    return AskFloatingSizeLimits(workspace, hwnd, targetDpi, &limits);
  });
  if (!target) return false;
  // The window can enter a non-participating physical state while the placement
  // target is being calculated. Never overwrite it.
  if (Platform::Windows::GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None) {
    return false;
  }
  PlacementResult result = PlacementResult::SuppressedByPhysicalState;  // Unless a placement is tried.
  if (PlaceFloatingWindow(workspace, hwnd, targetDpi, target->frame, target->moveOnly, &result, asked, repairing,
                          target->followAppSize, !hint.alreadyAttempted)) return true;
  if (GiveUpRefusalWithoutLease(workspace, hwnd, result)) return false;
  // As for a tile, an app that didn't answer or refused is tried again by the
  // lease (PlaceUnderLease); the window waits for this placement meanwhile.
  const WindowRecord* placed = workspace.Find(hwnd);
  if ((result == PlacementResult::Unresponsive || result == PlacementResult::Refused) && placed &&
      IsFloatingPlacementMember(workspace, *placed)) {
    FloatingPlacementHint retry = hint;
    retry.alreadyAttempted = true;
    workspace.AwaitFloatingPlacement(hwnd, retry);
  }
  return false;
}

// Where PlaceFloatingWindowByHint will put `hwnd`, a window of `trial` on
// `monitor` waiting for `hint`, planned with its cached size limits instead of
// asking the window, so nothing is sent to it. Published to the companion.
// Changes `trial` as the placement would (the app's frame it learns). No value
// for a retry (it goes where it went before), a window MultiWM can't move, or
// a placement whose limits apply but aren't cached.
static std::optional<FloatingTarget> PredictFloatingTarget(
    Workspace& trial, HWND hwnd, const FloatingPlacementHint& hint, HMONITOR monitor,
    const Platform::Monitors::WorkspaceMetrics& metrics) {
  const WindowRecord* record = trial.Find(hwnd);
  if (!record || !record->canMove || hint.intent == FloatingPlacementIntent::RetryFrame) return std::nullopt;
  bool limitsUnknown = false;
  const std::optional<FloatingTarget> target = PlanFloatingTarget(trial, hwnd, hint, monitor, metrics, [&] {
    const auto limits = FloatingFrameLimits(trial.Find(hwnd)->constraints, metrics.dpi);
    limitsUnknown = !limits;
    return limits;
  });
  if (limitsUnknown) return std::nullopt;
  return target;
}

// A floating window's span after one grow (`direction` > 0) or shrink step of
// the step percentage of `areaSpan`. It stays within the window's `minimum` and
// `maximum` (0: none), at least `smallest` and at most `areaSpan`, and never
// moves further outside them.
static LONG StepFloatingSpan(LONG span, LONG areaSpan, LONG minimum, LONG maximum, LONG smallest, int direction) {
  const LONG step = std::max<LONG>(1, MulDiv(areaSpan, static_cast<int>(g_settings.resizeStepPercent), 100));
  const LONG lowest = std::max(smallest, minimum);
  LONG highest = areaSpan;
  if (maximum > 0) highest = std::min(highest, maximum);
  return direction > 0 ? std::max(span, std::min(span + step, highest))
                       : std::min(span, std::max(span - step, lowest));
}

// One grow or shrink step around the current center. Each dimension changes by
// a percentage of the work area's span, within the app and work-area limits.
static std::optional<RECT> PlanFloatingSizeStep(
    const RECT& current, const Platform::Monitors::WorkspaceMetrics& metrics,
    const std::optional<SharedGeometry::FrameLimits>& limits, int direction) {
  const RECT& workArea = metrics.workArea;
  const LONG smallest = SharedGeometry::ScaleDip(100, metrics.dpi);
  const LONG width = Layout::RectWidth(current);
  const LONG height = Layout::RectHeight(current);
  const SharedGeometry::FrameLimits none{};
  const SharedGeometry::FrameLimits& frame = limits ? *limits : none;
  const LONG newWidth =
      StepFloatingSpan(width, Layout::RectWidth(workArea), frame.minWidth, frame.maxWidth, smallest, direction);
  const LONG newHeight =
      StepFloatingSpan(height, Layout::RectHeight(workArea), frame.minHeight, frame.maxHeight, smallest, direction);
  if (newWidth == width && newHeight == height) return std::nullopt;

  return SharedGeometry::ClampToArea(
      SharedGeometry::CenteredRect(SharedGeometry::RectCenter(current), newWidth, newHeight), workArea);
}

// One arrow-key step for a floating frame. A move shifts it by the step
// percentage of the work area toward `direction`. A resize makes it wider
// (Right), narrower (Left), taller (Down) or shorter (Up) by the same step, as
// Grow and Shrink do, keeping its left or top edge. Either way it stays in the
// work area. No value when nothing would change.
static std::optional<RECT> PlanFloatingArrowStep(
    const RECT& current, const Platform::Monitors::WorkspaceMetrics& metrics,
    const std::optional<SharedGeometry::FrameLimits>& limits, Direction direction, bool resize) {
  const bool horizontal = IsHorizontal(direction);
  const LONG areaSpan = horizontal ? Layout::RectWidth(metrics.workArea) : Layout::RectHeight(metrics.workArea);
  RECT target = current;
  if (resize) {
    const SharedGeometry::FrameLimits none{};
    const SharedGeometry::FrameLimits& frame = limits ? *limits : none;
    const LONG span = horizontal ? Layout::RectWidth(current) : Layout::RectHeight(current);
    const LONG newSpan = StepFloatingSpan(span, areaSpan, horizontal ? frame.minWidth : frame.minHeight,
                                          horizontal ? frame.maxWidth : frame.maxHeight,
                                          SharedGeometry::ScaleDip(100, metrics.dpi), IsForward(direction) ? 1 : -1);
    if (horizontal) {
      target.right = target.left + newSpan;
    } else {
      target.bottom = target.top + newSpan;
    }
    target = SharedGeometry::ClampToArea(target, metrics.workArea);
  } else {
    // A move keeps the size; a frame larger than the work area stays at its
    // left or top edge.
    LONG step = std::max<LONG>(1, MulDiv(areaSpan, static_cast<int>(g_settings.resizeStepPercent), 100));
    if (!IsForward(direction)) step = -step;
    OffsetRect(&target, horizontal ? step : 0, horizontal ? 0 : step);
    target = SharedGeometry::MoveInsideArea(target, metrics.workArea);
  }
  if (EqualRect(&target, &current)) return std::nullopt;
  return target;
}

// Plans a floating step from the window's frame, its work area's metrics and
// its size limits (no value for those when it isn't resized).
using FloatingStepPlanner = std::function<std::optional<RECT>(
    const RECT& current, const Platform::Monitors::WorkspaceMetrics& metrics,
    const std::optional<SharedGeometry::FrameLimits>& limits)>;

// How a floating step went: done, nothing to change (at the edge or a size
// limit), or the window couldn't be placed.
enum class StepResult { Done, Unchanged, Failed };

// Places a member of `workspace` sized as a floating window where `plan` says.
// Failed when it can't be moved. One without a resize border is resized too:
// the step is the user's, and it stays within the window's size limits. A step
// the app didn't answer, or refused, is Done: the window waits for the step's
// frame (RetryFrame) and a lease retries it, as for any other floating placement.
static StepResult StepFloatingWindow(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd, bool resizes, const FloatingStepPlanner& plan) {
  const WindowRecord* record = workspace.Find(hwnd);
  if (!record || !record->canMove || !IsWindow(hwnd) ||
      Platform::Windows::GhostWindowOf(hwnd) ||
      Platform::Windows::GetPhysicalSuspensionReason(hwnd) != SuspensionReason::None) {
    return StepResult::Failed;
  }
  HMONITOR monitor = key.ResolveMonitor();
  Platform::Monitors::WorkspaceMetrics metrics;
  RECT current{};
  if (!monitor || !Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics) ||
      !Platform::Windows::GetWindowFrameRect(hwnd, &current)) {
    return StepResult::Failed;
  }

  ConstraintProbeRefresh asked;
  const auto limits = resizes ? AskFloatingSizeLimits(workspace, hwnd, metrics.dpi, &asked) : std::nullopt;
  const auto target = plan(current, metrics, limits);
  if (!target) return StepResult::Unchanged;
  const bool followAppSize = !resizes && record->sizeOrigin == Model::SizeOrigin::App;
  workspace.ClearPendingFloatingPlacement(hwnd);
  PlacementResult result = PlacementResult::SuppressedByPhysicalState;  // Unless a placement is tried.
  if (PlaceFloatingWindow(workspace, hwnd, metrics.dpi, *target, !resizes, &result, resizes ? &asked : nullptr,
                          nullptr, followAppSize)) {
    return StepResult::Done;
  }
  const WindowRecord* placed = workspace.Find(hwnd);
  if ((result != PlacementResult::Unresponsive && result != PlacementResult::Refused) || !placed ||
      !IsFloatingPlacementMember(workspace, *placed)) {
    return StepResult::Failed;
  }
  workspace.AwaitFloatingPlacement(hwnd, {.intent = FloatingPlacementIntent::RetryFrame,
                                          .retryFrame = *target, .followAppSize = followAppSize});
  return StepResult::Done;
}

// False when it can't be placed, or nothing changed.
static bool StepFloatingWindowSize(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd, int direction) {
  return StepFloatingWindow(key, workspace, hwnd, true, [direction](const RECT& current, const auto& metrics,
                                                                    const auto& limits) {
    return PlanFloatingSizeStep(current, metrics, limits, direction);
  }) == StepResult::Done;
}

// One arrow-key move or resize of a floating window (PlanFloatingArrowStep).
static StepResult StepFloatingWindowToward(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd, Direction direction, bool resize) {
  return StepFloatingWindow(key, workspace, hwnd, resize, [direction, resize](const RECT& current, const auto& metrics,
                                                                             const auto& limits) {
    return PlanFloatingArrowStep(current, metrics, limits, direction, resize);
  });
}

// Places a window outside any workspace where `plan` says, on `monitor`'s work
// area. Failed when it can't be moved; one without a resize border is resized
// too (StepFloatingWindow).
static StepResult StepWindowDirectly(HWND hwnd, HMONITOR monitor, bool resizes, const FloatingStepPlanner& plan) {
  const WindowRecord window = Platform::Windows::MakeWindowRecord(hwnd);
  Platform::Monitors::WorkspaceMetrics metrics;
  RECT current{};
  if (!window.canMove || Platform::Windows::GhostWindowOf(hwnd) ||
      !Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics) ||
      !Platform::Windows::GetWindowFrameRect(hwnd, &current)) {
    return StepResult::Failed;
  }

  const WindowConstraints limitsReply = resizes ? Platform::Windows::ProbeWindowConstraints(hwnd) : WindowConstraints{};
  const auto limits = resizes ? FloatingFrameLimits(limitsReply, metrics.dpi) : std::nullopt;
  const std::optional<RECT> target = plan(current, metrics, limits);
  if (!target) return StepResult::Unchanged;
  if (!Platform::Windows::IsSameLiveWindow(hwnd, window.pid)) return StepResult::Failed;

  const PlacementObservation placed = Platform::Windows::PlaceWindowChecked(
      hwnd, window.canMove, *target, !resizes, resizes ? &limitsReply : nullptr);
  if (placed.result != PlacementResult::Success && placed.result != PlacementResult::AdjustedByWindow) {
    return StepResult::Failed;
  }
  // Pins still have records when commands place them directly.
  if (!SharedGeometry::SameSize(placed.before, placed.observed)) {
    const auto origin = resizes && (placed.result == PlacementResult::Success ||
                                   SharedGeometry::SameSize(*target, placed.observed))
        ? Model::SizeOrigin::Chosen : Model::SizeOrigin::App;
    g_workspaces.UpdateEach(g_workspaces.OwnersOf(hwnd), [&](const DesktopMonitorKey&, Workspace& owner) {
      const WindowRecord* record = owner.Find(hwnd);
      return record->pinned && record->pid == window.pid &&
             owner.AcceptSizeChange(hwnd, placed.before, placed.observed, origin);
    });
  }
  return StepResult::Done;
}

// An explicit resize independent of the saved layout. A zero direction
// resets it to the configured floating size at the center of its work area.
static StepResult ResizeWindowDirectly(HWND hwnd, HMONITOR monitor, int direction) {
  return StepWindowDirectly(hwnd, monitor, true, [direction](const RECT& current, const auto& metrics,
                                                             const auto& limits) -> std::optional<RECT> {
    if (direction) return PlanFloatingSizeStep(current, metrics, limits, direction);
    const auto placement = SharedGeometry::PlanFloatingPlacement({
        .workArea = metrics.workArea, .defaultSize = FloatingDefaultSizeAtDpi(metrics.dpi)});
    if (!placement) return std::nullopt;
    return limits ? SharedGeometry::FitFloatingPlacementToLimits(*placement, *limits) : placement->frame;
  });
}

// One arrow-key move or resize of a window outside any workspace.
static StepResult StepWindowDirectlyToward(HWND hwnd, HMONITOR monitor, Direction direction, bool resize) {
  return StepWindowDirectly(hwnd, monitor, resize, [direction, resize](const RECT& current, const auto& metrics,
                                                                      const auto& limits) {
    return PlanFloatingArrowStep(current, metrics, limits, direction, resize);
  });
}

static bool RememberCurrentFloatingGeometry(
    const DesktopMonitorKey& key, Workspace& workspace, HWND hwnd) {
  const WindowRecord* record = workspace.Find(hwnd);
  if (!record) return false;
  if (workspace.Layout() != TileLayout::Floating &&
      record->state != ManageState::Floating) {
    return false;
  }

  HMONITOR monitor = key.ResolveMonitor();
  if (!monitor) return false;

  RECT frame{};
  if (!Platform::Windows::GetDisplayedWindowFrameRect(hwnd, &frame) || frame.right <= frame.left ||
      frame.bottom <= frame.top) {
    return false;
  }
  return workspace.RememberFloatingGeometry(hwnd, frame, Platform::Monitors::GetMonitorEffectiveDpi(monitor));
}

// Remembers where `hwnd` is shown, captured at `dpi`, as its floating frame.
// Nothing for a minimized, maximized, hidden or cloaked window, whose frame
// isn't where it shows, or one whose frame can't be read.
static void RememberShownFrame(Workspace& workspace, HWND hwnd, UINT dpi) {
  RECT frame{};
  if (Platform::Windows::IsSuspendedOrCloaked(hwnd) || !Platform::Windows::GetDisplayedWindowFrameRect(hwnd, &frame)) {
    return;
  }
  workspace.RememberFloatingGeometry(hwnd, frame, dpi);
}

// Leaving the Floating layout: remembers each active member's current frame,
// captured at `dpi`, so returning to the layout restores where the windows
// really were. A frame the app chose, or a keyboard snap, is not recorded
// otherwise. Minimized, maximized, hidden and cloaked members keep theirs.
static void RememberFloatingLayoutFrames(Workspace& workspace, UINT dpi) {
  for (HWND hwnd : workspace.TiledWindows()) {
    if (workspace.Find(hwnd)->sizeOrigin != Model::SizeOrigin::Tile) RememberShownFrame(workspace, hwnd, dpi);
  }
}

// Places each window of the workspace at `key` that waits for a floating
// placement (WindowRecord::pendingFloatingPlacement) and can be placed now,
// clears what it placed and saves the workspace if it tried any. One that
// can't be placed yet (minimized, cloaked or hung) keeps waiting for a later
// arrangement; one that doesn't answer is also retried by its lease
// (PlaceUnderLease); one MultiWM can't move stops waiting.
// Called by ArrangeWorkspace once the layout is settled, so it works on the
// saved workspace.
static void PlaceWindowsAwaitingFloatingPlacement(const DesktopMonitorKey& key) {
  Workspace workspace;
  if (!g_workspaces.Load(key, &workspace)) return;
  bool changed = false;
  for (HWND hwnd : workspace.WindowsAwaitingFloatingPlacement()) {
    const WindowRecord* record = workspace.Find(hwnd);
    if (!record || !record->pendingFloatingPlacement) continue;
    if (!record->canMove) {
      changed |= workspace.ClearPendingFloatingPlacement(hwnd);
      continue;
    }
    if (Platform::Windows::IsSuspendedOrCloaked(hwnd)) continue;
    const FloatingPlacementHint hint = *record->pendingFloatingPlacement;
    ConformanceLease lease;
    const auto* repairing = (record->lastPlacementResult == PlacementResult::Unresponsive ||
                             record->lastPlacementResult == PlacementResult::Refused) &&
                                    ReadConformanceLease(hwnd, &lease) == ConformanceLeaseReadResult::Active &&
                                    lease.kind == ConformanceLeaseKind::Floating ? &lease : nullptr;
    if (PlaceFloatingWindowByHint(key, workspace, hwnd, hint, repairing)) workspace.ClearPendingFloatingPlacement(hwnd);
    changed = true;  // Placed, or its result recorded.
  }
  if (changed) g_workspaces.Save(key, workspace);
}

// Entering the workspace-level Floating layout, by any path (a layout choice,
// a pause, a rollback), is a state restoration, not a per-window float: each
// member with a remembered floating frame waits for it, which arranging the
// workspace applies. One without stays where it is, which is remembered for it
// (captured at `dpi`), so a restore while floating returns it there: centring
// every such window, as a single float does, would stack them. Its tile's size
// is its floating size then, so floating it later leaves it there too. Per-window
// Floating records are already user-positioned and deliberately remain untouched.
static void AwaitRememberedFloatingFrames(Workspace& workspace, UINT dpi) {
  if (workspace.Layout() != TileLayout::Floating) return;
  for (HWND hwnd : workspace.TiledWindows()) {
    const WindowRecord* record = workspace.Find(hwnd);
    if (record && record->hasFloatingRect) {
      workspace.AwaitFloatingPlacement(hwnd, {FloatingPlacementIntent::RestoreWorkspaceFrame});
    } else {
      RememberShownFrame(workspace, hwnd, dpi);
      if (record && record->hasFloatingRect) workspace.KeepSizeWhenFloating(hwnd);
    }
  }
}

} // namespace Placement
