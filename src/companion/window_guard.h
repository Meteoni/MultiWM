// The window guard: a subclass in front of the app's own procedure that places and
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

// The guard is a comctl32 subclass, which stays below a procedure the app installs
// later. Firefox installs its own just after creating its window and answers
// WM_WINDOWPOSCHANGING itself, so the guard goes on just before a window's first show,
// by when that has happened: from the show hooks (show_hooks.h), or for a show by
// another thread or program from WaitForFirstShow. Where the app's still ends up in
// front, SteerOwnMove holds the window.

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
static bool UsesPhysicalCoordinates() {
  return GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) == DPI_AWARENESS_PER_MONITOR_AWARE;
}

static bool CanConvertScreenRect(HWND hwnd) {
  return UsesPhysicalCoordinates() ||
         AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), GetWindowDpiAwarenessContext(hwnd));
}

static std::optional<RECT> ConvertScreenRect(
    HWND hwnd, const RECT& rect, BOOL(WINAPI* convert)(HWND, LPPOINT)) {
  if (UsesPhysicalCoordinates()) return rect;
  if (!CanConvertScreenRect(hwnd)) return std::nullopt;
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
  const bool showing = (position.flags & SWP_SHOWWINDOW) && !IsWindowVisible(hwnd) && hwnd != g_preparedShow;
  // A window minimized to the tray leaves both states at once, which is a show: to
  // MultiWM it can be a new window.
  const bool restoring = (position.flags & kSwpStateChanged) && !showing;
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
    if (placed && (!restoring || IsUnseen(hwnd))) PrepareAppFrameHandoff(hwnd, appRect);
  }
  if (placed) BeginHold(hwnd, *placed, appRect);
}

// A SetWindowPos call by the window's own thread, before Windows makes the move: a
// held window stays where it is even when the guard won't hear of the move, below a
// procedure the app installed after its window was shown (Firefox over its startup
// placeholder) or over another mod's subclass. A guard in front then decides again,
// which changes nothing: the move already asks for the held frame. A show is left to
// the guard, which reads the app's own frame from it.
static void SteerOwnMove(WINDOWPOS& position) {
  const HWND hwnd = position.hwnd;
  if (g_placing || !hwnd || (position.flags & (SWP_NOSENDCHANGING | SWP_HIDEWINDOW)) ||
      GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) {
    return;
  }
  HeldWindow* held = FindHold(hwnd);
  if (!held || hwnd == g_draggedWindow || IsIconic(hwnd) || IsZoomed(hwnd) || !CanConvertScreenRect(hwnd) ||
      ((position.flags & SWP_SHOWWINDOW) && !IsWindowVisible(hwnd))) {
    return;
  }
  SteerHeldMove(*held, position);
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
static LRESULT GuardTitleChange(HWND hwnd, WPARAM wparam, LPARAM lparam) {
  const bool attaching = IsCloakedUwpFrame(hwnd) && !HasTitle(hwnd);
  if (attaching) AppFrame::Forget(hwnd);
  const bool held = FindHold(hwnd) != nullptr;
  const auto matchesBefore = held ? MatchRules(hwnd) : std::vector<SharedRules::RuleMatch>{};
  const LRESULT result = DefSubclassProc(hwnd, WM_SETTEXT, wparam, lparam);
  if (attaching && HasTitle(hwnd) && IsCloakedUwpFrame(hwnd)) PlaceAtPredictedFrame(hwnd, "UWP frame launch");
  if (held) FollowHeldTitle(hwnd, matchesBefore);
  return result;
}

static LRESULT CALLBACK WindowGuard(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, DWORD_PTR) {
  switch (message) {
    case WM_WINDOWPOSCHANGING: {
      const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
      if (lparam) GuardPositionChanging(hwnd, *reinterpret_cast<WINDOWPOS*>(lparam));
      return result;
    }
    case WM_WINDOWPOSCHANGED:
      if (lparam) FollowPositionChanged(hwnd, *reinterpret_cast<const WINDOWPOS*>(lparam));
      break;
    case WM_GETMINMAXINFO: {
      const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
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
      if (!g_placing) return GuardTitleChange(hwnd, wparam, lparam);
      break;
    case WM_STYLECHANGED: {
      const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
      if (!g_placing) ReleaseHoldAfterStyleChange(hwnd);
      return result;
    }
    case WM_NCDESTROY: {
      if (AppFrame::HasCompanionPlacement(hwnd)) AppFrame::Forget(hwnd);
      if (g_draggedWindow == hwnd) g_draggedWindow = nullptr;
      const std::lock_guard lock(g_guardedWindowsMutex);
      g_guardedWindows.erase(hwnd);
      break;
    }
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

static bool CanBeGuarded(HWND hwnd) {
  return !SharedRules::RejectNonTopLevel(hwnd) && !SharedRules::RejectToolOrShellWindow(hwnd) &&
         !IsDesktopSwitcher(hwnd);
}

// --- Waiting for the first show -------------------------------------------------------
//
// Another thread or program can be the first to show a window. Windows tells the
// window's own thread, where a message hook puts the guard on in time to get that very
// message. The hook makes every message the thread sends itself several microseconds
// slower, so a thread has it only while one of its windows waits.
struct WaitingThread {
  HHOOK hook = nullptr;
  std::vector<HWND> windows;
};
static std::mutex g_waitingThreadsMutex;
static std::unordered_map<DWORD, WaitingThread> g_waitingThreads;  // By thread id.
// Threads inside FirstShowHook, which Windhawk doesn't know of, so the mod isn't
// unloaded under them. They still are while the hooks after it run.
static std::atomic<int> g_inFirstShowHook = 0;

// `hwnd`, a window of thread `threadId`, waits no longer. Also drops windows that are
// gone, and with the last one the hook.
static void StopWaitingForShow(DWORD threadId, HWND hwnd) {
  const std::lock_guard lock(g_waitingThreadsMutex);
  const auto it = g_waitingThreads.find(threadId);
  if (it == g_waitingThreads.end()) return;
  std::erase_if(it->second.windows, [&](HWND window) { return window == hwnd || !IsWindow(window); });
  if (!it->second.windows.empty()) return;
  UnhookWindowsHookEx(it->second.hook);
  g_waitingThreads.erase(it);
}

static bool IsWaitingForShow(HWND hwnd) {
  const std::lock_guard lock(g_waitingThreadsMutex);
  const auto it = g_waitingThreads.find(GetCurrentThreadId());
  return it != g_waitingThreads.end() && std::ranges::find(it->second.windows, hwnd) != it->second.windows.end();
}

static LRESULT CALLBACK FirstShowHook(int code, WPARAM wparam, LPARAM lparam) {
  ++g_inFirstShowHook;
  if (code == HC_ACTION) {
    const auto& sent = *reinterpret_cast<const CWPSTRUCT*>(lparam);
    const bool shown = sent.message == WM_SHOWWINDOW ? sent.wParam != 0
                       : sent.message == WM_WINDOWPOSCHANGING && sent.lParam &&
                             (reinterpret_cast<const WINDOWPOS*>(sent.lParam)->flags & SWP_SHOWWINDOW);
    if ((shown || sent.message == WM_NCDESTROY) && IsWaitingForShow(sent.hwnd)) {
      if (shown) AttachWindowGuard(sent.hwnd);
      StopWaitingForShow(GetCurrentThreadId(), sent.hwnd);
    }
  }
  const LRESULT result = CallNextHookEx(nullptr, code, wparam, lparam);
  --g_inFirstShowHook;
  return result;
}

// Puts the guard on `hwnd`, a hidden window of any thread of this process, as it is
// first shown.
static void WaitForFirstShow(HWND hwnd) {
  const DWORD threadId = GetWindowThreadProcessId(hwnd, nullptr);
  if (!threadId || !CanBeGuarded(hwnd)) return;
  StopWaitingForShow(threadId, nullptr);  // The hook of an ended thread with the same id is gone.
  const std::lock_guard lock(g_waitingThreadsMutex);
  WaitingThread& thread = g_waitingThreads[threadId];
  if (!thread.hook) thread.hook = SetWindowsHookExW(WH_CALLWNDPROC, FirstShowHook, nullptr, threadId);
  if (!thread.hook) {
    g_waitingThreads.erase(threadId);
  } else if (std::ranges::find(thread.windows, hwnd) == thread.windows.end()) {
    thread.windows.push_back(hwnd);
  }
}

static void StopWaitingForShows() {
  {
    const std::lock_guard lock(g_waitingThreadsMutex);
    for (const auto& [threadId, thread] : g_waitingThreads) UnhookWindowsHookEx(thread.hook);
    g_waitingThreads.clear();
  }
  while (g_inFirstShowHook) Sleep(1);
}

// `existing`: also a window of another thread, which the subclassing then waits
// on. For windows from before the mod loaded.
static bool AttachWindowGuard(HWND hwnd, bool existing) {
  DWORD processId = 0;
  const DWORD threadId = GetWindowThreadProcessId(hwnd, &processId);
  if (processId != GetCurrentProcessId() || (threadId != GetCurrentThreadId() && !existing)) return false;
  if (FindGuardedWindow(hwnd)) return true;
  if (!CanBeGuarded(hwnd)) return false;
  const bool overridesMinimum = OverridesMinimumSize(hwnd);
  {
    const std::lock_guard lock(g_guardedWindowsMutex);
    const auto [it, added] = g_guardedWindows.try_emplace(hwnd);
    if (!added) return true;
    it->second.overridesMinimum = overridesMinimum;
  }
  if (WindhawkUtils::SetWindowSubclassFromAnyThread(hwnd, WindowGuard, 0)) {
    StopWaitingForShow(threadId, hwnd);
    return true;
  }
  const std::lock_guard lock(g_guardedWindowsMutex);
  g_guardedWindows.erase(hwnd);
  return false;
}

// A resizable window from before the mod loaded. One hidden then is guarded as it is
// next shown: its thread may not be answering messages, which subclassing it waits for.
static BOOL CALLBACK AttachExistingWindowGuard(HWND hwnd, LPARAM) {
  DWORD processId = 0;
  GetWindowThreadProcessId(hwnd, &processId);
  if (processId != GetCurrentProcessId() || !(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME)) return TRUE;
  if (!IsWindowVisible(hwnd)) {
    WaitForFirstShow(hwnd);
  } else if (!IsHungAppWindow(hwnd)) {
    AttachWindowGuard(hwnd, true);
  }
  return TRUE;
}

// Mod unload, once the hooks are gone. Sent without holding the lock, since a
// window may be handling its destruction on its thread.
static void DetachWindowGuards() {
  StopWaitingForShows();
  std::vector<HWND> windows;
  {
    const std::lock_guard lock(g_guardedWindowsMutex);
    for (const auto& [hwnd, window] : g_guardedWindows) windows.push_back(hwnd);
  }
  for (HWND hwnd : windows) {
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (processId == GetCurrentProcessId()) WindhawkUtils::RemoveWindowSubclassFromAnyThread(hwnd, WindowGuard);
  }
  // Each window's thread has left the guard, or looks its hold up again.
  const std::lock_guard lock(g_guardedWindowsMutex);
  g_guardedWindows.clear();
}

}  // namespace Companion
