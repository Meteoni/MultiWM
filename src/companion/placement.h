// Places a hidden window at the frame MultiWM will give it: the admission frame
// for an unknown window, or its published restore frame for a suspended member.
// Part of the MultiWM Companion mod; see the include order in src/companion/multiwm-companion.cpp.
//
// One decision when a window is shown or restored; after it, the window is only
// held there until MultiWM's lease on it ends. A window MultiWM already knows
// (say, hidden to the tray, or minimized) uses its own restore frame or a
// destination arrival frame.
// Unknown windows will be admitted as new, so the next slot is right on any show.
// MultiWM stays the authority: a wrong guess costs one move by MultiWM afterwards,
// the same as without the companion.

namespace Companion {

// Set while the companion itself moves a window, so its own calls never re-enter.
static thread_local bool g_placing = false;

// Native placement and minimum-size queries can run application code. Nested
// show calls must pass through until the outer decision and native call finish.
class PlacementScope {
 public:
  PlacementScope() { g_placing = true; }
  ~PlacementScope() { g_placing = false; }
  PlacementScope(const PlacementScope&) = delete;
  PlacementScope& operator=(const PlacementScope&) = delete;
};

using SetWindowPos_t = BOOL(WINAPI*)(HWND, HWND, int, int, int, int, UINT);
// The original NtUserSetWindowPos, filled in when the hook (companion/show_hooks.h)
// is applied; null until then or when win32u doesn't export it.
static SetWindowPos_t g_unhookedSetWindowPos = nullptr;
// The companion's own moves go through the public user32 SetWindowPos, so other
// mods' SetWindowPos hooks see them. Mobile Open Animation, for one, retargets its
// panel when an animating window moves; an unhooked call would leave the panel at
// the old rectangle. The companion's own NtUserSetWindowPos hook passes the call
// through because the caller holds PlacementScope. Tests redirect this pointer.
static SetWindowPos_t g_setWindowPosForOwnMoves = SetWindowPos;

// The process name of the current process: the companion only handles windows
// of its own process, so it never needs OpenProcess.
static std::wstring CurrentProcessName(HWND) {
  // Read as MultiWM reads other processes' names, so process rules match alike.
  static const std::wstring name = SharedRules::ProcessImageFileName(GetCurrentProcess());
  return name;
}

// Switches the calling thread to per-monitor DPI awareness for its lifetime.
// The snapshot is in physical pixels, and so are MultiWM's placements; without
// this, a DPI-unaware app's thread would see and set virtualized coordinates.
class PhysicalCoordinatesScope {
 public:
  PhysicalCoordinatesScope()
      : previous_(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {}
  ~PhysicalCoordinatesScope() {
    if (previous_) SetThreadDpiAwarenessContext(previous_);
  }
  PhysicalCoordinatesScope(const PhysicalCoordinatesScope&) = delete;
  PhysicalCoordinatesScope& operator=(const PhysicalCoordinatesScope&) = delete;

 private:
  DPI_AWARENESS_CONTEXT previous_;
};

// --- Geometry ------------------------------------------------------------------------

using SharedGeometry::Height;
using SharedGeometry::Width;

// DWM's visible frame; hidden windows may have none yet.
static std::optional<RECT> DwmFrameOf(HWND hwnd) {
  RECT frame{};
  if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
      frame.right > frame.left && frame.bottom > frame.top) {
    return frame;
  }
  return std::nullopt;
}

static RECT FrameOf(HWND hwnd, const RECT& windowRect) {
  return DwmFrameOf(hwnd).value_or(windowRect);
}

// The invisible resize borders of `hwnd`, now at `windowRect`. As a window leaves its
// minimized state, DWM doesn't report the bottom one yet (measured on 26320); it is
// as wide as those at the sides.
static RECT BordersOf(HWND hwnd, const RECT& windowRect) {
  RECT borders = SharedGeometry::FrameMargins(windowRect, FrameOf(hwnd, windowRect));
  if (!borders.bottom) borders.bottom = borders.left;
  return borders;
}

// --- Decision -----------------------------------------------------------------------

// Explorer's virtual-desktop switchers. twinui.pcshell creates a new one on
// Explorer's UI thread as each switch starts: VirtualDesktopGestureSwitcher for
// a touchpad swipe, VirtualDesktopHotkeySwitcher for Ctrl+Win+Arrow (measured on
// 26100). Work on it there delays the swipe's finger tracking, and it is no app
// window to place, so the companion turns it away by class before anything else.
static constexpr const wchar_t* kDesktopSwitcherClasses[] = {
    L"VirtualDesktopGestureSwitcher",
    L"VirtualDesktopHotkeySwitcher",
};

static bool IsDesktopSwitcherClass(const wchar_t* className) {
  for (const wchar_t* switcher : kDesktopSwitcherClasses) {
    if (_wcsicmp(className, switcher) == 0) return true;
  }
  return false;
}

static bool IsDesktopSwitcher(HWND hwnd) {
  wchar_t className[32];
  return GetClassNameW(hwnd, className, ARRAYSIZE(className)) && IsDesktopSwitcherClass(className);
}

// Cheap checks that need no snapshot: the structural part of MultiWM's
// WindowCanBeManaged, plus the companion's own limits. Returns nullptr when the
// window is a candidate, else the reason it isn't.
static const char* RejectStructurally(HWND hwnd, bool allowSuspended = false) {
  DWORD processId = 0;
  const DWORD threadId = GetWindowThreadProcessId(hwnd, &processId);
  // Moving another thread's window would wait on that thread mid-show.
  if (processId != GetCurrentProcessId() || threadId != GetCurrentThreadId()) return "not shown by its own thread";
  if (IsDesktopSwitcher(hwnd)) return "virtual desktop switcher";
  if (const char* reason = SharedRules::RejectNonTopLevel(hwnd)) return reason;
  if (!allowSuspended && (GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_MINIMIZE | WS_MAXIMIZE))) {
    return "minimized or maximized";
  }
  if (const char* reason = SharedRules::RejectToolOrShellWindow(hwnd)) return reason;
  if (!IsWindowEnabled(hwnd)) return "disabled";
  return nullptr;
}

// Asks the window for its tracking limits and converts them to frame geometry
// using `margins` (the invisible resize borders). Both admission and restoration
// use this. Caller holds PlacementScope and uses physical coordinates. Returns
// nothing when the callback changed the window's geometry or physical state
// while answering, since the decision would then be about a different window.
static std::optional<SharedGeometry::FrameLimits> QueryFrameLimits(HWND hwnd, UINT dpi, const RECT& margins) {
  RECT before{};
  if (!GetWindowRect(hwnd, &before)) return std::nullopt;
  const bool wasVisible = IsWindowVisible(hwnd) != FALSE;
  const LONG_PTR showState = GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_MINIMIZE | WS_MAXIMIZE);
  // The window answers in its own DPI units even to this per-monitor-aware
  // scope (measured: a DPI-unaware window on a 200% monitor reports half its
  // physical limits). Offer the defaults in those units and scale the reply to
  // `dpi`, the monitor's physical DPI, exactly as MultiWM's probe does.
  const UINT reportedWindowDpi = GetDpiForWindow(hwnd);
  const UINT windowDpi = reportedWindowDpi ? reportedWindowDpi : dpi;
  const SharedGeometry::TrackingDefaults defaults = SharedGeometry::DefaultTrackingLimits(windowDpi);
  MINMAXINFO limits{};
  limits.ptMinTrackSize = defaults.minimum;
  limits.ptMaxTrackSize = defaults.maximum;
  SendMessageW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
  RECT after{};
  if (RejectStructurally(hwnd, true) || !GetWindowRect(hwnd, &after) || !EqualRect(&before, &after) ||
      (IsWindowVisible(hwnd) != FALSE) != wasVisible ||
      (GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_MINIMIZE | WS_MAXIMIZE)) != showState) {
    return std::nullopt;
  }
  // The companion's hint rewrites the app's own resize, which Windows clamps
  // to the system minimum: predict that, not MultiWM's own placement.
  return SharedGeometry::TrackingLimitsToFrame(SharedGeometry::WithSystemMinimumFloor(limits, defaults.minimum),
      defaults.minimum, defaults.maximum, windowDpi, dpi, margins.left + margins.right, margins.top + margins.bottom);
}

// One axis of FitSlotToLimits. `start`/`end` are the slot's edges, `areaStart`/
// `areaEnd` the work area's. Returns false when the minimum is larger than the
// whole work area on this axis.
static bool FitSlotAxis(LONG& start, LONG& end, LONG areaStart, LONG areaEnd, LONG minimum, LONG maximum) {
  const LONG size = end - start;
  // Capped below the slot: MultiWM centres it in its cell (CenterWithinMaximumSizes).
  if (SharedGeometry::CenterWithinMaximumSize(start, end, maximum)) return true;
  if (size >= minimum) return true;
  if (minimum > areaEnd - areaStart) return false;

  // Too small: MultiWM's constrained step takes the space from neighbouring
  // windows, so an edge on the work-area boundary stays and the edges facing
  // other windows move. With neighbours on both sides, MultiWM splits the growth
  // in proportion to their weights; growing from the centre approximates that.
  constexpr LONG kBoundaryTolerancePx = 1;
  const bool atStart = std::abs(start - areaStart) <= kBoundaryTolerancePx;
  const bool atEnd = std::abs(end - areaEnd) <= kBoundaryTolerancePx;
  if (atStart && !atEnd) {
    end = start + minimum;
  } else if (atEnd && !atStart) {
    start = end - minimum;
  } else {
    start -= (minimum - size) / 2;
    end = start + minimum;
  }
  if (start < areaStart) {
    end += areaStart - start;
    start = areaStart;
  }
  if (end > areaEnd) {
    start -= end - areaEnd;
    end = areaEnd;
  }
  return true;
}

static bool FitsMinimum(const RECT& region, const SharedGeometry::FrameLimits& limits) {
  return Width(region) >= limits.minWidth && Height(region) >= limits.minHeight;
}

// Where MultiWM will put a window whose size limits don't match the tiled
// `slot` it was predicted (frames, physical pixels):
//  - larger than its maximum: centred in the slot at the maximum, as MultiWM's
//    planner does, so the hint is exact;
//  - smaller than its minimum: grown at the edges that face other windows, an
//    approximation of MultiWM's constrained step, which MultiWM then refines.
// Returns nothing when the minimum doesn't fit the work area. BSP also
// defers growth to MultiWM, which can search for a split that fits.
static std::optional<RECT> FitSlotToLimits(
    const RECT& slot, const RECT& workArea, const SharedGeometry::FrameLimits& limits, bool allowGrowth) {
  if (!allowGrowth && !FitsMinimum(slot, limits)) return std::nullopt;
  RECT fitted = slot;
  if (!FitSlotAxis(fitted.left, fitted.right, workArea.left, workArea.right, limits.minWidth, limits.maxWidth) ||
      !FitSlotAxis(fitted.top, fitted.bottom, workArea.top, workArea.bottom, limits.minHeight, limits.maxHeight)) {
    return std::nullopt;
  }
  return fitted;
}


// How MultiWM treats the frame PredictFrame returns once it reads the window's
// size limits.
enum class TargetKind {
  Tile,      // A tiled slot, fitted to the limits as FitSlotToLimits does.
  Master,    // A Make master rule's slot: as Tile, but never another BSP arrival tile.
  Float,     // A floating frame, fitted by SharedGeometry::FitFloatingPlacementToLimits.
  KeepSize,  // Only moved; the app keeps its size.
};

// Where MultiWM will centre a new floating window, by the rule both mods share
// (SharedGeometry::PlanFloatingPlacement, as PlaceFloatingWindowByHint uses it):
// sized by `source` from the window's matching size rule (`sizeRule`, may be
// null), its own frame `frame`, and the workspace's default floating frame. A
// Floating Size of "App" is ignored when `ignorePreserveSize` (FailureCenter, for a
// window overflow floats). Nothing when the size it needs is unknown.
static std::optional<SharedGeometry::FloatingPlacement> PredictFloatingPlacement(
    const CompanionAbi::WorkspaceHint& workspace, const CompanionAbi::SnapshotRule* sizeRule, const RECT& frame,
    bool resizable, SharedGeometry::FloatingSizeSource source, bool ignorePreserveSize) {
  SharedGeometry::FloatingRequest request;
  request.source = source;
  request.workArea = workspace.workArea;
  // The published frame is the default size centred and clamped in the work area.
  if (workspace.hasFloatingFrame) {
    request.defaultSize = SIZE{Width(workspace.floatingFrame), Height(workspace.floatingFrame)};
  }
  request.current = SIZE{Width(frame), Height(frame)};
  request.canResize = resizable;
  if (sizeRule) request.rule = SharedGeometry::ResolveFloatingSizeRule(*sizeRule, workspace.workArea, workspace.dpi);
  request.honorPreserveSize = !ignorePreserveSize;
  return SharedGeometry::PlanFloatingPlacement(request);
}

// Where MultiWM places a tiled window arriving on a Floating-layout workspace:
// a passive restore (Placement::PlanFloatingTarget) from the window's own data
// (HintInputs::rememberedFloatingFrame). Its remembered size, scaled to this
// DPI, centred where that frame was when it is on this monitor; without one,
// the default size or what its Floating Size rule `sizeRule` (may be null) says.
// `frame` is the app's frame. Nothing when the size it needs is unknown.
static std::optional<SharedGeometry::FloatingPlacement> PredictFloatingArrival(
    const HintInputs& inputs, const CompanionAbi::SnapshotRule* sizeRule, const RECT& frame) {
  const CompanionAbi::WorkspaceHint& workspace = *inputs.workspace;
  SharedGeometry::FloatingRequest request;
  request.source = SharedGeometry::FloatingSizeSource::Remembered;
  request.workArea = workspace.workArea;
  if (workspace.hasFloatingFrame) {
    request.defaultSize = SIZE{Width(workspace.floatingFrame), Height(workspace.floatingFrame)};
  }
  if (inputs.hasAppFrame) request.current = SIZE{Width(frame), Height(frame)};
  request.canResize = inputs.canResize;
  if (sizeRule) request.rule = SharedGeometry::ResolveFloatingSizeRule(*sizeRule, workspace.workArea, workspace.dpi);
  if (const auto& remembered = inputs.rememberedFloatingFrame) {
    const int dpi = static_cast<int>(workspace.dpi);
    const int source = static_cast<int>(inputs.rememberedFloatingDpi);
    request.remembered = SIZE{MulDiv(Width(*remembered), dpi, source), MulDiv(Height(*remembered), dpi, source)};
    MONITORINFO info{sizeof(info)};
    const HMONITOR monitor = MonitorFromRect(&*remembered, MONITOR_DEFAULTTONULL);
    if (monitor && GetMonitorInfoW(monitor, &info) && EqualRect(&info.rcMonitor, &workspace.monitorRect)) {
      request.center = SharedGeometry::RectCenter(*remembered);
    }
  }
  return SharedGeometry::PlanFloatingPlacement(request);
}

// Why there is no hint, which decides what happens to a window the companion
// is holding when a later show finds none:
//  - Unmanaged: MultiWM won't tile the window as asked (fullscreen, fixed-size,
//    a rule, Manual mode, a float), so the hold ends at the app's own frame;
//  - Undecided: a running MultiWM's snapshot can't say yet (another BSP
//    arrival is unsettled, the snapshot or a measurement is incomplete), and
//    MultiWM will still place the window, so the hold stays.
// A reason not known to be undecided counts as unmanaged, as every one did before.
enum class NoHint { Unmanaged, Undecided };

// True when a rule floats a new window, so MultiWM takes it even without a
// resize border.
static bool FloatedByRule(const std::vector<CompanionAbi::SnapshotRule>& rules, SharedRules::LazyWindowFacts& facts) {
  return SharedRules::FindFirstMatchingRule(rules, WindowRuleTreatment::AlwaysFloating, facts) ||
         SharedRules::FloatsAtDiscovery(rules, facts);
}

// The frame MultiWM will give `hwnd` (currently at `frame`), using its restore
// hint when known or Automatic discovery otherwise, and how MultiWM applies the
// window's size limits to it (`*kind`). `*floating` is the floating placement
// behind a floating frame, which the limits are fitted to. For a tiled slot it
// is the fallback if its minimum turns out larger than the work area and
// MultiWM floats it locally. Returns nothing, with `*reason` set, when MultiWM
// won't manage it or the snapshot can't say where it goes; `*noHint` (optional)
// says which.
static std::optional<RECT> PredictFrame(HWND hwnd, const RECT& frame, const HintInputs& inputs, TargetKind* kind,
                                        std::optional<SharedGeometry::FloatingPlacement>* floating,
                                        const char** reason, NoHint* noHint = nullptr) {
  using namespace CompanionAbi;
  *kind = TargetKind::Tile;
  floating->reset();
  if (noHint) *noHint = NoHint::Unmanaged;
  auto reject = [&](const char* why) -> std::optional<RECT> {
    *reason = why;
    return std::nullopt;
  };
  auto undecided = [&](const char* why) -> std::optional<RECT> {
    if (noHint) *noHint = NoHint::Undecided;
    return reject(why);
  };
  constexpr uint32_t kComplete = kFlagRunning | kFlagRulesComplete | kFlagTrackedComplete;
  if ((inputs.flags & kComplete) != kComplete || !inputs.rules) return undecided("no complete snapshot");
  if (!(inputs.flags & kFlagAutomaticMode)) return reject("Manual mode");
  if (!inputs.workspace) return undecided("no workspace on this monitor");

  const std::vector<SnapshotRule>& rules = *inputs.rules;
  SharedRules::LazyWindowFacts facts(hwnd, CurrentProcessName);
  auto matches = [&](WindowRuleTreatment treatment) {
    return SharedRules::FindFirstMatchingRule(rules, treatment, facts);
  };
  // Regular expressions are only evaluated by MultiWM: a rule that needs one
  // to decide leaves the window undecided.
  auto undecidedFor = [&](WindowRuleTreatment treatment) {
    return std::any_of(rules.begin(), rules.end(), [&](const SnapshotRule& rule) {
      return rule.treatment == treatment && SharedRules::MatchRule(rule, facts) == SharedRules::RuleMatch::Unknown;
    });
  };
  if (matches(WindowRuleTreatment::Exclude)) return reject("excluded by a rule");
  if (undecidedFor(WindowRuleTreatment::Exclude)) return undecided("a regular-expression rule may exclude it");
  const WorkspaceHint& workspace = *inputs.workspace;
  if (inputs.tracked) {
    using CompanionAbi::RestoreFrameKind;
    auto isFloatingFrame = [](const std::optional<RECT>& frame, RestoreFrameKind frameKind) {
      return frame && frameKind != RestoreFrameKind::Tile && Width(*frame) > 0 && Height(*frame) > 0;
    };
    // A floating frame MultiWM published for this show (RestoreWindowHint),
    // already fitted to the window's limits, or centred at the app's size.
    auto publishedFloat = [&](const RECT& published, RestoreFrameKind frameKind, const char* why) -> std::optional<RECT> {
      if (!inputs.restoreFrameMargins || inputs.restoreMarginsDpi != workspace.dpi) {
        return undecided("no current restore border measurement");
      }
      // MultiWM read these from the title as it planned; a title change since
      // doesn't publish again.
      if (SharedRules::AnyRuleUndecided(rules, facts)) return undecided("a regular-expression rule may apply");
      if (CompanionAbi::RuleOrdinal(rules, matches(WindowRuleTreatment::FloatingPlacementOverride)) !=
              inputs.restoreSizeRule ||
          FloatedByRule(rules, facts) != inputs.restoreStartsFloating) {
        return undecided("its rules changed since MultiWM planned its frame");
      }
      SharedGeometry::FloatingPlacement placement;
      placement.moveOnly = frameKind == RestoreFrameKind::FloatingAppSize;
      placement.appliesLimits = !placement.moveOnly;
      placement.center = SharedGeometry::RectCenter(published);
      placement.workArea = workspace.workArea;
      // The app keeps its size: centred there at the size it asks for.
      placement.frame = placement.moveOnly
                            ? SharedGeometry::CenteredRect(placement.center, Width(frame), Height(frame))
                            : published;
      *floating = placement;
      *kind = placement.moveOnly ? TargetKind::KeepSize : TargetKind::Float;
      *reason = why;
      return placement.frame;
    };
    if (inputs.intent == PlacementIntent::KeepFloating) {
      if (isFloatingFrame(inputs.restoreFrame, inputs.restoreKind)) {
        return publishedFloat(*inputs.restoreFrame, inputs.restoreKind, "using MultiWM's waiting floating placement");
      }
      return reject("retaining this window's floating treatment");
    }
    // Always Float follows its match: a title that matches now floats the window.
    if (matches(WindowRuleTreatment::AlwaysFloating)) {
      if (inputs.intent == PlacementIntent::Restore && isFloatingFrame(inputs.alwaysFloatFrame, inputs.alwaysFloatKind)) {
        return publishedFloat(*inputs.alwaysFloatFrame, inputs.alwaysFloatKind,
                              "using MultiWM's frame for an Always Float rule");
      }
      return reject("an Always Float rule now floats it");
    }
    if (undecidedFor(WindowRuleTreatment::AlwaysFloating)) return undecided("a regular-expression rule may float it");
    if (inputs.intent != PlacementIntent::Restore && inputs.intent != PlacementIntent::Arrival) {
      return undecided("known window has no usable ownership or treatment");
    }
    if (workspace.floatingLayout) {
      if (inputs.intent == PlacementIntent::Arrival) {
        // As migration places it (Reconcile::MigrateManagedWindow).
        if (!inputs.floatingArrival) return reject("arrives keeping its frame on a Floating-layout workspace");
        if (!inputs.canResize) return reject("can't resize: left to MultiWM");
        if (!inputs.restoreFrameMargins || inputs.restoreMarginsDpi != workspace.dpi) {
          return undecided("no current restore border measurement");
        }
        // Only a window without a remembered frame is sized by a rule.
        const SnapshotRule* sizeRule = nullptr;
        if (!inputs.rememberedFloatingFrame) {
          if (undecidedFor(WindowRuleTreatment::FloatingPlacementOverride)) {
            return undecided("a regular-expression rule may size it");
          }
          sizeRule = matches(WindowRuleTreatment::FloatingPlacementOverride);
        }
        *floating = PredictFloatingArrival(inputs, sizeRule, frame);
        if (!*floating) return reject("no floating frame for the arrival");
        *kind = (*floating)->moveOnly ? TargetKind::KeepSize : TargetKind::Float;
        *reason = "a floating arrival, placed as MultiWM restores its frame";
        return (*floating)->frame;
      }
      if (isFloatingFrame(inputs.restoreFrame, inputs.restoreKind)) {
        return publishedFloat(*inputs.restoreFrame, inputs.restoreKind, "using MultiWM's floating restore frame");
      }
      return reject("known window's destination uses the Floating layout");
    }
    if (!inputs.restoreFrameMargins || inputs.restoreMarginsDpi != workspace.dpi) {
      return undecided("no current restore border measurement");
    }
    if (inputs.intent == PlacementIntent::Arrival) {
      // Migration retains treatment and uses the same destination insertion as
      // admission. Never rerun opening rules or guess how overflow will route it.
      if (!workspace.hasTiledFrame || workspace.newWindowFloats ||
          Width(workspace.tiledFrame) <= 0 || Height(workspace.tiledFrame) <= 0) {
        return reject("no tiled arrival hint for the destination workspace");
      }
      *reason = "using MultiWM's destination arrival tile";
      return workspace.tiledFrame;
    }
    if (!inputs.restoreFrame || inputs.restoreKind != RestoreFrameKind::Tile || Width(*inputs.restoreFrame) <= 0 ||
        Height(*inputs.restoreFrame) <= 0) {
      return reject("no restore tile for this workspace member");
    }
    *reason = "using MultiWM's restore tile";
    return inputs.restoreFrame;
  }
  if (SharedRules::AnyRuleUndecided(rules, facts)) return undecided("a regular-expression rule may apply");
  // MultiWM runs these as it admits a window whose title changed, or that came
  // to the front, before then: whether they will is unknown here.
  const bool laterAction = std::any_of(rules.begin(), rules.end(), [&](const SnapshotRule& rule) {
    return !IsRuleProperty(rule.treatment) && (rule.events & (kRuleOnTitleChange | kRuleOnFocus)) &&
           SharedRules::RuleMatchesWindow(rule, facts);
  });
  if (laterAction) return undecided("a title-change or focus rule may act on it");
  if (matches(WindowRuleTreatment::InitialPlacement)) return reject("routed by a rule's Move action");
  if (matches(WindowRuleTreatment::Minimize) || matches(WindowRuleTreatment::Close) ||
      matches(WindowRuleTreatment::Maximize)) {
    return reject("a rule minimizes, closes or maximizes it");
  }
  // Promoted before its first arrangement, so its first tile is the master
  // slot. A floating window isn't promoted.
  const bool makeMaster = matches(WindowRuleTreatment::MakeMaster) != nullptr;
  const bool floatingRule = FloatedByRule(rules, facts);
  const bool resizable = (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_SIZEBOX) != 0;
  if (!resizable && !floatingRule) return reject("fixed-size window");

  // Rule-floated windows are centered (RuleFloatedCenter), in every layout: at
  // the size a matching Floating Size names, else at the app's own size
  // without clamping. A window that can't resize keeps its size either way.
  using SharedGeometry::FloatingSizeSource;
  const SnapshotRule* sizeRule = matches(WindowRuleTreatment::FloatingPlacementOverride);
  if (floatingRule) {
    *floating = PredictFloatingPlacement(workspace, sizeRule, frame, resizable, FloatingSizeSource::Own, false);
    if (!*floating) return reject("no frame to centre");
    *kind = (*floating)->moveOnly ? TargetKind::KeepSize : TargetKind::Float;
    if (!(*floating)->moveOnly) *reason = "rule-floated at its size rule's size";
    return (*floating)->frame;
  }

  if (workspace.floatingLayout) {
    // NewWindowCenter: the default size unless a size rule says otherwise.
    *floating = PredictFloatingPlacement(workspace, sizeRule, frame, resizable, FloatingSizeSource::Fallback, false);
    if (!*floating) return reject("no floating default");
    *kind = (*floating)->moveOnly ? TargetKind::KeepSize : TargetKind::Float;
    return (*floating)->frame;
  }

  // FailureCenter uses the default floating size for a new window: where
  // overflow puts a window it floats rather than routes.
  if (inputs.flags & kFlagOverflowCentersFloat) {
    *floating = PredictFloatingPlacement(workspace, sizeRule, frame, resizable, FloatingSizeSource::Fallback, true);
  }
  if (!workspace.hasTiledFrame) {
    if (!workspace.newWindowFloats) return reject("no free tiled slot");
    if (!*floating) return reject("overflow routes the window");
    *kind = TargetKind::Float;
    *reason = "overflow floats it";
    return (*floating)->frame;
  }
  if (makeMaster) {
    if (!workspace.hasMasterFrame) return reject("a rule moves it to the master slot; no master slot hint");
    *kind = TargetKind::Master;
    *reason = "using MultiWM's master slot for a Make master rule";
    return workspace.masterFrame;
  }
  return workspace.tiledFrame;
}

static std::wstring ClassNameOf(HWND hwnd) {
  wchar_t className[128] = L"";
  GetClassNameW(hwnd, className, ARRAYSIZE(className));
  return className;
}

// Windhawk's per-mod logging switch gates this: with logging off, Wh_Log skips
// its arguments, so not even the class name is read.
static void LogDecision(HWND hwnd, const char* path, const char* outcome) {
  Wh_Log(L"%S hwnd=%p class=%s: %S", path, hwnd, ClassNameOf(hwnd).c_str(), outcome);
}

// Where a window whose size is the app's (TargetKind::KeepSize) is centred, at
// whatever size the app gives it. Physical screen pixels.
struct AppSizePlacement {
  POINT center;  // Of its visible frame.
  RECT margins;  // Its resize borders.

  // The window rectangle for the size of `requested`, a window rectangle.
  RECT At(const RECT& requested) const {
    const RECT frame = SharedGeometry::RemoveFrameMargins(requested, margins);
    return SharedGeometry::AddFrameMargins(
        SharedGeometry::CenteredRect(center, Width(frame), Height(frame)), margins);
  }
};

struct PredictedPlacement {
  RECT windowRect;
  std::optional<AppSizePlacement> appSize;  // Set when the app keeps its size.
};

// Where `target`, a frame of `kind` from PredictFrame, ends up once MultiWM
// applies the window's `limits`: tiles by FitSlotToLimits, floating frames by
// the rule both mods share, and a BSP arrival (new, or moved here) in the first
// tile MultiWM tries that fits it. Restores already carry their exact tile. No
// value, with `*reason` and `*why` set, when the companion should give no hint;
// a float MultiWM will fall back to sets `*reason` too.
static std::optional<RECT> FitTargetToLimits(
    const RECT& target, TargetKind kind, const std::optional<SharedGeometry::FloatingPlacement>& floating,
    const HintInputs& inputs, const SharedGeometry::FrameLimits& limits, const char** reason, NoHint* why) {
  const RECT& workArea = inputs.workspace->workArea;
  auto floatLocally = [&](const char* reasonText) -> std::optional<RECT> {
    *reason = reasonText;
    return SharedGeometry::FitFloatingPlacementToLimits(*floating, limits);
  };
  auto noHint = [&](const char* reasonText) -> std::optional<RECT> {
    *reason = reasonText;
    *why = NoHint::Unmanaged;
    return std::nullopt;
  };
  // MultiWM will still tile it once arrangement plans with its limits.
  auto undecided = [&](const char* reasonText) -> std::optional<RECT> {
    *reason = reasonText;
    *why = NoHint::Undecided;
    return std::nullopt;
  };
  if (kind == TargetKind::Float) return SharedGeometry::FitFloatingPlacementToLimits(*floating, limits);
  const bool bspArrival = kind == TargetKind::Tile && inputs.bspArrivals && inputs.bspArrivals->count > 0 &&
                          (!inputs.tracked || inputs.intent == PlacementIntent::Arrival);
  if (bspArrival) {
    using CompanionAbi::BspArrivalChoice;
    BspArrivalChoice choice =
        CompanionAbi::ChooseBspArrivalTile(*inputs.bspArrivals, workArea, limits.minWidth, limits.minHeight);
    if (choice.outcome == BspArrivalChoice::Outcome::Tile) {
      // A capped window is centred in its tile, as MultiWM's planner centres it.
      SharedGeometry::CenterWithinMaximumSize(choice.tile.left, choice.tile.right, limits.maxWidth);
      SharedGeometry::CenterWithinMaximumSize(choice.tile.top, choice.tile.bottom, limits.maxHeight);
      return choice.tile;
    }
    if (choice.outcome == BspArrivalChoice::Outcome::Unknown) return undecided("BSP tile depends on another arrival");
    return floating && !inputs.tracked ? floatLocally("no BSP tile fits: overflow floats it")
                                       : noHint("no BSP tile fits: overflow decides");
  }
  if (const auto fitted = FitSlotToLimits(target, workArea, limits, !inputs.bspLayout)) return fitted;
  if (inputs.bspLayout && FitsMinimum(workArea, limits)) return undecided("BSP tile needs a new layout plan");
  if (floating) return floatLocally("minimum larger than the work area: floats locally");
  return noHint("minimum larger than the work area; no floating hint");
}

static bool IsShellCloaked(HWND hwnd) {
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
         (cloaked & DWM_CLOAKED_SHELL);
}

static bool WasShownCloaked(HWND hwnd);

// Whether `hwnd`, being restored, is on another virtual desktop. Windows
// restores a minimized window there while the shell still cloaks it, and only
// then switches desktops (traced on Discord). A window hidden there and shown
// again comes to the current desktop instead, but the shell uncloaks it only
// later, maybe after the app has restored it too (measured): the cloak alone
// can't tell.
static bool IsRestoredOnOtherDesktop(HWND hwnd) {
  return !WasShownCloaked(hwnd) && IsShellCloaked(hwnd);
}

// Calculates without placing. `proposed` is the app's intended window rectangle
// in physical screen pixels, including resize borders. DWM margins translate
// new windows; known members use the published measured borders and restore tile.
// Caller holds PlacementScope on the window's
// own thread, so application callbacks cannot recursively predict another show.
// `restoring`: the window is leaving its minimized or maximized state. Only a
// window MultiWM knows is placed then, and it may be visible already.
// With no placement, `*noHint` (optional) says whether MultiWM won't tile the
// window as asked or the snapshot can't say yet (NoHint).
static std::optional<PredictedPlacement> PredictWindowPlacement(
    HWND hwnd, const RECT& proposed, const char* path, bool restoring = false, NoHint* noHint = nullptr) {
  NoHint unused = NoHint::Unmanaged;
  NoHint& why = noHint ? *noHint : unused;
  why = NoHint::Unmanaged;
  PhysicalCoordinatesScope physical;
  RECT windowRect{};
  if (!GetWindowRect(hwnd, &windowRect)) return std::nullopt;
  RECT margins = BordersOf(hwnd, windowRect);
  RECT frame = SharedGeometry::RemoveFrameMargins(proposed, margins);

  // The monitor MultiWM will assign: the one holding the frame (GetWindowPhysicalMonitor).
  HMONITOR monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONULL);
  if (!monitor) monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL);
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  if (!monitor || !GetMonitorInfoW(monitor, &monitorInfo)) {
    LogDecision(hwnd, path, "off every monitor");
    return std::nullopt;
  }
  if (SharedGeometry::IsMonitorSized(proposed, monitorInfo.rcMonitor)) {
    LogDecision(hwnd, path, "fullscreen");
    return std::nullopt;
  }

  HintInputs inputs;
  if (!ReadHintInputs(hwnd, monitorInfo.rcMonitor, &inputs, restoring && IsRestoredOnOtherDesktop(hwnd))) {
    if (IsMultiWmRunning()) why = NoHint::Undecided;
    LogDecision(hwnd, path, "no usable snapshot");
    return std::nullopt;
  }
  if (restoring && !inputs.tracked) return std::nullopt;
  // MultiWM already has this window; it places it, not the app's frame.
  if (inputs.tracked && !restoring && IsWindowVisible(hwnd)) {
    why = NoHint::Undecided;
    return std::nullopt;
  }
  // Known members use the borders MultiWM measured while the window was
  // restored: a hidden or minimized window's DWM bounds can be missing or stale.
  // One it hasn't seen restored (minimized since before it started), or not since the
  // display scale changed, uses its own, which are for the monitor and scale it is at.
  const bool ownBordersApply =
      inputs.tracked && inputs.workspace && MonitorFromWindow(hwnd, MONITOR_DEFAULTTONULL) == monitor &&
      (!inputs.restoreFrameMargins ||
       (inputs.restoreMarginsDpi != inputs.workspace->dpi && GetDpiForWindow(hwnd) == inputs.workspace->dpi)) &&
      DwmFrameOf(hwnd);
  if (inputs.tracked && inputs.restoreFrameMargins && !ownBordersApply) {
    margins = *inputs.restoreFrameMargins;
    frame = SharedGeometry::RemoveFrameMargins(proposed, margins);
  } else if (ownBordersApply) {
    inputs.restoreFrameMargins = margins;
    inputs.restoreMarginsDpi = inputs.workspace->dpi;
  }
  TargetKind kind = TargetKind::Tile;
  std::optional<SharedGeometry::FloatingPlacement> floating;
  const char* reason = nullptr;
  const std::optional<RECT> target = PredictFrame(hwnd, frame, inputs, &kind, &floating, &reason, &why);
  if (!target) {
    LogDecision(hwnd, path, reason);
    return std::nullopt;
  }

  // MultiWM predicted the slot without knowing this window's size limits. Apply
  // them the way MultiWM will once it reads them.
  RECT frameTarget = *target;
  if (kind != TargetKind::KeepSize) {
    const UINT dpi = inputs.workspace->dpi ? inputs.workspace->dpi : 96;
    SharedRules::LazyWindowFacts before(hwnd, CurrentProcessName);
    const std::wstring title = before.Title();
    const auto limits = QueryFrameLimits(hwnd, dpi, margins);
    // The window changed while answering, possibly into one MultiWM won't tile.
    if (!limits) {
      if (!RejectStructurally(hwnd)) why = NoHint::Undecided;
      return std::nullopt;
    }
    SharedRules::LazyWindowFacts after(hwnd, CurrentProcessName);
    if (after.Title() != title) {
      why = NoHint::Undecided;
      return std::nullopt;
    }
    const auto fitted = FitTargetToLimits(*target, kind, floating, inputs, *limits, &reason, &why);
    if (!fitted) {
      LogDecision(hwnd, path, reason);
      return std::nullopt;
    }
    frameTarget = *fitted;
  }
  if (MonitorFromRect(&frameTarget, MONITOR_DEFAULTTONULL) != monitor) {
    why = NoHint::Undecided;
    LogDecision(hwnd, path, "prediction changes monitor ownership");
    return std::nullopt;
  }
  if (reason) LogDecision(hwnd, path, reason);
  // The snapshot holds visible frames; SetWindowPos takes the window rectangle,
  // which includes the invisible resize borders.
  const RECT placement = SharedGeometry::AddFrameMargins(frameTarget, margins);
  if (kind != TargetKind::KeepSize) return PredictedPlacement{placement, std::nullopt};
  return PredictedPlacement{placement, AppSizePlacement{floating->center, margins}};
}

// --- Holding -----------------------------------------------------------------------
//
// After the companion places a window at its show, the app may still move it
// before MultiWM gets to it: WeChat restores its pre-hide position 64 ms after
// showing, ApplicationFrameHost the app's last position just before uncloaking
// (traced). MultiWM would move it back, so the move is a visible jump. Until
// MultiWM takes the window over, the app's own moves are kept at the frame the
// companion chose (window_guard.h, SteerHeldMove).
//
// "Taken over" is read from MultiWM itself, never guessed: its snapshot entry
// for the window changes once it has processed the show (WindowFacts), or its
// own placement arrives. Each window has its own hold.
//
// After the takeover, MultiWM holds the window where it placed it for
// Keep Windows in Place (its conformance lease), undoing the app's moves. The
// companion holds it at MultiWM's frame until that lease ends, read from the
// snapshot (TrackedWindowHint::leaseUntilTick), never longer, so those moves
// never show (LibreWolf restores its saved position about 270 ms after
// showing, traced) and MultiWM still judges the window when its lease ends.
// Before the takeover the hold lasts Keep Windows in Place at most, and ends
// once MultiWM won't take the window (Manual mode). With the setting off
// (holdMs zero) it lasts until the takeover and ends there.
//
// A window whose size is the app's is held centred, not at a size: it takes each
// size the app asks for (HoldAtRequestedSize), as MultiWM's lease on it does.
// Its size when placed may not be the app's yet: a spare UWP frame still has its
// own when a launch sets its title, and ApplicationFrameHost sizes it after.
struct HeldWindow {
  HWND hwnd = nullptr;  // Null while the window isn't held.
  RECT windowRect{};  // Physical screen pixels, including resize borders.
  WindowFacts facts;  // MultiWM's view of the window when placed or last taken.
  ULONGLONG placedTick = 0;  // When the companion placed it.
  bool taken = false;        // MultiWM has taken the window.
  ULONGLONG untilTick = 0;   // Once taken: when MultiWM's hold, and so this one, ends.
  // The frame the app last asked for (physical): its creation or show frame, or
  // the move the companion rewrote, then each move the steering held. Where the
  // window goes when the hold ends because MultiWM won't tile it after all, so
  // no request the app made while held is lost. Empty when unknown.
  RECT appRect{};
  // Where to center app sizes. The snapshot decides this once MultiWM has a lease.
  std::optional<AppSizePlacement> appSize;
};

struct GuardedWindow {
  bool overridesMinimum = false;  // minimum_size.h.
  HeldWindow held;
  // Shown from hidden while the shell cloaked it, and not minimized or
  // maximized since: it is coming to the current desktop.
  bool shownCloaked = false;
};

// The windows of this process the guard is on (window_guard.h), and where each
// is held. The lock guards the map. An entry is used only on its window's own
// thread and lives until the window is destroyed; app code can end the hold or
// destroy the window, so look it up again after any call that may run some.
static std::mutex g_guardedWindowsMutex;
static std::unordered_map<HWND, GuardedWindow> g_guardedWindows;

// Puts the guard on `hwnd`. True when it is on, also from before.
static bool AttachWindowGuard(HWND hwnd, bool existing = false);  // window_guard.h.

static GuardedWindow* FindGuardedWindow(HWND hwnd) {
  const std::lock_guard lock(g_guardedWindowsMutex);
  const auto it = g_guardedWindows.find(hwnd);
  return it != g_guardedWindows.end() ? &it->second : nullptr;
}

// The hold on `hwnd`, or nullptr when it isn't held.
static HeldWindow* FindHold(HWND hwnd) {
  GuardedWindow* window = FindGuardedWindow(hwnd);
  return window && window->held.hwnd ? &window->held : nullptr;
}

static bool WasShownCloaked(HWND hwnd) {
  const GuardedWindow* window = FindGuardedWindow(hwnd);
  return window && window->shownCloaked;
}

static bool IsUwpFrame(HWND hwnd) {
  wchar_t className[32];
  return GetClassNameW(hwnd, className, ARRAYSIZE(className)) && wcscmp(className, L"ApplicationFrameWindow") == 0;
}

// Reads the title without sending the window a message.
static bool HasTitle(HWND hwnd) {
  wchar_t first[2];
  return InternalGetWindowText(hwnd, first, ARRAYSIZE(first)) > 0;
}

static void EndHold(HWND hwnd) {
  if (HeldWindow* held = FindHold(hwnd)) *held = {};
}

// The window's owning thread writes this before MultiWM can mistake its tile
// for the app's geometry. The local request also keeps the rollback rectangle.
// A hidden member's borders are the ones MultiWM measured, as in
// PredictWindowPlacement: its DWM bounds can be missing or stale.
static void PublishAppRequest(HWND hwnd, const RECT& request, bool launch = false) {
  PhysicalCoordinatesScope physical;
  RECT live{};
  if (!GetWindowRect(hwnd, &live)) return;
  std::optional<RECT> published;
  if (!IsWindowVisible(hwnd)) published = ReadPublishedFrameMargins(hwnd);
  const RECT margins = published ? *published : BordersOf(hwnd, live);
  const AppFrame::Sample sample{SharedGeometry::RemoveFrameMargins(request, margins), GetDpiForWindow(hwnd)};
  if (!launch || AppFrame::IsUsefulLaunchFrame(sample)) AppFrame::Publish(hwnd, sample);
}

// Whether MultiWM has yet to see the window's own frame, and would take the companion's
// tile for it: a new window, or one minimized or hidden since before MultiWM started.
static bool IsUnseen(HWND hwnd) {
  WindowFacts facts;
  return ReadWindowFacts(hwnd, &facts) &&
         (!facts.entry.hwnd || (!facts.entry.marginsDpi && !facts.entry.hasAppFrame));
}

static void PrepareAppFrameHandoff(HWND hwnd, const RECT& appRect) {
  if (AppFrame::HasCompanionPlacement(hwnd)) return;
  DWORD cloaked = 0;
  const bool reusedFrame = IsUwpFrame(hwnd) &&
      SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked;
  if (!reusedFrame && IsUnseen(hwnd)) PublishAppRequest(hwnd, appRect, true);
  AppFrame::MarkCompanionPlacement(hwnd);
}

// Starts holding `hwnd` at `placed`. A spare UWP frame (no title yet) is not
// held: no app uses it yet, and the launch that takes it places it again
// (window_guard.h).
// `appRect` (physical) is the frame the app asked for (HeldWindow::appRect).
static void BeginHold(HWND hwnd, const PredictedPlacement& placed, const RECT& appRect) {
  WindowFacts facts;
  if ((IsUwpFrame(hwnd) && !HasTitle(hwnd)) || !ReadWindowFacts(hwnd, &facts) ||
      (facts.entry.hwnd && facts.entry.processId != GetCurrentProcessId()) || !AttachWindowGuard(hwnd)) {
    EndHold(hwnd);
    return;
  }
  GuardedWindow* window = FindGuardedWindow(hwnd);
  if (!window) return;
  HeldWindow& held = window->held;
  const ULONGLONG placedTick = held.hwnd && !held.taken ? held.placedTick : GetTickCount64();
  held = {hwnd, placed.windowRect, facts, placedTick, false, 0, appRect, placed.appSize};
}

// The app asked for `requested` (physical) while held: a window whose size is
// the app's is held at that size from now on, centred where it was.
static void HoldAtRequestedSize(HeldWindow& held, const RECT& requested) {
  if (held.appSize) held.windowRect = held.appSize->At(requested);
}

// Whether `now`, the held window's rectangle, is where the hold has it. At the
// app's size, centred at any size counts: a resize is steered again on its way,
// before the window has it.
static bool IsWhereHeld(const HeldWindow& held, const RECT& now) {
  if (EqualRect(&now, &held.windowRect)) return true;
  if (!held.appSize) return false;
  const RECT centred = held.appSize->At(now);
  return EqualRect(&now, &centred) != FALSE;
}

// Adopts the published frame and size policy as one decision.
static bool FollowPublishedSize(HeldWindow& held, const CompanionAbi::TrackedWindowHint& entry) {
  const bool holdAppSize = entry.holdAppSize != 0;
  const bool hasFrame = !IsRectEmpty(&entry.leaseFrame);
  if (!hasFrame && holdAppSize == held.appSize.has_value()) return true;
  PhysicalCoordinatesScope physical;
  RECT current{};
  if (!GetWindowRect(held.hwnd, &current)) return false;
  const RECT frame = FrameOf(held.hwnd, current);
  const RECT margins = SharedGeometry::FrameMargins(current, frame);
  const RECT target = hasFrame ? entry.leaseFrame : frame;
  if (holdAppSize) {
    held.appSize = AppSizePlacement{SharedGeometry::RectCenter(target), margins};
    held.windowRect = held.appSize->At(current);
  } else {
    held.appSize.reset();
    held.windowRect = SharedGeometry::AddFrameMargins(target, margins);
  }
  return true;
}

// Whether the hold goes on, MultiWM's view of the window now being `facts`.
// Unchanged, MultiWM hasn't taken the window yet. Changed, it has, and the
// hold lasts as long as MultiWM's own if it tiles or floats the window: no
// published lease then means it ended. Only a takeover published before its
// lease is held to Keep Windows in Place from the companion's placement, never
// from when the change is seen.
static bool KeepHolding(HeldWindow& held, const WindowFacts& facts) {
  using CompanionAbi::WindowTreatment;
  const ULONGLONG now = GetTickCount64();
  if (facts.entry.hwnd && facts.entry.processId != GetCurrentProcessId()) return false;
  if (!(facts == held.facts)) {
    const WindowTreatment treatment = facts.entry.treatment;
    if (!facts.entry.hwnd || (treatment != WindowTreatment::Tiled && treatment != WindowTreatment::Floating)) {
      return false;
    }
    if (facts.entry.leaseUntilTick && !FollowPublishedSize(held, facts.entry)) return false;
    held.untilTick = facts.entry.leaseUntilTick ? facts.entry.leaseUntilTick
                       : held.taken          ? 0
                                               : held.placedTick + facts.holdMs;
    held.facts = facts;
    held.taken = true;
  }
  if (held.taken) return now < held.untilTick;
  // An untracked window in Manual mode: MultiWM won't take it.
  if (!facts.automatic && !facts.entry.hwnd) return false;
  return !facts.holdMs || now < held.placedTick + facts.holdMs;
}

// MultiWM placed the held window itself: it has taken it, and holds it at
// this frame. Its lease for this placement is published after it: until
// then, the published one if it still runs, else holdMs from now, as MultiWM
// starts it. `resized`: the placement set the size, so it isn't the app's, even
// while the published policy still says so. Caller holds PhysicalCoordinatesScope.
static void FollowMultiWmPlacement(HeldWindow& held, bool resized) {
  const HWND hwnd = held.hwnd;
  WindowFacts facts;
  RECT windowRect{};
  if (IsIconic(hwnd) || IsZoomed(hwnd) || !ReadWindowFacts(hwnd, &facts) || !facts.holdMs ||
      !GetWindowRect(hwnd, &windowRect)) {
    held = {};
    return;
  }
  // The published frame can be the one before this placement, so only the lease's
  // size policy and end are taken from it.
  if (!(facts == held.facts) && facts.entry.leaseUntilTick && !KeepHolding(held, facts)) {
    held = {};
    return;
  }
  if (resized) held.appSize.reset();
  const ULONGLONG now = GetTickCount64();
  // MultiWM put it somewhere else: the app's later sizes are centred there.
  if (held.appSize && !IsWhereHeld(held, windowRect)) {
    held.appSize->center =
        SharedGeometry::RectCenter(SharedGeometry::RemoveFrameMargins(windowRect, held.appSize->margins));
  }
  held.windowRect = windowRect;
  held.facts = facts;
  held.taken = true;
  held.untilTick = facts.entry.leaseUntilTick > now ? facts.entry.leaseUntilTick : now + facts.holdMs;
}

// The app's frame for a window about to be placed at `current`: while it is
// already held, `current` is the companion's frame, so the app's last
// request is kept instead.
static RECT AppFrameBeforePlacing(HWND hwnd, const RECT& current) {
  const HeldWindow* held = FindHold(hwnd);
  return held && !IsRectEmpty(&held->appRect) ? held->appRect : current;
}

// Why MultiWM's discovery will now refuse an untracked held window that
// passed at its show, or nullptr: the parts of WindowCanBeManaged and its
// enabled check that an app can change after showing. A framework window
// created resizable can drop its resize border by its show (PowerToys' WinUI
// overlays, traced); a rule that floats it still lets MultiWM take it. Tracked
// windows tolerate these, as in MultiWM.
static const char* HoldIneligibility(const HeldWindow& held) {
  const HWND hwnd = held.hwnd;
  if (held.facts.entry.hwnd) return nullptr;
  if (!(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_SIZEBOX)) {
    bool complete = false;
    const auto rules = ReadRules(&complete);
    SharedRules::LazyWindowFacts facts(hwnd, CurrentProcessName);
    if (rules && complete && !FloatedByRule(*rules, facts) &&
        std::ranges::none_of(*rules, [&](const auto& rule) {
          return (rule.treatment == WindowRuleTreatment::AlwaysFloating ||
                  rule.treatment == WindowRuleTreatment::DefaultToFloating) &&
                 SharedRules::AppliesAtDiscovery(rule) &&
                 SharedRules::MatchRule(rule, facts) == SharedRules::RuleMatch::Unknown;
        })) return "fixed-size window";
  }
  if (const char* reason = SharedRules::RejectNonTopLevel(hwnd)) return reason;
  if (const char* reason = SharedRules::RejectToolOrShellWindow(hwnd)) return reason;
  if (!IsWindowEnabled(hwnd)) return "disabled";
  return nullptr;
}

// Moves `hwnd`, which the companion moved, to `appRect`, the frame the app last
// asked for, as if the companion had never acted. Callers hold PlacementScope
// and PhysicalCoordinatesScope.
static void MoveToAppFrame(HWND hwnd, const RECT& appRect, const char* path) {
  if (IsRectEmpty(&appRect)) return;
  if (g_setWindowPosForOwnMoves(hwnd, nullptr, appRect.left, appRect.top, Width(appRect), Height(appRect),
                                SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE)) {
    AppFrame::Forget(hwnd);
  }
  LogDecision(hwnd, path, "released the predicted frame: moved to the app's own frame");
}

// Ends the hold on `hwnd` because it turned out ineligible after all (a later show
// found it so, or HoldIneligibility). MultiWM won't tile it, so holding its
// moves would only fight the app: it goes to the app's frame (MoveToAppFrame).
static void ReleaseIneligibleHold(HWND hwnd, const char* path) {
  const HeldWindow* held = FindHold(hwnd);
  if (!held) return;
  const RECT appRect = held->appRect;
  EndHold(hwnd);
  MoveToAppFrame(hwnd, appRect, path);
}

// Used by show and creation hooks that have no geometry arguments to rewrite.
static bool PlaceAtPredictedFrame(HWND hwnd, const char* path, bool retitling = false) {
  // Another thread's window: its guard places it there as the show arrives.
  if (g_placing || !hwnd || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) return false;
  PlacementScope placing;
  PhysicalCoordinatesScope physical;
  RECT current{};
  if (RejectStructurally(hwnd) || !GetWindowRect(hwnd, &current)) {
    ReleaseIneligibleHold(hwnd, path);
    return false;
  }
  const RECT appRect = AppFrameBeforePlacing(hwnd, current);
  // Calls into the window can change its title. Reconsider once on the latest
  // title, then let MultiWM handle a window that keeps changing during placement,
  // back at the app's frame.
  bool moved = false;
  auto stillProvisional = [&] {
    WindowFacts facts;
    const HeldWindow* held = FindHold(hwnd);
    return IsWindow(hwnd) && !IsIconic(hwnd) && !IsZoomed(hwnd) &&
           (!retitling || (held && !held->taken && ReadWindowFacts(hwnd, &facts) && !facts.entry.hwnd));
  };
  for (int attempt = 0; attempt < 2; ++attempt) {
    SharedRules::LazyWindowFacts before(hwnd, CurrentProcessName);
    const std::wstring title = before.Title();
    auto titleChanged = [&] {
      SharedRules::LazyWindowFacts after(hwnd, CurrentProcessName);
      return after.Title() != title;
    };
    NoHint noHint = NoHint::Unmanaged;
    const auto prediction = PredictWindowPlacement(hwnd, appRect, path, false, &noHint);
    if (!stillProvisional()) return false;
    if (titleChanged()) continue;
    if (!prediction) {
      if (noHint == NoHint::Unmanaged) {
        if (moved && !FindHold(hwnd)) {
          MoveToAppFrame(hwnd, appRect, path);
        } else {
          ReleaseIneligibleHold(hwnd, path);
        }
      }
      return false;
    }

    const RECT& placement = prediction->windowRect;
    const HeldWindow* held = FindHold(hwnd);
    if (retitling && !moved && held && EqualRect(&placement, &held->windowRect) &&
        prediction->appSize.has_value() == held->appSize.has_value()) return true;
    PrepareAppFrameHandoff(hwnd, appRect);
    if (!EqualRect(&placement, &current)) {
      UINT flags = SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE;
      if (SharedGeometry::SameSize(placement, current)) flags |= SWP_NOSIZE;
      if (!g_setWindowPosForOwnMoves(hwnd, nullptr, placement.left, placement.top,
                                    Width(placement), Height(placement), flags)) {
        LogDecision(hwnd, path, "SetWindowPos failed");
        return false;
      }
      moved = true;
      if (!stillProvisional() || !GetWindowRect(hwnd, &current)) return false;
      if (titleChanged()) continue;
    }
    BeginHold(hwnd, *prediction, appRect);
    return true;
  }
  if (moved) {
    EndHold(hwnd);
    MoveToAppFrame(hwnd, appRect, path);
  }
  return false;
}

// Which of MultiWM's rules match `hwnd` now, in rule order.
static std::vector<SharedRules::RuleMatch> MatchRules(HWND hwnd) {
  std::vector<SharedRules::RuleMatch> matches;
  if (const auto rules = ReadRules()) {
    SharedRules::LazyWindowFacts facts(hwnd, CurrentProcessName);
    for (const auto& rule : *rules) matches.push_back(SharedRules::MatchRule(rule, facts));
  }
  return matches;
}

// The held window `hwnd` got a new title; `before` is MatchRules under the old
// one. Many apps set their title just after showing. If that changes which rules
// match before MultiWM takes the window, it goes where a window shown with this
// title would: the new prediction, else the frame the app asked for. Otherwise
// an excluded window would keep the tile, and MultiWM would take the tile's size
// for the app's own.
static void FollowHeldTitle(HWND hwnd, const std::vector<SharedRules::RuleMatch>& before) {
  WindowFacts facts;
  auto waitsForMultiWm = [&] {
    const HeldWindow* held = FindHold(hwnd);
    return held && !held->taken && ReadWindowFacts(hwnd, &facts) && !facts.entry.hwnd;
  };
  if (!waitsForMultiWm() || MatchRules(hwnd) == before) return;
  if (IsIconic(hwnd) || IsZoomed(hwnd) || !KeepHolding(*FindHold(hwnd), facts)) {
    EndHold(hwnd);
    return;
  }
  PlaceAtPredictedFrame(hwnd, "title change", true);
}

}  // namespace Companion
