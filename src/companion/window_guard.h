// The window guard: a window procedure in front of the app's own that places and
// holds the window, whoever shows or moves it.
// Part of the MultiWM Companion mod; see the include order in src/companion/multiwm-companion.cpp.
//
// Every show, restore and move of a window, by any call from any thread or
// process, sends it WM_WINDOWPOSCHANGING first, and changing its WINDOWPOS
// changes the move before anyone sees it (measured for each call in
// tests/guard_tests.cpp). So the one decision is made here, after the app's own
// procedure, which may keep the message from DefWindowProc (Firefox) or change
// the position itself. No such message tells of:
//  - a move with SWP_NOSENDCHANGING, which is how MultiWM places windows;
//  - a WS_VISIBLE bit set directly, or by WM_SETREDRAW: neither moves the window,
//    and apps use both to repaint one that is already shown;
//  - UpdateLayeredWindow, whose message says nothing moves. The app draws such a
//    window at the size it gives, so the move is left to MultiWM.

namespace Companion {

// --- Staying in front ---------------------------------------------------------------
//
// An app may install its own procedure after the guard is on, and then never call
// the one before it: Firefox does so just after creating its window, and answers
// WM_WINDOWPOSCHANGING itself. So the guard is no comctl32 subclass, which would end
// up below the app's procedure for good. The hooks below keep it in front: an app
// setting or reading its window's procedure does so with the guard off for the
// moment, so it only ever sees its own. An app that got the guard's address and
// called it as the one before its own would loop forever.

static LRESULT CALLBACK WindowGuard(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

// In 32-bit programs these are SetWindowLong and GetWindowLong, which use LONG.
using WindowLong = decltype(GetWindowLongPtrW(nullptr, 0));
static decltype(&GetWindowLongPtrW) g_unhookedGetWindowLongPtrW = GetWindowLongPtrW;
static decltype(&GetWindowLongPtrA) g_unhookedGetWindowLongPtrA = GetWindowLongPtrA;
static decltype(&SetWindowLongPtrW) g_unhookedSetWindowLongPtrW = SetWindowLongPtrW;
static decltype(&SetWindowLongPtrA) g_unhookedSetWindowLongPtrA = SetWindowLongPtrA;

// Set for good as the mod unloads: no guard goes on, and one that can't come off
// only passes messages on.
static std::atomic<bool> g_guardsStopped = false;

// This thread is changing a window's procedure and holds g_guardedWindowsMutex.
// Another mod's hook may run inside the change: its calls, and any message it
// sends the window, pass through.
static thread_local bool g_changingProcedure = false;

class ProcedureChangeScope {
 public:
  ProcedureChangeScope() : lock_(g_guardedWindowsMutex) { g_changingProcedure = true; }
  ~ProcedureChangeScope() { g_changingProcedure = false; }
  ProcedureChangeScope(const ProcedureChangeScope&) = delete;
  ProcedureChangeScope& operator=(const ProcedureChangeScope&) = delete;

 private:
  std::lock_guard<std::mutex> lock_;
};

// Whichever of the W and A calls sets a procedure decides whether the window takes
// Unicode messages, so each is set and read with its own. Changing one sends the
// window nothing. Callers hold ProcedureChangeScope.
static WNDPROC SetProcedure(HWND hwnd, WNDPROC procedure, bool unicode) {
  const auto set = unicode ? g_unhookedSetWindowLongPtrW : g_unhookedSetWindowLongPtrA;
  return reinterpret_cast<WNDPROC>(set(hwnd, GWLP_WNDPROC, reinterpret_cast<WindowLong>(procedure)));
}

static WNDPROC InstalledProcedure(HWND hwnd, bool unicode) {
  const auto get = unicode ? g_unhookedGetWindowLongPtrW : g_unhookedGetWindowLongPtrA;
  return reinterpret_cast<WNDPROC>(get(hwnd, GWLP_WNDPROC));
}

static bool IsGuardInFront(HWND hwnd, const GuardedWindow& window) {
  return InstalledProcedure(hwnd, window.unicode) == WindowGuard;
}

// Runs an app's `call` on its window's procedure with the guard off, then puts the
// guard in front of what the call left. `call` gets the app's procedure, or nullptr
// when the guard isn't in front: something got past the hooks, and is left alone.
template <typename Call>
static WindowLong WithGuardOff(HWND hwnd, const Call& call) {
  {
    ProcedureChangeScope changing;
    const auto it = g_guardedWindows.find(hwnd);
    if (it != g_guardedWindows.end() && IsGuardInFront(hwnd, it->second)) {
      GuardedWindow& window = it->second;
      SetProcedure(hwnd, window.procedure, window.unicode);
      const WindowLong result = call(window.procedure);
      const DWORD error = GetLastError();
      window.unicode = IsWindowUnicode(hwnd) != FALSE;
      window.procedure = SetProcedure(hwnd, WindowGuard, window.unicode);
      SetLastError(error);
      return result;
    }
  }
  return call(nullptr);
}

static WindowLong GetAppProcedure(HWND hwnd, decltype(&GetWindowLongPtrW) get) {
  return WithGuardOff(hwnd, [&](WNDPROC) { return get(hwnd, GWLP_WNDPROC); });
}

static WindowLong SetAppProcedure(HWND hwnd, WindowLong value, decltype(&SetWindowLongPtrW) set) {
  return WithGuardOff(hwnd, [&](WNDPROC own) {
    // The guard below itself would call itself forever.
    const bool guard = own && reinterpret_cast<WNDPROC>(value) == WindowGuard;
    return set(hwnd, GWLP_WNDPROC, guard ? reinterpret_cast<WindowLong>(own) : value);
  });
}

// Apps call these all the time for other values, so those pass first.
static WindowLong WINAPI GetWindowLongPtrWHook(HWND hwnd, int index) {
  if (index != GWLP_WNDPROC || g_changingProcedure) return g_unhookedGetWindowLongPtrW(hwnd, index);
  return GetAppProcedure(hwnd, g_unhookedGetWindowLongPtrW);
}

static WindowLong WINAPI GetWindowLongPtrAHook(HWND hwnd, int index) {
  if (index != GWLP_WNDPROC || g_changingProcedure) return g_unhookedGetWindowLongPtrA(hwnd, index);
  return GetAppProcedure(hwnd, g_unhookedGetWindowLongPtrA);
}

static WindowLong WINAPI SetWindowLongPtrWHook(HWND hwnd, int index, WindowLong value) {
  if (index != GWLP_WNDPROC || g_changingProcedure) return g_unhookedSetWindowLongPtrW(hwnd, index, value);
  return SetAppProcedure(hwnd, value, g_unhookedSetWindowLongPtrW);
}

static WindowLong WINAPI SetWindowLongPtrAHook(HWND hwnd, int index, WindowLong value) {
  if (index != GWLP_WNDPROC || g_changingProcedure) return g_unhookedSetWindowLongPtrA(hwnd, index, value);
  return SetAppProcedure(hwnd, value, g_unhookedSetWindowLongPtrA);
}

static bool InstallProcedureHooks() {
  bool ok = WindhawkUtils::SetFunctionHook(GetWindowLongPtrW, GetWindowLongPtrWHook, &g_unhookedGetWindowLongPtrW);
  ok &= WindhawkUtils::SetFunctionHook(GetWindowLongPtrA, GetWindowLongPtrAHook, &g_unhookedGetWindowLongPtrA);
  ok &= WindhawkUtils::SetFunctionHook(SetWindowLongPtrW, SetWindowLongPtrWHook, &g_unhookedSetWindowLongPtrW);
  ok &= WindhawkUtils::SetFunctionHook(SetWindowLongPtrA, SetWindowLongPtrAHook, &g_unhookedSetWindowLongPtrA);
  return ok;
}

// The app's procedure for the message the guard was just given.
struct AppProcedure {
  WNDPROC procedure;
  bool unicode;

  LRESULT operator()(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) const {
    return (unicode ? CallWindowProcW : CallWindowProcA)(procedure, hwnd, message, wparam, lparam);
  }
};

static AppProcedure AppProcedureOf(HWND hwnd) {
  std::optional<ProcedureChangeScope> changing;
  if (!g_changingProcedure) changing.emplace();
  if (const auto it = g_guardedWindows.find(hwnd); it != g_guardedWindows.end()) {
    return {it->second.procedure, it->second.unicode};
  }
  // The guard came off while this message was on its way.
  const bool unicode = IsWindowUnicode(hwnd) != FALSE;
  const WNDPROC installed = InstalledProcedure(hwnd, unicode);
  return {installed && installed != WindowGuard ? installed : unicode ? DefWindowProcW : DefWindowProcA, unicode};
}

// --- Placing and holding --------------------------------------------------------------

// Windows sets this WINDOWPOS flag (undocumented, seen as 0x8124 in traces) for
// a minimize, maximize or restore.
constexpr UINT kSwpStateChanged = 0x8000;

// The window whose show this thread's ShowWindow hook has already decided
// (show_hooks.h), so the guard doesn't decide it again.
static thread_local HWND g_preparedShow = nullptr;

// The window of this thread being dragged, from WM_ENTERSIZEMOVE to
// WM_EXITSIZEMOVE. Tools that drag windows themselves send both too (AltSnap),
// with no move loop of Windows' own to ask about. Dragging a maximized window
// loose restores it, so a drag also keeps a restore from being placed.
static thread_local HWND g_draggedWindow = nullptr;

// WINDOWPOS uses the DPI coordinates of the code that reads it. The conversion
// APIs use the window's context, so skip unusual mixed-context calls rather than
// guess. Per-monitor threads already use physical pixels, even for an unaware window.
static std::optional<RECT> ConvertScreenRect(
    HWND hwnd, const RECT& rect, BOOL(WINAPI* convert)(HWND, LPPOINT)) {
  const auto context = GetThreadDpiAwarenessContext();
  if (GetAwarenessFromDpiAwarenessContext(context) == DPI_AWARENESS_PER_MONITOR_AWARE) return rect;
  if (!AreDpiAwarenessContextsEqual(context, GetWindowDpiAwarenessContext(hwnd))) return std::nullopt;
  POINT topLeft{rect.left, rect.top};
  POINT bottomRight{rect.right, rect.bottom};
  if (!convert(hwnd, &topLeft) || !convert(hwnd, &bottomRight)) return std::nullopt;
  return RECT{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
}

// ApplicationFrameHost keeps a spare UWP frame: it creates and shows the next
// frame, still cloaked, whenever an app takes the current one, so that show is
// often minutes before any app uses it. A launch then reuses the spare: it sets
// the title, sometimes moves the frame to where the app last closed, and
// uncloaks it, with no show call. (Traced on Microsoft Store: the jump at launch
// was the spare's stale position or the app's saved one.) Until it uncloaks,
// such a frame counts as not shown yet. MultiWM ignores cloaked windows, so an
// untracked one is still a new window to it.
//
// The launch is recognised by the spare's title going from empty to set. Other
// cloaked frames (an app on another virtual desktop, say) already have a title,
// so their title changes are left alone. ApplicationFrameHost's follow-up move
// to the app's saved position is kept by the hold (placement.h).
static bool IsCloakedUwpFrame(HWND hwnd) {
  if (!IsWindowVisible(hwnd) || !IsUwpFrame(hwnd)) return false;
  DWORD cloaked = 0;
  return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0;
}

// Resolve the app's requested geometry before any hint rewrites WINDOWPOS. A
// move or size alone keeps the other half from `base` (physical) when given,
// else from the window's current frame.
static std::optional<RECT> ProposedPhysicalWindowRect(const WINDOWPOS& position, const RECT* base = nullptr) {
  RECT current{};
  if (position.flags & (SWP_NOMOVE | SWP_NOSIZE)) {
    if (base) {
      const auto logical = ConvertScreenRect(position.hwnd, *base, PhysicalToLogicalPointForPerMonitorDPI);
      if (!logical) return std::nullopt;
      current = *logical;
    } else if (!GetWindowRect(position.hwnd, &current)) {
      return std::nullopt;
    }
  }
  const LONG left = (position.flags & SWP_NOMOVE) ? current.left : position.x;
  const LONG top = (position.flags & SWP_NOMOVE) ? current.top : position.y;
  const LONG width = (position.flags & SWP_NOSIZE) ? Width(current) : position.cx;
  const LONG height = (position.flags & SWP_NOSIZE) ? Height(current) : position.cy;
  return ConvertScreenRect(position.hwnd, {left, top, left + width, top + height},
                           LogicalToPhysicalPointForPerMonitorDPI);
}

// Makes `position` a move and size to `frame` (physical). Unchanged when the
// frame can't be converted.
static void SetWindowPosFrame(WINDOWPOS& position, const RECT& frame) {
  const auto logical = ConvertScreenRect(position.hwnd, frame, PhysicalToLogicalPointForPerMonitorDPI);
  if (!logical) return;
  position.x = logical->left;
  position.y = logical->top;
  position.cx = Width(*logical);
  position.cy = Height(*logical);
  position.flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
}

// Why the hold on a window ends at the app's `requested` frame
// (physical), or nullptr: the window turned ineligible, or the request is its
// monitor's size (fullscreen without maximizing, as MultiWM reads it).
static const char* HoldReleaseForRequest(const HeldWindow& held, const std::optional<RECT>& requested) {
  if (const char* reason = HoldIneligibility(held)) return reason;
  if (!requested) return nullptr;
  PhysicalCoordinatesScope physical;
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  const HMONITOR monitor = MonitorFromRect(&*requested, MONITOR_DEFAULTTONEAREST);
  const bool fullscreen = monitor && GetMonitorInfoW(monitor, &monitorInfo) &&
                          SharedGeometry::IsMonitorSized(*requested, monitorInfo.rcMonitor);
  return fullscreen ? "fullscreen" : nullptr;
}

// A style change alone moves nothing, so a held window that turned
// ineligible would sit in a tile MultiWM won't keep: release it now.
static void ReleaseHoldAfterStyleChange(HWND hwnd) {
  const HeldWindow* held = FindHold(hwnd);
  const char* reason = held ? HoldIneligibility(*held) : nullptr;
  if (!reason) return;
  PlacementScope placing;
  PhysicalCoordinatesScope physical;
  LogDecision(hwnd, "WM_STYLECHANGED", reason);
  ReleaseIneligibleHold(hwnd, "WM_STYLECHANGED");
}

// Keeps a held window (placement.h) at its frame, or only centred when its size
// is the app's, `position` being the move asked for. The hold ends:
//  - when MultiWM has taken the window (its snapshot entry changed, or its own
//    placement arrived: FollowPositionChanged) and its lease on the window has
//    ended (placement.h, KeepHolding);
//  - before the takeover, after holdMs, or once MultiWM won't take the window;
//  - when the user drags the window, or it is minimized, maximized, hidden or
//    destroyed (WindowGuard). Who asks for a move says nothing: an app moves
//    itself while handling another program's message (a tray click), and while
//    MultiWM's lease runs only a drag is the user's (docs/KNOWN_ISSUES.md);
//  - when an untracked window turns ineligible (HoldIneligibility), or the
//    app asks for fullscreen (its whole monitor, maximized or not). The window
//    then gets the frame the app last asked for, which the hold had replaced;
//  - when a new title makes the window ineligible (FollowHeldTitle).
// From then on MultiWM handles the app's moves as before. Each request is read
// against the app's last one, not the held frame: an app that sizes a window to
// its monitor in two steps (move, then size) asks for the whole monitor.
static void SteerHeldMove(HeldWindow& held, WINDOWPOS& position) {
  if ((position.flags & (SWP_NOMOVE | SWP_NOSIZE)) == (SWP_NOMOVE | SWP_NOSIZE)) return;  // Z-order, activation.
  const HWND hwnd = position.hwnd;
  WindowFacts facts = held.facts;
  if ((!ReadWindowFacts(hwnd, &facts) && !IsMultiWmRunning()) || !KeepHolding(held, facts)) {
    held = {};
    return;
  }
  const RECT appRect = held.appRect;
  const auto requested = ProposedPhysicalWindowRect(position, IsRectEmpty(&appRect) ? nullptr : &appRect);
  if (const char* release = HoldReleaseForRequest(held, requested)) {
    if (!held.taken) AppFrame::Forget(hwnd);
    held = {};
    // This move becomes the app's whole request, including what the hold kept.
    if (requested) SetWindowPosFrame(position, *requested);
    LogDecision(hwnd, "move", release);
    LogDecision(hwnd, "move", "released the predicted frame: moved to the app's own frame");
    return;
  }
  const bool keepLiveSize = held.appSize && (position.flags & SWP_NOSIZE);
  // A request for the held frame leaves the app's earlier one standing.
  const bool newRequest = requested && !EqualRect(&*requested, &held.windowRect);
  if (newRequest) {
    held.appRect = *requested;
    if (!(position.flags & SWP_NOSIZE)) HoldAtRequestedSize(held, *requested);
    if (!keepLiveSize && (!(position.flags & SWP_NOSIZE) || AppFrame::Read(hwnd))) PublishAppRequest(hwnd, *requested);
  }
  if (keepLiveSize) {
    PhysicalCoordinatesScope physical;
    RECT live{};
    if (!GetWindowRect(hwnd, &live)) return;
    HoldAtRequestedSize(held, live);
    if (newRequest && AppFrame::Read(hwnd)) {
      held.appRect.right = held.appRect.left + Width(live);
      held.appRect.bottom = held.appRect.top + Height(live);
      PublishAppRequest(hwnd, held.appRect);
    }
  }
  const auto target = ConvertScreenRect(hwnd, held.windowRect, PhysicalToLogicalPointForPerMonitorDPI);
  if (!target) {
    held = {};
    return;
  }
  position.x = target->left;
  position.y = target->top;
  position.cx = Width(*target);
  position.cy = Height(*target);
  position.flags &= ~SWP_NOMOVE;
  if (!keepLiveSize) position.flags &= ~SWP_NOSIZE;
  LogDecision(hwnd, "move", held.taken ? "held where MultiWM placed it"
                                       : "held at the companion's frame until MultiWM takes the window");
}

// Rewrites a show or restore to where MultiWM will place the window. Caller
// holds PlacementScope. Returns the placement to hold when there is a hint, with
// the app's request it replaced in `*appRect`.
static std::optional<PredictedPlacement> AdjustPositionForHint(WINDOWPOS& position, bool restoring, RECT* appRect) {
  const HWND hwnd = position.hwnd;
  const char* path = restoring ? "restore" : "show";
  // A held window's frame is the companion's; its app's is the last request.
  const HeldWindow* before = FindHold(hwnd);
  const bool useHeld = before && !IsRectEmpty(&before->appRect);
  const RECT heldApp = useHeld ? before->appRect : RECT{};
  const bool keepLiveSize = useHeld && before->appSize && (position.flags & SWP_NOSIZE);
  auto proposed = ProposedPhysicalWindowRect(position, useHeld ? &heldApp : nullptr);
  if (!proposed) return std::nullopt;
  *appRect = *proposed;
  if (keepLiveSize) {
    const auto live = ProposedPhysicalWindowRect(position);
    if (!live) return std::nullopt;
    proposed->right = proposed->left + Width(*live);
    proposed->bottom = proposed->top + Height(*live);
  }
  NoHint noHint = NoHint::Unmanaged;
  const auto prediction = PredictWindowPlacement(hwnd, *proposed, path, restoring, &noHint);
  const auto target = prediction ? ConvertScreenRect(hwnd, prediction->windowRect,
                                                     PhysicalToLogicalPointForPerMonitorDPI) : std::nullopt;
  if (target) {
    position.x = target->left;
    position.y = target->top;
    position.flags &= ~SWP_NOMOVE;
    if (!prediction->appSize) {
      position.cx = Width(*target);
      position.cy = Height(*target);
      position.flags &= ~SWP_NOSIZE;
    }
    LogDecision(hwnd, path, "using MultiWM's predicted placement");
    // appSize: the prediction is centred at the requested size, so exact too.
    return prediction;
  }
  // A held window this show finds ineligible gets the app's whole request,
  // including what the hold kept from it. One the snapshot can't place yet
  // stays held, with the request remembered for a later release.
  HeldWindow* held = FindHold(hwnd);
  if (prediction || !held) return std::nullopt;
  if (noHint == NoHint::Undecided) {
    held->appRect = *appRect;
    if (!(position.flags & SWP_NOSIZE) || AppFrame::Read(hwnd)) PublishAppRequest(hwnd, *proposed);
    if (keepLiveSize || !(position.flags & SWP_NOSIZE)) HoldAtRequestedSize(*held, *proposed);
    SetWindowPosFrame(position, held->windowRect);
    if (keepLiveSize) position.flags |= SWP_NOSIZE;
    LogDecision(hwnd, path, "no hint yet: kept at the held frame");
  } else {
    if (!held->taken) AppFrame::Forget(hwnd);
    EndHold(hwnd);
    SetWindowPosFrame(position, *appRect);
  }
  return std::nullopt;
}

// Keeps GuardedWindow::shownCloaked, for IsRestoredOnOtherDesktop.
static void NoteShowState(HWND hwnd, const WINDOWPOS& position) {
  const bool shown = (position.flags & SWP_SHOWWINDOW) && !IsWindowVisible(hwnd);
  if (!shown && (!(position.flags & kSwpStateChanged) || (!IsIconic(hwnd) && !IsZoomed(hwnd)))) return;
  if (GuardedWindow* window = FindGuardedWindow(hwnd)) window->shownCloaked = shown && IsShellCloaked(hwnd);
}

// WM_WINDOWPOSCHANGING, after the app's own procedure: places a window that is
// being shown or restored, and keeps a held one where it is.
static void GuardPositionChanging(HWND hwnd, WINDOWPOS& position) {
  if (position.hwnd != hwnd) return;
  NoteShowState(hwnd, position);
  if (g_placing) return;
  const bool restoring = (position.flags & kSwpStateChanged) != 0;
  const bool showing = (position.flags & SWP_SHOWWINDOW) && !IsWindowVisible(hwnd) && hwnd != g_preparedShow;
  if (!restoring && !showing && !FindHold(hwnd)) return;
  // Windows changes the state before it sends this, so a window going to
  // minimized or maximized already is.
  if (hwnd == g_draggedWindow || (position.flags & SWP_HIDEWINDOW) || IsIconic(hwnd) || IsZoomed(hwnd)) {
    EndHold(hwnd);
    return;
  }
  if (restoring) EndHold(hwnd);
  if ((!restoring && !showing) || RejectStructurally(hwnd)) {
    if (HeldWindow* held = FindHold(hwnd)) SteerHeldMove(*held, position);
    return;
  }
  RECT appRect{};
  std::optional<PredictedPlacement> placed;
  {
    PlacementScope placing;
    placed = AdjustPositionForHint(position, restoring, &appRect);
    if (placed && !restoring) PrepareAppFrameHandoff(hwnd, appRect);
  }
  if (placed) BeginHold(hwnd, *placed, appRect);
}

// WM_WINDOWPOSCHANGED of a held window. MultiWM places windows with
// SWP_NOSENDCHANGING, which skips the steering: the held frame moves to where it
// put the window (with holdMs zero, that ends the hold). Of the app's own moves
// only the size it was given matters, when the size is its own.
static void FollowPositionChanged(HWND hwnd, const WINDOWPOS& position) {
  HeldWindow* held = FindHold(hwnd);
  if (g_placing || !held || position.hwnd != hwnd) return;
  PhysicalCoordinatesScope physical;
  if (!(position.flags & SWP_NOSENDCHANGING)) {
    RECT live{};
    if (held->appSize && !(position.flags & SWP_NOSIZE) && GetWindowRect(hwnd, &live) &&
        !SharedGeometry::SameSize(live, held->windowRect)) {
      held->appRect.right = held->appRect.left + Width(live);
      held->appRect.bottom = held->appRect.top + Height(live);
      HoldAtRequestedSize(*held, live);
      PublishAppRequest(hwnd, held->appRect);
    }
    return;
  }
  if (position.flags & (SWP_HIDEWINDOW | kSwpStateChanged)) {
    EndHold(hwnd);
  } else if ((position.flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
    FollowMultiWmPlacement(*held, !(position.flags & SWP_NOSIZE));
  } else if (!held->facts.holdMs) {
    EndHold(hwnd);  // Any outside change ends the hold.
  }
}

// WM_SETTEXT: an app may be taking a spare UWP frame, which is placed once its
// title is set (so title rules match), and a held window's rules may change.
static LRESULT GuardTitleChange(const AppProcedure& app, HWND hwnd, WPARAM wparam, LPARAM lparam) {
  const bool attaching = IsCloakedUwpFrame(hwnd) && !HasTitle(hwnd);
  if (attaching) AppFrame::Forget(hwnd);
  const bool held = FindHold(hwnd) != nullptr;
  const auto matchesBefore = held ? MatchRules(hwnd) : std::vector<SharedRules::RuleMatch>{};
  const LRESULT result = app(hwnd, WM_SETTEXT, wparam, lparam);
  if (attaching && HasTitle(hwnd) && IsCloakedUwpFrame(hwnd)) PlaceAtPredictedFrame(hwnd, "UWP frame launch");
  if (held) FollowHeldTitle(hwnd, matchesBefore);
  return result;
}

static LRESULT CALLBACK WindowGuard(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  const AppProcedure app = AppProcedureOf(hwnd);
  if (g_guardsStopped || g_changingProcedure) return app(hwnd, message, wparam, lparam);
  switch (message) {
    case WM_WINDOWPOSCHANGING: {
      const LRESULT result = app(hwnd, message, wparam, lparam);
      if (lparam) GuardPositionChanging(hwnd, *reinterpret_cast<WINDOWPOS*>(lparam));
      return result;
    }
    case WM_WINDOWPOSCHANGED:
      if (lparam) FollowPositionChanged(hwnd, *reinterpret_cast<const WINDOWPOS*>(lparam));
      break;
    case WM_GETMINMAXINFO: {
      const LRESULT result = app(hwnd, message, wparam, lparam);
      const GuardedWindow* window = FindGuardedWindow(hwnd);
      if (lparam && window && window->overridesMinimum && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME)) {
        reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = SharedGeometry::kUnrestrictedMinimumTrackSize;
      }
      return result;
    }
    case WM_ENTERSIZEMOVE:
      g_draggedWindow = hwnd;
      EndHold(hwnd);
      break;
    case WM_EXITSIZEMOVE:
      g_draggedWindow = nullptr;
      break;
    case WM_SETTEXT:
      if (!g_placing) return GuardTitleChange(app, hwnd, wparam, lparam);
      break;
    case WM_STYLECHANGED: {
      const LRESULT result = app(hwnd, message, wparam, lparam);
      if (!g_placing) ReleaseHoldAfterStyleChange(hwnd);
      return result;
    }
    case WM_NCDESTROY: {
      if (AppFrame::HasCompanionPlacement(hwnd)) AppFrame::Forget(hwnd);
      if (g_draggedWindow == hwnd) g_draggedWindow = nullptr;
      // Off first: apps take their own procedure off as they handle this.
      ProcedureChangeScope changing;
      if (const auto it = g_guardedWindows.find(hwnd); it != g_guardedWindows.end()) {
        if (IsGuardInFront(hwnd, it->second)) SetProcedure(hwnd, app.procedure, app.unicode);
        g_guardedWindows.erase(it);
      }
      break;
    }
  }
  return app(hwnd, message, wparam, lparam);
}

// `existing`: also a window of another thread. For windows from before the mod
// loaded.
static bool AttachWindowGuard(HWND hwnd, bool existing) {
  DWORD processId = 0;
  const DWORD threadId = GetWindowThreadProcessId(hwnd, &processId);
  if (processId != GetCurrentProcessId() || (threadId != GetCurrentThreadId() && !existing)) return false;
  if (FindGuardedWindow(hwnd)) return true;
  if (SharedRules::RejectNonTopLevel(hwnd) || SharedRules::RejectToolOrShellWindow(hwnd) || IsDesktopSwitcher(hwnd)) {
    return false;
  }
  const bool overridesMinimum = OverridesMinimumSize(hwnd);
  ProcedureChangeScope changing;
  if (g_guardsStopped) return false;
  const auto [it, added] = g_guardedWindows.try_emplace(hwnd);
  if (!added) return true;
  // A message that reaches the guard on another thread waits for the lock, so
  // the entry is complete by then.
  GuardedWindow& window = it->second;
  window.overridesMinimum = overridesMinimum;
  window.unicode = IsWindowUnicode(hwnd) != FALSE;
  window.procedure = SetProcedure(hwnd, WindowGuard, window.unicode);
  if (window.procedure) return true;
  g_guardedWindows.erase(it);
  return false;
}

// A resizable window from before the mod loaded. One hidden then is guarded as
// its own thread next shows it (show_hooks.h).
static BOOL CALLBACK AttachExistingWindowGuard(HWND hwnd, LPARAM) {
  DWORD processId = 0;
  GetWindowThreadProcessId(hwnd, &processId);
  if (processId == GetCurrentProcessId() && IsWindowVisible(hwnd) &&
      (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME)) {
    AttachWindowGuard(hwnd, true);
  }
  return TRUE;
}

// Mod unload, while the procedure hooks still keep the guards in front, so each
// can come off. Windhawk then waits until no thread runs the mod's code.
static void DetachWindowGuards() {
  std::vector<HWND> detached;
  bool buried = false;
  {
    ProcedureChangeScope changing;
    g_guardsStopped = true;
    for (const auto& [hwnd, window] : g_guardedWindows) {
      if (IsGuardInFront(hwnd, window)) {
        SetProcedure(hwnd, window.procedure, window.unicode);
        detached.push_back(hwnd);
      } else if (IsWindow(hwnd)) {
        buried = true;
      }
    }
  }
  if (buried) {
    // Something past the hooks calls the guard as the procedure before its own.
    // Unloading would leave it calling freed memory, so this DLL stays loaded,
    // passing messages on.
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       reinterpret_cast<LPCWSTR>(WindowGuard), &module);
    Wh_Log(L"A window guard couldn't be taken off; the mod's code stays loaded in this program");
  }
  // A message already on its way to a guard has reached it once this one has. A
  // hung window handles none.
  constexpr UINT kFlushTimeoutMs = 1000;
  for (HWND hwnd : detached) SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, kFlushTimeoutMs, nullptr);
  const std::lock_guard lock(g_guardedWindowsMutex);
  for (HWND hwnd : detached) g_guardedWindows.erase(hwnd);
}

}  // namespace Companion
