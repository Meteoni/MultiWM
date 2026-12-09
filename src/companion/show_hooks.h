// Hooks on the ways a top-level window becomes visible.
// Part of the MultiWM Companion mod; see the include order in src/companion/multiwm-companion.cpp.
//
// The same show paths Window Centralizer and Mobile Open Animation cover: the
// win32u entry points (user32 and the dialog manager call them directly, so
// hooking ShowWindow alone misses most dialogs), deferred positioning,
// SetWindowPlacement (shows inside the kernel) and visible creation.

namespace Companion {

using NtUserShowWindow_t = BOOL(WINAPI*)(HWND, int);
using NtUserMoveWindow_t = BOOL(WINAPI*)(HWND, int, int, int, int, BOOL);
static NtUserMoveWindow_t g_unhookedMoveWindow = nullptr;
static NtUserShowWindow_t g_unhookedShowWindow = nullptr;
static NtUserShowWindow_t g_unhookedShowWindowAsync = nullptr;
static decltype(&DeferWindowPos) g_unhookedDeferWindowPos = nullptr;
static decltype(&CreateWindowExW) g_unhookedCreateWindowExW = nullptr;
static decltype(&CreateWindowExA) g_unhookedCreateWindowExA = nullptr;
static decltype(&DefWindowProcW) g_unhookedDefWindowProcW = nullptr;
static decltype(&DefWindowProcA) g_unhookedDefWindowProcA = nullptr;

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

// Calls that need a hint: a hidden window's show.
static bool NeedsPositionHint(HWND hwnd, UINT flags) {
  return (flags & SWP_SHOWWINDOW) && !IsWindowVisible(hwnd);
}

// True for a WM_SETTEXT that may be an app taking a spare UWP frame. Read
// before the title changes.
static bool MayAttachUwpFrame(HWND hwnd, UINT message) {
  return message == WM_SETTEXT && !g_placing && IsCloakedUwpFrame(hwnd) && !HasTitle(hwnd);
}

// After the title is set (so title rules match): place the frame at the current
// prediction, which also starts holding it.
static void PlaceAttachingUwpFrame(HWND hwnd) {
  if (HasTitle(hwnd) && IsCloakedUwpFrame(hwnd)) PlaceAtPredictedFrame(hwnd, "UWP frame launch");
}

// Windows sets this WINDOWPOS flag (undocumented, seen as 0x8124 in traces) for
// a minimize, maximize or restore.
constexpr UINT kSwpStateChanged = 0x8000;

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
static const char* HoldReleaseForRequest(HWND hwnd, const std::optional<RECT>& requested) {
  if (const char* reason = HoldIneligibility(hwnd)) return reason;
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
  const char* reason = HoldIneligibility(hwnd);
  if (!reason) return;
  PlacementScope placing;
  PhysicalCoordinatesScope physical;
  LogDecision(hwnd, "WM_STYLECHANGED", reason);
  ReleaseIneligibleHold(hwnd, "WM_STYLECHANGED");
}

// Steers one move of the held window `hwnd`, `position` as the app asked
// (SteerHeldWindow says when the hold ends). `path` names the caller in logs.
static void SteerHeldMove(HWND hwnd, WINDOWPOS& position, bool fromOtherThread, const char* path) {
  if ((position.flags & (SWP_NOMOVE | SWP_NOSIZE)) == (SWP_NOMOVE | SWP_NOSIZE) &&
      !(position.flags & SWP_HIDEWINDOW)) {
    return;  // Z-order or activation only.
  }
  GUITHREADINFO gui{sizeof(gui)};
  WindowFacts facts = g_held.facts;
  if (fromOtherThread || (position.flags & (SWP_HIDEWINDOW | kSwpStateChanged)) || IsIconic(hwnd) ||
      IsZoomed(hwnd) || (GetGUIThreadInfo(GetCurrentThreadId(), &gui) && (gui.flags & GUI_INMOVESIZE)) ||
      (!ReadWindowFacts(hwnd, &facts) && !IsMultiWmRunning()) || !KeepHolding(facts)) {
    EndHold();
    return;
  }
  // Once taken, a frame other than the held one is MultiWM's placement. Seen
  // here for apps that keep WM_WINDOWPOSCHANGED from DefWindowProc (Firefox).
  if (g_held.taken && IsRectEmpty(&g_held.facts.entry.leaseFrame)) {
    PhysicalCoordinatesScope physical;
    RECT now{};
    if (GetWindowRect(hwnd, &now) && !IsWhereHeld(now)) FollowMultiWmPlacement(hwnd, false);
    if (!g_held.hwnd) return;
  }
  const RECT appRect = g_held.appRect;
  const auto requested = ProposedPhysicalWindowRect(position, IsRectEmpty(&appRect) ? nullptr : &appRect);
  if (const char* release = HoldReleaseForRequest(hwnd, requested)) {
    if (!g_held.taken) AppFrame::Forget(hwnd);
    EndHold();
    // This move becomes the app's whole request, including what the hold kept.
    if (requested) SetWindowPosFrame(position, *requested);
    LogDecision(hwnd, path, release);
    LogDecision(hwnd, path, "released the predicted frame: moved to the app's own frame");
    return;
  }
  // A request for the held frame is one already steered (a DeferWindowPos
  // batch arriving), not the app's own: keep the app's.
  const bool keepLiveSize = g_held.appSize && (position.flags & SWP_NOSIZE);
  const bool newRequest = requested && !EqualRect(&*requested, &g_held.windowRect);
  if (newRequest) {
    g_held.appRect = *requested;
    if (!(position.flags & SWP_NOSIZE)) HoldAtRequestedSize(*requested);
    if (!keepLiveSize && (!(position.flags & SWP_NOSIZE) || AppFrame::Read(hwnd))) PublishAppRequest(hwnd, *requested);
  }
  if (keepLiveSize) {
    PhysicalCoordinatesScope physical;
    RECT live{};
    if (!GetWindowRect(hwnd, &live)) return;
    HoldAtRequestedSize(live);
    if (newRequest && AppFrame::Read(hwnd)) {
      g_held.appRect.right = g_held.appRect.left + Width(live);
      g_held.appRect.bottom = g_held.appRect.top + Height(live);
      PublishAppRequest(hwnd, g_held.appRect);
    }
  }
  const auto target = ConvertScreenRect(hwnd, g_held.windowRect, PhysicalToLogicalPointForPerMonitorDPI);
  if (!target) {
    EndHold();
    return;
  }
  position.x = target->left;
  position.y = target->top;
  position.cx = Width(*target);
  position.cy = Height(*target);
  position.flags &= ~SWP_NOMOVE;
  if (!keepLiveSize) position.flags &= ~SWP_NOSIZE;
  LogDecision(hwnd, path, g_held.taken ? "held where MultiWM placed it"
                                           : "held at the companion's frame until MultiWM takes the window");
}

// Keeps a held window (placement.h) at the companion's frame, or only centred
// when its size is the app's. Every
// positioning call (SetWindowPos, MoveWindow, SetWindowPlacement, the end of a
// DeferWindowPos batch) sends WM_WINDOWPOSCHANGING, and changing its WINDOWPOS
// changes the move (documented), so this one place covers them all. Runs before
// DefWindowProc, after the window's own procedure. Firefox handles both
// WM_WINDOWPOS messages without DefWindowProc, so the hooks on those calls
// steer them as they are made too (SetWindowPosHook, MoveWindowHook,
// DeferWindowPosHook, SetWindowPlacementHook). The hold ends:
//  - when MultiWM has taken the window (its snapshot entry changed, or its own
//    placement arrived: WM_WINDOWPOSCHANGED from another thread; MultiWM uses
//    SWP_NOSENDCHANGING, so its moves never reach the steering) and its lease
//    on the window has ended (placement.h, KeepHolding). Each outside
//    placement (taken as MultiWM's) moves the held frame to where it put the
//    window; with holdMs zero, it ends the hold;
//  - before the takeover, after holdMs, or once MultiWM won't take the window;
//  - when the app's thread is not the one asking, the user moves or resizes
//    it, or it is minimized, maximized, hidden or destroyed;
//  - when an untracked window turns ineligible (HoldIneligibility), or the
//    app asks for fullscreen (its whole monitor, maximized or not). The window
//    then gets the frame the app last asked for, which the hold had replaced;
//  - when a new title makes the window ineligible (FollowHeldTitle).
// From then on MultiWM handles the app's moves as before. Each request is read
// against the app's last one, not the held frame: an app that sizes a window to
// its monitor in two steps (move, then size) asks for the whole monitor.
static void SteerHeldWindow(HWND hwnd, UINT message, LPARAM lparam) {
  if (!hwnd || hwnd != g_held.hwnd || g_placing) return;
  if (message == WM_NCDESTROY) {
    EndHold();
    return;
  }
  if (message == WM_STYLECHANGED) {
    ReleaseHoldAfterStyleChange(hwnd);
    return;
  }
  if (message != WM_WINDOWPOSCHANGING && message != WM_WINDOWPOSCHANGED) return;
  auto* position = reinterpret_cast<WINDOWPOS*>(lparam);
  if (!position || position->hwnd != hwnd) return;
  const bool fromOtherThread = InSendMessageEx(nullptr) != ISMEX_NOSEND;
  if (message == WM_WINDOWPOSCHANGED) {
    if (!fromOtherThread && !(position->flags & SWP_NOSENDCHANGING)) {
      if (g_held.appSize && !(position->flags & SWP_NOSIZE)) {
        PhysicalCoordinatesScope physical;
        RECT live{};
        if (GetWindowRect(hwnd, &live) && !SharedGeometry::SameSize(live, g_held.windowRect)) {
          g_held.appRect.right = g_held.appRect.left + Width(live);
          g_held.appRect.bottom = g_held.appRect.top + Height(live);
          HoldAtRequestedSize(live);
          PublishAppRequest(hwnd, g_held.appRect);
        }
      }
      return;
    }
    if (position->flags & (SWP_HIDEWINDOW | kSwpStateChanged)) {
      EndHold();
    } else if ((position->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE)) {
      PhysicalCoordinatesScope physical;
      FollowMultiWmPlacement(hwnd, !(position->flags & SWP_NOSIZE));
    } else if (!g_held.facts.holdMs) {
      EndHold();  // As before holdMs: any outside change ends the hold.
    }
    return;
  }
  SteerHeldMove(hwnd, *position, fromOtherThread, "WM_WINDOWPOSCHANGING");
}

// ShowWindow and ShowWindowAsync: a restore of a minimized or maximized member
// is prepared first; a hidden window being shown restored is placed while still
// hidden. `show` is the original entry point, read at call time because Windhawk
// fills it in after the hooks are applied. `path` names the call in logs.
// Structural eligibility rejects cross-thread windows (an async show from another
// thread) before any native probe.
static BOOL ShowWithHint(NtUserShowWindow_t show, HWND hwnd, int command, const char* path,
                         const char* restorePath) {
  if (IsMinimumSizeOverrideOn() && command != SW_HIDE && !IsWindowVisible(hwnd)) AttachMinimumSizeOverride(hwnd);
  if (PrepareRestorePlacement(hwnd, command, restorePath)) {
    PlacementScope placing;
    return show(hwnd, command);
  }
  if (hwnd && IsRestoredShowCommand(command) && !IsWindowVisible(hwnd)) PlaceAtPredictedFrame(hwnd, path);
  return show(hwnd, command);
}

static BOOL WINAPI ShowWindowHook(HWND hwnd, int command) {
  return ShowWithHint(g_unhookedShowWindow, hwnd, command, "ShowWindow", "ShowWindow restore");
}

static BOOL WINAPI ShowWindowAsyncHook(HWND hwnd, int command) {
  return ShowWithHint(g_unhookedShowWindowAsync, hwnd, command, "ShowWindowAsync", "ShowWindowAsync restore");
}

// DefWindowProcW and DefWindowProcA: default SC_RESTORE handling restores a
// member into its tile; every message passes through the hold and UWP-frame
// checks. `defWindowProc` is the original, read at call time.
static LRESULT DefWindowProcWithHint(
    decltype(&DefWindowProcW) defWindowProc, HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_SYSCOMMAND && (wparam & 0xFFF0) == SC_RESTORE &&
      PrepareRestorePlacement(hwnd, SW_RESTORE, "SC_RESTORE")) {
    PlacementScope placing;
    return defWindowProc(hwnd, message, wparam, lparam);
  }
  SteerHeldWindow(hwnd, message, lparam);
  const bool attaching = MayAttachUwpFrame(hwnd, message);
  if (attaching || (message == WM_NCDESTROY && hwnd && AppFrame::HasCompanionPlacement(hwnd))) AppFrame::Forget(hwnd);
  const bool retitling = message == WM_SETTEXT && !g_placing && hwnd && hwnd == g_held.hwnd;
  const auto matchesBefore = retitling ? MatchRules(hwnd) : std::vector<SharedRules::RuleMatch>{};
  const LRESULT result = defWindowProc(hwnd, message, wparam, lparam);
  if (attaching) PlaceAttachingUwpFrame(hwnd);
  if (retitling) FollowHeldTitle(hwnd, matchesBefore);
  return result;
}

static LRESULT WINAPI DefWindowProcWHook(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  return DefWindowProcWithHint(g_unhookedDefWindowProcW, hwnd, message, wparam, lparam);
}

static LRESULT WINAPI DefWindowProcAHook(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  return DefWindowProcWithHint(g_unhookedDefWindowProcA, hwnd, message, wparam, lparam);
}

// Both immediate and deferred placement take the same geometry. Rewrite it
// without committing a move; a deferred batch must remain deferred. Callers
// hold PlacementScope through the original API call to prevent nested hints.
// Returns the placement to hold when the hint placed the window, with the
// app's request it replaced in `*appRect`.
static std::optional<PredictedPlacement> AdjustPositionForHint(WINDOWPOS& position, const char* path, RECT* appRect) {
  const HWND hwnd = position.hwnd;
  // A held window's frame is the companion's; its app's is the last request.
  const bool held = hwnd == g_held.hwnd && !IsRectEmpty(&g_held.appRect);
  const RECT heldApp = g_held.appRect;
  if (auto proposed = ProposedPhysicalWindowRect(position, held ? &heldApp : nullptr)) {
    *appRect = *proposed;
    const bool keepLiveSize = held && g_held.appSize && (position.flags & SWP_NOSIZE);
    if (keepLiveSize) {
      const auto live = ProposedPhysicalWindowRect(position);
      if (!live) return std::nullopt;
      proposed->right = proposed->left + Width(*live);
      proposed->bottom = proposed->top + Height(*live);
    }
    NoHint noHint = NoHint::Unmanaged;
    const auto prediction = PredictWindowPlacement(hwnd, *proposed, path, &noHint);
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
    if (!prediction && hwnd == g_held.hwnd) {
      if (noHint == NoHint::Undecided) {
        g_held.appRect = *appRect;
        if (!(position.flags & SWP_NOSIZE) || AppFrame::Read(hwnd)) PublishAppRequest(hwnd, *proposed);
        if (keepLiveSize || !(position.flags & SWP_NOSIZE)) HoldAtRequestedSize(*proposed);
        SetWindowPosFrame(position, g_held.windowRect);
        if (keepLiveSize) position.flags |= SWP_NOSIZE;
        LogDecision(hwnd, path, "no hint yet: kept at the held frame");
      } else {
        if (!g_held.taken) AppFrame::Forget(hwnd);
        EndHold();
        SetWindowPosFrame(position, *appRect);
      }
    }
  }
  return std::nullopt;
}

static BOOL WINAPI SetWindowPosHook(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
  // The held window's own move (g_held is this thread's), steered before the
  // app's procedure, which may keep WM_WINDOWPOSCHANGING from DefWindowProc.
  // One that passes it on is steered there again (SteerHeldWindow), after the
  // procedure, which may have changed the position: no PlacementScope here.
  if (!g_placing && hwnd && hwnd == g_held.hwnd && !NeedsPositionHint(hwnd, flags)) {
    WINDOWPOS position{hwnd, after, x, y, cx, cy, flags};
    SteerHeldMove(hwnd, position, false, "SetWindowPos");
    return g_unhookedSetWindowPos(hwnd, after, position.x, position.y, position.cx, position.cy, position.flags);
  }
  if (g_placing || !hwnd || !NeedsPositionHint(hwnd, flags) || RejectStructurally(hwnd)) {
    return g_unhookedSetWindowPos(hwnd, after, x, y, cx, cy, flags);
  }
  AttachMinimumSizeOverride(hwnd);
  BOOL result = FALSE;
  std::optional<PredictedPlacement> holdAt;
  RECT appRect{};
  {
    PlacementScope placing;
    WINDOWPOS position{hwnd, after, x, y, cx, cy, flags};
    holdAt = AdjustPositionForHint(position, "SetWindowPos", &appRect);
    if (holdAt) PrepareAppFrameHandoff(hwnd, appRect);
    // Preserve the app's single native call, flags and result, including failure.
    result = g_unhookedSetWindowPos(hwnd, after, position.x, position.y, position.cx, position.cy, position.flags);
  }
  if (result && holdAt) BeginHold(hwnd, *holdAt, appRect);
  return result;
}

// MoveWindow (NtUserMoveWindow) is its own system call, not a SetWindowPos.
// Only a held window's own moves are steered, as in SetWindowPosHook.
static BOOL WINAPI MoveWindowHook(HWND hwnd, int x, int y, int cx, int cy, BOOL repaint) {
  if (g_placing || !hwnd || hwnd != g_held.hwnd) return g_unhookedMoveWindow(hwnd, x, y, cx, cy, repaint);
  WINDOWPOS position{hwnd, nullptr, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE};
  SteerHeldMove(hwnd, position, false, "MoveWindow");
  return g_unhookedMoveWindow(hwnd, position.x, position.y, position.cx, position.cy, repaint);
}

static HDWP WINAPI DeferWindowPosHook(
    HDWP batch, HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
  // The batch moves the held window at EndDeferWindowPos; steered here as in
  // SetWindowPosHook. SteerHeldMove knows the held frame when it arrives.
  if (!g_placing && batch && hwnd && hwnd == g_held.hwnd && !NeedsPositionHint(hwnd, flags)) {
    PlacementScope placing;
    WINDOWPOS position{hwnd, after, x, y, cx, cy, flags};
    SteerHeldMove(hwnd, position, false, "DeferWindowPos");
    return g_unhookedDeferWindowPos(batch, hwnd, after, position.x, position.y, position.cx, position.cy,
                                   position.flags);
  }
  if (g_placing || !batch || !hwnd || !NeedsPositionHint(hwnd, flags) || RejectStructurally(hwnd)) {
    return g_unhookedDeferWindowPos(batch, hwnd, after, x, y, cx, cy, flags);
  }
  AttachMinimumSizeOverride(hwnd);
  PlacementScope placing;
  WINDOWPOS position{hwnd, after, x, y, cx, cy, flags};
  RECT appRect{};
  AdjustPositionForHint(position, "DeferWindowPos", &appRect);
  return g_unhookedDeferWindowPos(batch, hwnd, after,
                                 position.x, position.y, position.cx, position.cy, position.flags);
}

// A visible held window's own SetWindowPlacement, normal-sized: its normal
// rectangle is its frame, steered as in SetWindowPosHook. Any other show
// command (minimize, maximize, hide) ends the hold.
static BOOL SetHeldWindowPlacement(HWND hwnd, const WINDOWPLACEMENT* placement) {
  if (!IsRestoredShowCommand(static_cast<int>(placement->showCmd))) {
    EndHold();
    return g_unhookedSetWindowPlacement(hwnd, placement);
  }
  // Non-tool top-level windows store rcNormalPosition in workspace coordinates.
  const bool tool = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
  MONITORINFO monitorInfo{sizeof(monitorInfo)};
  if (!tool &&
      !GetMonitorInfoW(MonitorFromRect(&placement->rcNormalPosition, MONITOR_DEFAULTTONEAREST), &monitorInfo)) {
    return g_unhookedSetWindowPlacement(hwnd, placement);
  }
  const RECT screen = tool ? placement->rcNormalPosition : WorkspaceToScreen(placement->rcNormalPosition, monitorInfo);
  WINDOWPOS position{hwnd, nullptr, screen.left, screen.top, Width(screen), Height(screen),
                     SWP_NOZORDER | SWP_NOACTIVATE};
  SteerHeldMove(hwnd, position, false, "SetWindowPlacement");
  const RECT steered{position.x, position.y, position.x + position.cx, position.y + position.cy};
  if (EqualRect(&steered, &screen)) return g_unhookedSetWindowPlacement(hwnd, placement);
  WINDOWPLACEMENT adjusted = *placement;
  if (tool) {
    adjusted.rcNormalPosition = steered;
  } else if (GetMonitorInfoW(MonitorFromRect(&steered, MONITOR_DEFAULTTONEAREST), &monitorInfo)) {
    adjusted.rcNormalPosition = ScreenToWorkspace(steered, monitorInfo);
  }
  return g_unhookedSetWindowPlacement(hwnd, &adjusted);
}

// Programs that restore a saved position (7-Zip's file manager, for one) show
// their window this way, with no show call to hook.
static BOOL WINAPI SetWindowPlacementHook(HWND hwnd, const WINDOWPLACEMENT* placement) {
  if (!g_placing && hwnd && hwnd == g_held.hwnd && placement && placement->length == sizeof(*placement) &&
      IsWindowVisible(hwnd) && !IsIconic(hwnd) && !IsZoomed(hwnd)) {
    return SetHeldWindowPlacement(hwnd, placement);
  }
  if (!g_placing && hwnd && placement && placement->length == sizeof(*placement) &&
      (IsIconic(hwnd) || IsZoomed(hwnd))) {
    AttachMinimumSizeOverride(hwnd);
    PlacementScope placing;
    WINDOWPLACEMENT adjusted = *placement;
    if (AdjustRestorePlacement(hwnd, &adjusted, "SetWindowPlacement restore")) {
      return g_unhookedSetWindowPlacement(hwnd, &adjusted);
    }
    return g_unhookedSetWindowPlacement(hwnd, placement);
  }
  if (g_placing || !hwnd || !placement || placement->length != sizeof(*placement) ||
      !IsRestoredShowCommand(static_cast<int>(placement->showCmd)) ||
      IsWindowVisible(hwnd) || RejectStructurally(hwnd)) {
    return g_unhookedSetWindowPlacement(hwnd, placement);
  }
  AttachMinimumSizeOverride(hwnd);
  std::optional<PredictedPlacement> holdAt;
  RECT appRect{};
  BOOL result = FALSE;
  {
    PlacementScope placing;
    // Non-tool top-level windows store rcNormalPosition in workspace coordinates.
    // Convert to screen coordinates before prediction and back at its destination.
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    std::optional<WINDOWPLACEMENT> adjusted;
    if (GetMonitorInfoW(MonitorFromRect(&placement->rcNormalPosition, MONITOR_DEFAULTTONEAREST), &monitorInfo)) {
      const RECT proposedScreen = WorkspaceToScreen(placement->rcNormalPosition, monitorInfo);
      const auto proposed = ConvertScreenRect(hwnd, proposedScreen, LogicalToPhysicalPointForPerMonitorDPI);
      const auto prediction = proposed ? PredictWindowPlacement(hwnd, *proposed, "SetWindowPlacement") : std::nullopt;
      const auto target = prediction ? ConvertScreenRect(hwnd, prediction->windowRect,
                                                         PhysicalToLogicalPointForPerMonitorDPI) : std::nullopt;
      if (target && GetMonitorInfoW(MonitorFromRect(&*target, MONITOR_DEFAULTTONEAREST), &monitorInfo)) {
        adjusted = *placement;
        adjusted->rcNormalPosition = ScreenToWorkspace(*target, monitorInfo);
        LogDecision(hwnd, "SetWindowPlacement", "using MultiWM's predicted placement");
        holdAt = prediction;
        appRect = *proposed;
      }
    }
    if (holdAt) PrepareAppFrameHandoff(hwnd, appRect);
    result = g_unhookedSetWindowPlacement(hwnd, adjusted ? &*adjusted : placement);
  }
  if (result && holdAt) BeginHold(hwnd, *holdAt, appRect);
  return result;
}

// Visible creation can show inside the kernel. Adjust as soon as creation
// returns; apps that paint during creation may already have exposed a frame.
// `className` is the creation's class argument when it is a Unicode string: a
// desktop switcher (kDesktopSwitcherClasses) named there is passed over without
// reading the window. An atom, or the ANSI path, leaves it to RejectStructurally.
static void PlaceIfCreatedVisible(HWND hwnd, DWORD style, LPCWSTR className = nullptr) {
  if (!hwnd || !(style & WS_VISIBLE) || (style & WS_CHILD)) return;
  if (className && !IS_INTRESOURCE(className) && IsDesktopSwitcherClass(className)) return;
  PlaceAtPredictedFrame(hwnd, "CreateWindowEx");
}

static HWND WINAPI CreateWindowExWHook(DWORD exStyle, LPCWSTR className, LPCWSTR windowName, DWORD style, int x,
                                       int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                       LPVOID param) {
  const HWND hwnd = g_unhookedCreateWindowExW(exStyle, className, windowName, style, x, y, width, height, parent,
                                              menu, instance, param);
  if (style & WS_THICKFRAME) AttachMinimumSizeOverride(hwnd);
  PlaceIfCreatedVisible(hwnd, style, className);
  return hwnd;
}

static HWND WINAPI CreateWindowExAHook(DWORD exStyle, LPCSTR className, LPCSTR windowName, DWORD style, int x,
                                       int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                       LPVOID param) {
  const HWND hwnd = g_unhookedCreateWindowExA(exStyle, className, windowName, style, x, y, width, height, parent,
                                              menu, instance, param);
  if (style & WS_THICKFRAME) AttachMinimumSizeOverride(hwnd);
  PlaceIfCreatedVisible(hwnd, style);
  return hwnd;
}

// Registers every hook. Windhawk applies them after Wh_ModInit returns, and
// fills in the g_unhooked* pointers then. Returns false if a hook failed to
// register; the ones that registered still work.
static bool InstallShowHooks() {
  bool ok = true;
  if (HMODULE win32u = GetModuleHandleW(L"win32u.dll")) {
    if (auto showWindow = reinterpret_cast<NtUserShowWindow_t>(GetProcAddress(win32u, "NtUserShowWindow"))) {
      ok &= WindhawkUtils::SetFunctionHook(showWindow, ShowWindowHook, &g_unhookedShowWindow);
    }
    if (auto showWindowAsync = reinterpret_cast<NtUserShowWindow_t>(GetProcAddress(win32u, "NtUserShowWindowAsync"))) {
      ok &= WindhawkUtils::SetFunctionHook(showWindowAsync, ShowWindowAsyncHook, &g_unhookedShowWindowAsync);
    }
    if (auto setWindowPos = reinterpret_cast<SetWindowPos_t>(GetProcAddress(win32u, "NtUserSetWindowPos"))) {
      ok &= WindhawkUtils::SetFunctionHook(setWindowPos, SetWindowPosHook, &g_unhookedSetWindowPos);
    }
    if (auto moveWindow = reinterpret_cast<NtUserMoveWindow_t>(GetProcAddress(win32u, "NtUserMoveWindow"))) {
      ok &= WindhawkUtils::SetFunctionHook(moveWindow, MoveWindowHook, &g_unhookedMoveWindow);
    }
  }
  ok &= WindhawkUtils::SetFunctionHook(DeferWindowPos, DeferWindowPosHook, &g_unhookedDeferWindowPos);
  ok &= WindhawkUtils::SetFunctionHook(DefWindowProcW, DefWindowProcWHook, &g_unhookedDefWindowProcW);
  ok &= WindhawkUtils::SetFunctionHook(DefWindowProcA, DefWindowProcAHook, &g_unhookedDefWindowProcA);
  ok &= WindhawkUtils::SetFunctionHook(SetWindowPlacement, SetWindowPlacementHook, &g_unhookedSetWindowPlacement);
  ok &= WindhawkUtils::SetFunctionHook(CreateWindowExW, CreateWindowExWHook, &g_unhookedCreateWindowExW);
  ok &= WindhawkUtils::SetFunctionHook(CreateWindowExA, CreateWindowExAHook, &g_unhookedCreateWindowExA);
  return ok;
}

}  // namespace Companion
