#pragma once

#include "common.h"
#include "curves.h"
#include "panel.h"

// ---------------------------------------------------------------------------
// Animation slots
//
// A hook claims a slot, prepares the window (cloaks it for an open, holds it
// for a close) and publishes the slot. Everything else happens on a single
// animation thread per process, started when the process creates its first
// app window, so it is warm by the time that window is shown.
// ---------------------------------------------------------------------------

enum Kind { kOpen, kRestore, kClose, kHide, kMinimize };

static bool IsOpenKind(int kind) {
  return kind == kOpen || kind == kRestore;
}

static const wchar_t* KindName(int kind) {
  switch (kind) {
    case kOpen: return L"open";
    case kRestore: return L"restore";
    case kClose: return L"close";
    case kHide: return L"hide";
    case kMinimize: return L"minimize";
  }
  return L"?";
}

enum SlotState { kFree, kClaimed, kPending, kActive };
// kWaitReady: an open starts when the window is drawn, as on Hyprland, where a
// window animates in once it has its first frame.
enum Phase { kWaitShown, kWaitReady, kCover, kAnimate, kHold, kHandoff };
// Close handshake between the hook (which must not hide the window before the
// overlay covers it) and the animation thread.
enum Gate { kGateWaiting, kGateCovered, kGateProceed, kGateAbandoned, kGateFailed };
enum Step { kStepDone, kStepAnimating, kStepHolding, kStepWaiting };

static const int kMaxSlots = 16;

struct Look {
  double l, t, r, b;  // the window's edges, physical px
  double radius;
  double alpha;
};

struct Slot {
  std::atomic<int> state{kFree};
  // The animation thread holds one reference; a hook holds another while it
  // may still touch the slot. The slot is free again when both let go.
  std::atomic<int> refs{0};
  // What the hooks look the slot up by. Cleared as soon as the animation no
  // longer needs to intercept anything for the window.
  std::atomic<HWND> key{nullptr};

  // Written by the claiming hook before the slot is published.
  HWND target = nullptr;
  int kind = kOpen;
  Settings s;
  long long requestQpc = 0;

  // Shared with the hooks.
  std::atomic<bool> cancel{false};
  std::atomic<bool> cloakedByUs{false};
  std::atomic<int> appCloak{-1};  // the app's own cloak request: -1 none, 0, 1
  std::atomic<bool> appUncloaked{false};
  std::atomic<long long> lastPaint{0};
  std::atomic<bool> paintDone{false};
  std::atomic<int> gate{kGateWaiting};
  HANDLE gateEvent = nullptr;
  // Set by a hook that took this opening window over for a close: the close
  // continues from where this animation is on screen (see FindDonor).
  std::atomic<bool> superseded{false};
  // A close of the process's last window holds the window for the whole
  // animation: the process usually exits right after, taking the overlay
  // (which lives in it) along.
  bool holdToEnd = false;
  // Whether the overlay shows the window's live content. A window must not be
  // destroyed while it does: its composition thumbnail would turn into DWM's
  // placeholder image. contentEvent is set once the content is off screen, and
  // dropContent asks for that at once. releasePending: taken off, but DWM has
  // yet to apply it; gateOnRelease: a close's gate opens once it has.
  std::atomic<bool> showingContent{false};
  std::atomic<bool> dropContent{false};
  HANDLE contentEvent = nullptr;
  bool releasePending = false;
  bool gateOnRelease = false;

  // Animation thread only.
  int phase = kAnimate;
  Overlay* ov = nullptr;
  POINT hostOrg{};
  bool contentLive = false;
  double scale = 1.0;
  RECT frame{};
  RECT insets{};
  SIZE winSize{};
  // The visible frame in thumbnail source units.
  double srcX = 0.0, srcY = 0.0, srcW = 1.0, srcH = 1.0;
  // The source size the content thumbnail was made for.
  SIZE contentSize{};
  double rWin = 0.0;
  // The motion runs from `from` to its target: an opening window's live frame
  // (so it follows the window if it moves), or a closing one's popin rect. A
  // new animation of the same window starts from `cur`, wherever the last one
  // was, so a reversal never jumps.
  Motion m;
  Look from{};
  Look cur{};
  RECT closeTarget{};
  double closeRadius = 0.0;
  double clockMs = 0.0;  // time into the motion
  double speed = 1.0;    // above 1 while a late open catches up
  // The spring's progress (0 to 1, past 1 when it overshoots) and its rate per
  // second; springPx is the farthest an edge travels, to tell when it is still.
  double springP = 0.0, springV = 0.0;
  double springPx = 1.0;
  bool springDone = false;
  // The width velocity (px/s) of the animation this one took over, which a
  // spring continues with.
  double adoptVelPx = 0.0;
  long long lastStepQpc = 0;
  bool adopted = false;
  long long supersededQpc = 0;
  long long readyQpc = 0;
  int handoffFrames = 0;
  int coverFrames = 0;
  long long hiddenSince = 0;
  // Diagnostics.
  long long startQpc = 0;
  long long shownQpc = 0;
  int frames = 0;
  double maxStepMs = 0.0;
};

static Slot g_slots[kMaxSlots];
static std::atomic<int> g_activeSlots{0};
static HANDLE g_wakeEvent = nullptr;
static HANDLE g_animThread = nullptr;
static SRWLOCK g_threadLock = SRWLOCK_INIT;
// Number of app threads currently inside a ShowWindow we are animating.
static std::atomic<int> g_showsInProgress{0};
static DWORD g_pid = 0;

static Slot* FindSlot(HWND hwnd) {
  if (!hwnd || g_activeSlots.load(std::memory_order_acquire) == 0) return nullptr;
  for (Slot& a : g_slots) {
    if (a.key.load(std::memory_order_acquire) == hwnd) return &a;
  }
  return nullptr;
}

static Slot* ClaimSlot(HWND hwnd, int kind, const Settings& s) {
  for (Slot& a : g_slots) {
    int expected = kFree;
    if (!a.state.compare_exchange_strong(expected, kClaimed)) continue;
    a.target = hwnd;
    a.kind = kind;
    a.s = s;
    a.requestQpc = QpcNow();
    a.cancel.store(false);
    a.cloakedByUs.store(false);
    a.appCloak.store(-1);
    a.appUncloaked.store(false);
    a.lastPaint.store(0);
    a.paintDone.store(false);
    a.gate.store(kGateWaiting);
    a.superseded.store(false);
    a.holdToEnd = false;
    a.showingContent.store(false);
    a.dropContent.store(false);
    a.releasePending = false;
    a.gateOnRelease = false;
    a.refs.store(1);
    if (!a.gateEvent) a.gateEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (a.gateEvent) ResetEvent(a.gateEvent);
    if (!a.contentEvent) a.contentEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (a.contentEvent) ResetEvent(a.contentEvent);
    g_activeSlots.fetch_add(1, std::memory_order_acq_rel);
    a.key.store(hwnd, std::memory_order_release);
    return &a;
  }
  return nullptr;
}

static void ReleaseSlot(Slot* a) {
  a->key.store(nullptr, std::memory_order_release);
  a->target = nullptr;
  g_activeSlots.fetch_sub(1, std::memory_order_acq_rel);
  a->state.store(kFree, std::memory_order_release);
}

static void UnrefSlot(Slot* a) {
  if (a->refs.fetch_sub(1) == 1) ReleaseSlot(a);
}

// Puts the window back the way the app wants it: visible unless the app asked
// for its own cloak while we held ours. Every opening or restoring window's
// cloak ends here, so the window manager mark (MarkAnimationCloak) goes too,
// after the uncloak: a window the app keeps cloaked then reads as hidden.
static void RestoreTargetCloak(Slot* a) {
  HWND h = a->target;
  if (!h || !IsWindow(h)) return;
  const int app = a->appCloak.load();
  if (a->cloakedByUs.load() || app != -1) SetCloak(h, app == 1);
  a->cloakedByUs.store(false);
  ClearAnimationCloak(h);
}

static DWORD WINAPI AnimThreadProc(void*);
static void AnswerSentMessages();

static bool EnsureAnimThread() {
  if (g_animThread) return true;
  AcquireSRWLockExclusive(&g_threadLock);
  if (!g_animThread && !g_unloading.load()) {
    if (!g_wakeEvent) g_wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (g_wakeEvent) {
      g_animThread = CreateThread(nullptr, 0, AnimThreadProc, nullptr, 0, nullptr);
    }
  }
  const bool ok = g_animThread != nullptr;
  ReleaseSRWLockExclusive(&g_threadLock);
  return ok;
}

static void Wake() {
  if (g_wakeEvent) SetEvent(g_wakeEvent);
}

static void PublishSlot(Slot* a) {
  a->state.store(kPending, std::memory_order_release);
  Wake();
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

// Whether the cursor is over a taskbar (or its overflow flyout), meaning the
// user just clicked a taskbar button. Deliberately not WindowFromPoint: that
// sends WM_NCHITTEST to the window under the cursor, and during a close that
// is the window whose thread is waiting on this one.
static bool CursorOnTaskbar(POINT* pt) {
  if (!GetCursorPos(pt)) return false;
  static const wchar_t* const kClasses[] = {
      L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
      L"TopLevelWindowForOverflowXamlIsland"};
  for (const wchar_t* cls : kClasses) {
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, cls, nullptr))) {
      RECT r;
      if (IsWindowVisible(w) && GetWindowRect(w, &r) && PtInRect(&r, *pt)) return true;
    }
  }
  return false;
}

// Where a minimized window goes when we cannot tell which taskbar button was
// used: the taskbar edge, straight below (or beside) the window.
static POINT TaskbarPoint(const RECT& f, const MONITORINFO& mi) {
  const RECT& m = mi.rcMonitor;
  const RECT& w = mi.rcWork;
  const int cx = ClampInt((f.left + f.right) / 2, m.left, m.right - 1);
  const int cy = ClampInt((f.top + f.bottom) / 2, m.top, m.bottom - 1);
  if (w.bottom < m.bottom) return {cx, (w.bottom + m.bottom) / 2};
  if (w.top > m.top) return {cx, (m.top + w.top) / 2};
  if (w.left > m.left) return {(m.left + w.left) / 2, cy};
  if (w.right < m.right) return {(w.right + m.right) / 2, cy};
  return {cx, m.bottom - 1};
}

// Where the window minimizes to and restores from, in the taskbar style: the
// taskbar button that was clicked (under the cursor), or else the taskbar
// edge; a small rectangle of the window's shape.
static RECT TaskbarRect(Slot* a) {
  POINT pt;
  if (!CursorOnTaskbar(&pt)) {
    MONITORINFO mi = {sizeof(mi), {}, {}, 0};
    GetMonitorInfoW(MonitorFromRect(&a->frame, MONITOR_DEFAULTTONEAREST), &mi);
    pt = TaskbarPoint(a->frame, mi);
  }
  const double fw = a->frame.right - a->frame.left;
  const double fh = a->frame.bottom - a->frame.top;
  const double k = 64.0 * a->scale / (fw > fh ? fw : fh);
  const double hw = fw * k / 2.0;
  const double hh = fh * k / 2.0;
  return {(LONG)std::lround(pt.x - hw), (LONG)std::lround(pt.y - hh), (LONG)std::lround(pt.x + hw),
          (LONG)std::lround(pt.y + hh)};
}

static double WindowRadius(Slot* a) {
  HWND h = a->target;
  if (IsZoomed(h)) return 0.0;
  DWORD pref = 0;
  DwmGetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
  if (pref == DWMWCP_DONOTROUND) return 0.0;
  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (GetMonitorInfoW(MonitorFromRect(&a->frame, MONITOR_DEFAULTTONEAREST), &mi)) {
    const RECT& m = mi.rcMonitor;
    if (a->frame.left <= m.left && a->frame.top <= m.top && a->frame.right >= m.right &&
        a->frame.bottom >= m.bottom) {
      return 0.0;  // fullscreen
    }
  }
  double r = a->s.cornerRadius * a->scale;
  if (pref == DWMWCP_ROUNDSMALL) r *= 0.5;
  return r;
}

// Maps the window's visible frame into thumbnail source coordinates. DWM
// normally measures a thumbnail's source from the visible frame, without the
// invisible resize borders (a 3066x1801 window with 11px borders has a
// 3044x1790 source); scaled (DPI-unaware) windows have a smaller source. The
// content thumbnail is made for one source size, so it is remade here when
// that changes.
static void ReleaseContent(Slot* a);

static void UpdateSourceScale(Slot* a) {
  const double fw = a->frame.right - a->frame.left;
  const double fh = a->frame.bottom - a->frame.top;
  const double ww = a->winSize.cx;
  const double wh = a->winSize.cy;
  SIZE src = {};
  const bool sized = SUCCEEDED(g_queryThumbnailSourceSize(a->target, FALSE, &src));
  if (!sized || src.cx <= 0 || src.cy <= 0 || fw <= 0 || fh <= 0 || ww <= 0 || wh <= 0) {
    Wh_Log(L"%s: no content, source size %s %ldx%ld", KindName(a->kind), sized ? L"ok" : L"failed",
           src.cx, src.cy);
    ReleaseContent(a);
    return;
  }
  const double frameErr = std::fabs(src.cx * fh - src.cy * fw);
  const double windowErr = std::fabs(src.cx * wh - src.cy * ww);
  const bool windowShaped = windowErr < frameErr;
  const double sx = windowShaped ? src.cx / ww : src.cx / fw;
  const double sy = windowShaped ? src.cy / wh : src.cy / fh;
  // A composition thumbnail counts its source from the window rect, invisible
  // borders included, whatever shape the reported source has (measured: an
  // 11px-bordered window showed 11px to the right with a frame-sized source).
  a->srcX = a->insets.left * sx;
  a->srcY = a->insets.top * sy;
  a->srcW = fw * sx;
  a->srcH = fh * sy;
  const SIZE whole = {(LONG)std::lround(ww * sx), (LONG)std::lround(wh * sy)};
  if (whole.cx != a->contentSize.cx || whole.cy != a->contentSize.cy) {
    if (SetLayerThumb(a->ov->host, a->ov->contentLayer, a->target, {0, 0, whole.cx, whole.cy})) {
      a->contentSize = whole;
    } else {
      Wh_Log(L"%s: no content, composition thumbnail failed", KindName(a->kind));
      ReleaseContent(a);
    }
  }
}

// Reads the visible frame of the target (without the invisible resize
// borders). The DWM call is only made when the window's size changes.
static bool ReadFrame(Slot* a, bool force) {
  RECT wr;
  if (!GetWindowRect(a->target, &wr) || wr.right <= wr.left || wr.bottom <= wr.top) {
    return false;
  }
  const SIZE size = {wr.right - wr.left, wr.bottom - wr.top};
  const bool resized = size.cx != a->winSize.cx || size.cy != a->winSize.cy;
  if (force || resized) {
    RECT fr;
    if (FAILED(DwmGetWindowAttribute(a->target, DWMWA_EXTENDED_FRAME_BOUNDS, &fr,
                                     sizeof(fr))) ||
        fr.right <= fr.left || fr.bottom <= fr.top) {
      fr = wr;
    }
    a->insets = {fr.left - wr.left, fr.top - wr.top, wr.right - fr.right,
                 wr.bottom - fr.bottom};
    a->winSize = size;
  }
  a->frame = {wr.left + a->insets.left, wr.top + a->insets.top,
              wr.right - a->insets.right, wr.bottom - a->insets.bottom};
  if (resized || force) {
    // Also on the forced read when the window first appears: its size and
    // maximized state can change during the app's ShowWindow.
    a->rWin = WindowRadius(a);
    if (a->contentLive) UpdateSourceScale(a);
  }
  return a->frame.right > a->frame.left && a->frame.bottom > a->frame.top;
}

// ---------------------------------------------------------------------------
// Applying a frame
//
// Positions are not rounded, so the window moves smoothly between pixels, and
// at rest it is exactly the window's frame. The clip gives the content the
// window's rounded, anti-aliased corners.
// ---------------------------------------------------------------------------

static void ApplyLook(Slot* a, const Look& k) {
  a->cur = k;
  Overlay* o = a->ov;
  const double L = k.l - a->hostOrg.x;
  const double T = k.t - a->hostOrg.y;
  const double R = k.r - a->hostOrg.x > L + 2.0 ? k.r - a->hostOrg.x : L + 2.0;
  const double B = k.b - a->hostOrg.y > T + 2.0 ? k.b - a->hostOrg.y : T + 2.0;
  const double w = R - L;
  const double h = B - T;
  const double half = (w < h ? w : h) / 2.0;
  const float rr = (float)(k.radius < 0.0 ? 0.0 : (k.radius > half ? half : k.radius));

  IDCompositionRectangleClip* c = o->clip;
  c->SetLeft((float)L);
  c->SetTop((float)T);
  c->SetRight((float)R);
  c->SetBottom((float)B);
  c->SetTopLeftRadiusX(rr);
  c->SetTopLeftRadiusY(rr);
  c->SetTopRightRadiusX(rr);
  c->SetTopRightRadiusY(rr);
  c->SetBottomLeftRadiusX(rr);
  c->SetBottomLeftRadiusY(rr);
  c->SetBottomRightRadiusX(rr);
  c->SetBottomRightRadiusY(rr);

  // The content fills the rectangle; when the two differ in shape (an
  // animation that took over another's), it is cropped to it.
  if (a->contentLive) {
    const double kx = w / a->srcW;
    const double ky = h / a->srcH;
    const double kk = kx > ky ? kx : ky;
    const double cx0 = a->srcX + (a->srcW - w / kk) / 2.0;
    const double cy0 = a->srcY + (a->srcH - h / kk) / 2.0;
    SetLayerTransform(o->contentLayer, kk, kk, L - cx0 * kk, T - cy0 * kk);
  }
  SetBlobAlpha(o, (int)std::lround(255.0 * Clamp01(k.alpha)));
  g_dcomp->Commit();
}

// ---------------------------------------------------------------------------
// Motion
//
// Geometry runs from `from` to the target on the curve, or on the spring;
// opacity runs on its own fade, or with the geometry's progress. A late open
// runs faster (speed), so it ends when it would have without the delay.
// ---------------------------------------------------------------------------

static RECT ScaleRect(const RECT& r, double s) {
  const double cx = (r.left + r.right) / 2.0;
  const double cy = (r.top + r.bottom) / 2.0;
  const double hw = (r.right - r.left) * s / 2.0;
  const double hh = (r.bottom - r.top) * s / 2.0;
  return {(LONG)std::lround(cx - hw), (LONG)std::lround(cy - hh), (LONG)std::lround(cx + hw),
          (LONG)std::lround(cy + hh)};
}

static Look LookAt(const RECT& r, double radius, double alpha) {
  return {(double)r.left, (double)r.top, (double)r.right, (double)r.bottom, radius, alpha};
}

static const RECT& MotionTarget(Slot* a) {
  return IsOpenKind(a->kind) ? a->frame : a->closeTarget;
}

static bool ViaTaskbar(Slot* a) {
  return a->s.viaTaskbar && (a->kind == kMinimize || a->kind == kRestore);
}

// Where a fresh animation starts: an open or restore from the window at its
// popin size (or the taskbar), invisible; a close, hide or minimize from the
// window itself.
static Look FreshStart(Slot* a) {
  if (!IsOpenKind(a->kind)) return LookAt(a->frame, a->rWin, 1.0);
  if (ViaTaskbar(a)) return LookAt(TaskbarRect(a), 0.0, 0.0);
  return LookAt(ScaleRect(a->frame, a->m.scale), a->rWin, 0.0);
}

static void BeginMotion(Slot* a) {
  if (!a->adopted) a->from = FreshStart(a);
  const RECT& to = MotionTarget(a);
  a->clockMs = 0.0;
  a->springP = 0.0;
  a->springDone = false;
  const double travel = std::fmax(std::fmax(std::fabs(a->from.l - to.left), std::fabs(a->from.t - to.top)),
                                  std::fmax(std::fabs(a->from.r - to.right), std::fabs(a->from.b - to.bottom)));
  a->springPx = travel > 1.0 ? travel : 1.0;
  // A spring carries on at the speed of the animation it took over.
  const double dw = (to.right - to.left) - (a->from.r - a->from.l);
  a->springV = std::fabs(dw) >= 1.0 ? a->adoptVelPx / dw : 0.0;
}

static void AdvanceMotion(Slot* a, double dtMs) {
  const double dt = dtMs * a->speed;
  a->clockMs += dt;
  if (a->m.curve != kSpring || a->springDone) return;
  AdvanceSpring(&a->springP, &a->springV, dt / 1000.0);
  // At rest within a quarter pixel, moving less than that per frame: the
  // overlay is where the window is, and the window can take over.
  if (std::fabs(1.0 - a->springP) * a->springPx <= 0.25 &&
      std::fabs(a->springV) * a->springPx <= 15.0) {
    a->springP = 1.0;
    a->springV = 0.0;
    a->springDone = true;
  }
}

static double MotionProgress(Slot* a) {
  if (a->m.curve == kSpring) return a->springP;
  return a->m.ms > 0 ? Ease(a->m.curve, a->clockMs / a->m.ms) : 1.0;
}

static bool MotionDone(Slot* a) {
  const bool moved = a->m.curve == kSpring ? a->springDone : a->clockMs >= a->m.ms;
  return moved && (a->m.fadeMs <= 0 || a->clockMs >= a->m.fadeMs);
}

static Look MotionLook(Slot* a, double radius, double alphaTo) {
  const RECT& to = MotionTarget(a);
  const double p = MotionProgress(a);
  const double f = a->m.fadeMs > 0 ? Ease(kAlmostLinear, a->clockMs / a->m.fadeMs) : Clamp01(p);
  return {Lerp(a->from.l, to.left, p),  Lerp(a->from.t, to.top, p),
          Lerp(a->from.r, to.right, p), Lerp(a->from.b, to.bottom, p),
          Lerp(a->from.radius, radius, p), Lerp(a->from.alpha, alphaTo, f)};
}

// How fast the window's width is changing (px/s), for an animation that takes
// this one over.
static double WidthVelocity(Slot* a) {
  if (a->phase != kAnimate) return 0.0;
  const RECT& to = MotionTarget(a);
  const double dw = (to.right - to.left) - (a->from.r - a->from.l);
  if (a->m.curve == kSpring) return a->springDone ? 0.0 : a->springV * dw;
  if (a->m.ms <= 0 || a->clockMs >= a->m.ms) return 0.0;
  const double x = a->clockMs / a->m.ms;
  const double h = 0.001;
  const double de = Ease(a->m.curve, x + h) - Ease(a->m.curve, x);
  return de / h * dw * 1000.0 / a->m.ms * a->speed;
}

// Whether the app has drawn its window. Signals, strongest first: the app
// lifted its own cloak (Chromium and other DirectComposition apps), the UI
// thread painted and has nothing left to paint, or the window has no pending
// paint and has been shown for a moment (apps drawing with DirectX).
static bool IsReady(Slot* a, long long now) {
  if (a->kind == kRestore) return true;
  const double elapsed = QpcToMs(now - a->requestQpc);
  if (elapsed >= a->s.maxWaitMs) return true;
  if (a->appCloak.load() == 1) return false;
  if (a->appUncloaked.load()) return true;
  RECT ur;
  if (GetUpdateRect(a->target, &ur, FALSE)) return false;
  if (a->paintDone.load()) return true;
  const long long lp = a->lastPaint.load();
  if (lp) return QpcToMs(now - lp) >= 50.0;
  return a->shownQpc && QpcToMs(now - a->shownQpc) >= 40.0;
}

// For a close: the content has faded, so the window may now really go away.
// Wakes the hook that is holding it.
static void OpenGate(Slot* a, int value) {
  int g = a->gate.load();
  while ((g == kGateWaiting || g == kGateCovered) &&
         !a->gate.compare_exchange_weak(g, value)) {
  }
  if (a->gateEvent) SetEvent(a->gateEvent);
}

// Reports the content gone (see Slot::showingContent) once DWM has applied
// its release. Called a frame after ReleaseContent, by when it has, so the
// wait costs nothing; at once when the slot ends.
static void SettleContentRelease(Slot* a) {
  if (!a->releasePending) return;
  a->releasePending = false;
  if (g_dcomp) g_dcomp->WaitForCommitCompletion();
  if (a->showingContent.exchange(false) && a->contentEvent) SetEvent(a->contentEvent);
  if (a->gateOnRelease) {
    a->gateOnRelease = false;
    OpenGate(a, kGateProceed);
  }
}

static void ReleaseContent(Slot* a) {
  if (a->ov && a->contentLive) {
    ClearLayerThumb(a->ov->contentLayer);
    g_dcomp->Commit();
  }
  a->contentLive = false;
  a->contentSize = {};
  a->releasePending = true;
}

// ---------------------------------------------------------------------------
// Slot lifecycle on the animation thread
// ---------------------------------------------------------------------------

static void FinishSlot(Slot* a) {
  ReleaseContent(a);
  SettleContentRelease(a);
  ReleaseOverlay(a->ov);
  a->ov = nullptr;
  if (IsOpenKind(a->kind)) {
    // Never revealed (cancelled, failed or unloading): give the window back.
    // A close that took the window over has already taken the key, and with
    // it the cloak.
    if (a->key.exchange(nullptr)) {
      RestoreTargetCloak(a);
      if (IsWindow(a->target)) SetTransitionsDisabled(a->target, false);
    }
  } else {
    OpenGate(a, a->gate.load() == kGateCovered ? kGateProceed : kGateFailed);
  }
  if (a->startQpc) {
    Wh_Log(L"%s done: %d frames, max step %.2f ms, total %.0f ms", KindName(a->kind),
           a->frames, a->maxStepMs, QpcToMs(QpcNow() - a->requestQpc));
  }
  a->startQpc = 0;
  a->key.store(nullptr);
  // Parked until any hook still holding the slot lets go; never picked up again.
  a->state.store(kClaimed);
  UnrefSlot(a);
}

// A running animation of the same window that this one continues from: a
// close of a window that is still opening (the hook took it over), or an open
// or restore of one that is still closing, hiding or minimizing.
static Slot* FindDonor(Slot* a) {
  for (Slot& b : g_slots) {
    if (&b == a || b.state.load() != kActive || b.target != a->target || !b.ov) continue;
    if (IsOpenKind(a->kind) && !IsOpenKind(b.kind)) return &b;
    if (!IsOpenKind(a->kind) && IsOpenKind(b.kind) && b.superseded.load()) return &b;
  }
  return nullptr;
}

// Takes over the donor's overlay, live content, current look and speed, and
// ends it.
static void Adopt(Slot* a, Slot* donor) {
  a->ov = donor->ov;
  donor->ov = nullptr;
  a->hostOrg = donor->hostOrg;
  if (donor->contentLive) {
    donor->contentLive = false;
    a->contentLive = true;
    a->contentSize = donor->contentSize;
    a->showingContent.store(donor->showingContent.exchange(false));
  }
  a->from = donor->cur;
  a->cur = donor->cur;
  a->adoptVelPx = WidthVelocity(donor);
  a->adopted = true;
  Wh_Log(L"%s continues the %s animation", KindName(a->kind), KindName(donor->kind));
  FinishSlot(donor);
}

static bool StartSlot(Slot* a) {
  HWND h = a->target;
  const bool opening = IsOpenKind(a->kind);
  a->phase = opening ? kWaitShown : kCover;
  a->m = opening ? a->s.in : a->s.out;
  a->speed = 1.0;
  a->adoptVelPx = 0.0;
  a->frames = 0;
  a->maxStepMs = 0;
  a->readyQpc = a->shownQpc = 0;
  a->handoffFrames = a->coverFrames = 0;
  a->hiddenSince = 0;
  a->supersededQpc = 0;
  a->winSize = {};
  a->contentLive = false;
  a->contentSize = {};
  a->adopted = false;
  a->ov = nullptr;
  a->startQpc = QpcNow();
  if (!IsWindow(h)) return false;
  if (!ReadFrame(a, true)) return false;

  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (!GetMonitorInfoW(MonitorFromRect(&a->frame, MONITOR_DEFAULTTONEAREST), &mi)) {
    return false;
  }

  if (Slot* donor = FindDonor(a)) Adopt(a, donor);

  AnswerSentMessages();
  if (!a->ov) {
    a->ov = AcquireOverlay();
    if (!a->ov) return false;
    // The host covers the window's monitor. It is only moved when that
    // changes, and it is shown (topmost) with a single call once the first
    // frame is set.
    RECT hostRect;
    UnionRect(&hostRect, &mi.rcMonitor, &a->frame);
    if (!EqualRect(&hostRect, &a->ov->hostRect)) {
      SetWindowPos(a->ov->host, nullptr, hostRect.left, hostRect.top,
                   hostRect.right - hostRect.left, hostRect.bottom - hostRect.top,
                   SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
      a->ov->hostRect = hostRect;
    }
    a->hostOrg = {hostRect.left, hostRect.top};
  }
  const UINT dpi = GetDpiForWindow(a->ov->host);
  a->scale = dpi ? dpi / 96.0 : 1.0;
  a->rWin = WindowRadius(a);
  a->closeTarget = ViaTaskbar(a) && !opening ? TaskbarRect(a) : ScaleRect(a->frame, a->m.scale);
  a->closeRadius = ViaTaskbar(a) ? 0.0 : a->rWin;

  AnswerSentMessages();
  // The window's live content. Its thumbnail is made in UpdateSourceScale,
  // once the source size is known. Without it there is nothing to animate:
  // no stand-in is ever shown.
  a->contentLive = true;
  UpdateSourceScale(a);
  if (!a->contentLive) return false;
  a->showingContent.store(true);

  a->lastStepQpc = QpcNow();
  BeginMotion(a);
  if (!a->adopted) {
    // An open starts invisible; a close starts on the window's exact image,
    // and the window is only cloaked once that is on screen.
    ApplyLook(a, a->from);
  } else if (!opening) {
    // Taken over from an opening window, which is already cloaked and covered.
    int expected = kGateWaiting;
    a->gate.compare_exchange_strong(expected, kGateCovered);
    a->phase = kAnimate;
  }
  AnswerSentMessages();
  SetWindowPos(a->ov->host, HWND_TOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  wchar_t cls[64] = L"";
  GetClassNameW(h, cls, 64);
  Wh_Log(L"%s start: setup %.2f ms, %ldx%ld, radius %.1f, dpi %u, class %s", KindName(a->kind),
         QpcToMs(QpcNow() - a->startQpc), a->frame.right - a->frame.left,
         a->frame.bottom - a->frame.top, a->rWin, dpi, cls);
  return true;
}

static int StepOpen(Slot* a, long long now) {
  HWND h = a->target;
  SettleContentRelease(a);
  if (a->cancel.load() || a->dropContent.load() || !IsWindow(h)) return kStepDone;
  const double dtMs = QpcToMs(now - a->lastStepQpc);
  a->lastStepQpc = now;

  // Taken over by a close: keep this look until the close continues from it.
  if (a->superseded.load()) {
    if (!a->supersededQpc) a->supersededQpc = now;
    return QpcToMs(now - a->supersededQpc) > 250 ? kStepDone : kStepHolding;
  }

  const bool shown = IsWindowVisible(h) && !IsIconic(h);
  const bool wasAnimating = a->phase == kAnimate;

  if (a->phase == kWaitShown) {
    if (!shown) {
      if (QpcToMs(now - a->startQpc) > 1000) return kStepDone;
      return kStepWaiting;
    }
    a->shownQpc = now;
    ReadFrame(a, true);
    a->phase = a->kind == kOpen && !a->adopted ? kWaitReady : kAnimate;
    BeginMotion(a);
  }

  // Some apps hide their window once while starting up and show it again.
  // That is not the end of the launch; wait a little for it to come back.
  if (!shown) {
    if (IsIconic(h)) return kStepDone;
    if (!a->hiddenSince) a->hiddenSince = now;
    if (QpcToMs(now - a->hiddenSince) > 1000) return kStepDone;
    return kStepHolding;
  }
  a->hiddenSince = 0;
  ReadFrame(a, false);
  if (!a->readyQpc && IsReady(a, now)) a->readyQpc = now;

  if (a->phase == kWaitReady) {
    if (!a->readyQpc) return kStepHolding;  // nothing on screen yet
    // The animation's time runs from when the window was shown, so an app
    // that draws late gets only what is left of it (played faster), and one
    // that draws after that appears at once: never later than it would
    // without the mod.
    const double total = a->m.ms > a->m.fadeMs ? a->m.ms : a->m.fadeMs;
    const double left = total - QpcToMs(now - a->shownQpc);
    a->speed = left > total * 0.01 ? total / left : 1e6;
    a->phase = kAnimate;
    BeginMotion(a);
  } else if (wasAnimating) {
    AdvanceMotion(a, dtMs);
  }

  const Look k = MotionLook(a, a->rWin, 1.0);
  if (a->phase == kAnimate) {
    if (!MotionDone(a)) {
      ApplyLook(a, k);
      return kStepAnimating;
    }
    a->phase = kHold;
  }

  if (a->phase == kHold) {
    if (!a->readyQpc) {
      ApplyLook(a, k);  // follows the window if the app moves it
      return kStepHolding;
    }
    // Reveal the real window the moment it is ready. It sits under the
    // overlay, which shows exactly its image, then the overlay goes away.
    // A close that took the window over at this very moment has the key.
    HWND expected = h;
    if (!a->key.compare_exchange_strong(expected, nullptr)) return kStepHolding;
    RestoreTargetCloak(a);
    SetTransitionsDisabled(h, false);
    a->phase = kHandoff;
    Wh_Log(L"%s reveal: shown at %.0f ms, ready at %.0f ms, revealed at %.0f ms",
           KindName(a->kind), QpcToMs(a->shownQpc - a->requestQpc),
           QpcToMs(a->readyQpc - a->requestQpc), QpcToMs(now - a->requestQpc));
  }

  // Keep the overlay up for two compositions, so the real window is on screen
  // underneath it before it goes.
  if (a->handoffFrames < 2) {
    a->handoffFrames++;
    ApplyLook(a, k);
    return kStepAnimating;
  }
  return kStepDone;
}

static int StepClose(Slot* a, long long now) {
  SettleContentRelease(a);
  // Asked to by a hook that cannot wait any longer, or destroyed by a path the
  // hooks do not hold: drop the content at once, which ends the animation.
  if (a->contentLive && (a->dropContent.load() || !IsWindow(a->target))) {
    Wh_Log(L"%s: content dropped (%s)", KindName(a->kind), a->dropContent.load() ? L"asked" : L"window gone");
    ReleaseContent(a);
  }
  if (!a->contentLive) return a->releasePending ? kStepAnimating : kStepDone;
  const bool wasAnimating = a->phase == kAnimate;
  if (a->phase == kCover) {
    if (++a->coverFrames < 2) return kStepAnimating;
    int expected = kGateWaiting;
    if (!a->gate.compare_exchange_strong(expected, kGateCovered)) return kStepDone;
    if (IsWindow(a->target) && SetCloak(a->target, true)) a->cloakedByUs.store(true);
    a->phase = kAnimate;
    // DWM keeps drawing a minimized window's last frame in its thumbnails (the
    // taskbar's previews need it), so a minimize may go ahead as soon as the
    // overlay covers it: the app is not held, and a restore can continue this
    // animation. A hidden window keeps its frame only for some apps (File
    // Explorer's turns into DWM's placeholder at once), so a hide waits, as a
    // close does, until the content has faded.
    if (a->kind == kMinimize) {
      a->key.store(nullptr);
      OpenGate(a, kGateProceed);
    }
  }
  const double dtMs = QpcToMs(now - a->lastStepQpc);
  a->lastStepQpc = now;
  if (wasAnimating) AdvanceMotion(a, dtMs);
  const Look k = MotionLook(a, a->closeRadius, 0.0);
  ApplyLook(a, k);
  if (k.alpha <= 0.0 || MotionDone(a)) {
    // Faded out: the window may go once DWM has taken its image off screen.
    ReleaseContent(a);
    a->key.store(nullptr);
    a->gateOnRelease = !a->holdToEnd;
  }
  return kStepAnimating;
}

static void PumpMessages() {
  MSG msg;
  // Bounded, so that no message can keep this thread from its next frame.
  for (int i = 0; i < 32 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); i++) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
}

// Answers messages that other threads of the app are waiting on. When the app
// activates a window, Windows sends messages to every top-level window of the
// process, the overlay's included, and the app's ShowWindow waits for the
// replies; this keeps it from waiting on the overlay's setup.
static void AnswerSentMessages() {
  MSG msg;
  PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}

// Frame pacing. DwmFlush blocks until the next composition but cannot wake
// for messages, so it runs on a separate thread that owns no windows and
// signals each frame. The animation thread waits for that signal and for its
// messages at the same time, and so never keeps the app waiting.
static HANDLE g_vsyncThread = nullptr;
static HANDLE g_vsyncRun = nullptr;    // manual reset: set while animating
static HANDLE g_frameEvent = nullptr;  // auto reset: one per composed frame

// When the last composition finished and how long a refresh takes, recorded by
// the vsync thread, so that the animation thread can predict when its frame
// will be on screen without asking DWM (a synchronous call) every frame.
static std::atomic<long long> g_lastComposeQpc{0};
static std::atomic<long long> g_refreshQpc{0};

static void RefreshPeriod() {
  DWM_TIMING_INFO ti = {};
  ti.cbSize = sizeof(ti);
  if (SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod) {
    g_refreshQpc.store((long long)ti.qpcRefreshPeriod);
  }
}

static DWORD WINAPI VsyncThreadProc(void*) {
  long long lastPeriodCheck = 0;
  while (!g_unloading.load()) {
    WaitForSingleObject(g_vsyncRun, INFINITE);
    if (g_unloading.load()) break;
    if (FAILED(DwmFlush())) Sleep(8);
    const long long now = QpcNow();
    g_lastComposeQpc.store(now);
    if (QpcToMs(now - lastPeriodCheck) > 1000) {
      RefreshPeriod();
      lastPeriodCheck = now;
    }
    SetEvent(g_frameEvent);
  }
  return 0;
}

// When the frame being prepared will be shown: the composition after the last
// one, on the refresh cadence. Falls back to now when the cadence is unknown.
static long long PresentTime() {
  const long long now = QpcNow();
  const long long last = g_lastComposeQpc.load();
  const long long period = g_refreshQpc.load();
  if (!last || period <= 0 || now - last > 4 * period) return now;
  return last + ((now - last) / period + 1) * period;
}

static bool EnsureVsyncThread() {
  if (g_vsyncThread) return true;
  if (!g_vsyncRun) g_vsyncRun = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!g_frameEvent) g_frameEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!g_vsyncRun || !g_frameEvent) return false;
  g_vsyncThread = CreateThread(nullptr, 0, VsyncThreadProc, nullptr, 0, nullptr);
  return g_vsyncThread != nullptr;
}

// Lets the app finish showing a window before doing any window work.
static void YieldToShows() {
  for (int i = 0; i < 500 && g_showsInProgress.load() > 0 && !g_unloading.load(); i++) {
    AnswerSentMessages();
    Sleep(1);
  }
  AnswerSentMessages();
}

static bool HasPendingSlot() {
  for (Slot& a : g_slots) {
    if (a.state.load() == kPending) return true;
  }
  return false;
}

// Done once per process, after it creates its first app window: the first
// window creation on a thread and the composition device are the expensive
// parts of an animation and would otherwise delay its first frame. It waits for the app to settle first and steps aside whenever the
// app is showing a window, so it never competes with the app's own startup.
// If the app shows its window before this has run, that animation simply
// sets things up itself.
static void Prewarm() {
  const long long q0 = QpcNow();
  if (WaitForSingleObject(g_wakeEvent, 50) == WAIT_OBJECT_0) SetEvent(g_wakeEvent);
  if (g_unloading.load() || HasPendingSlot()) return;
  YieldToShows();
  if (!RegisterOverlayClass()) return;
  Overlay* o = AcquireOverlay();
  if (!o) return;
  ReleaseOverlay(o);
  EnsureVsyncThread();
  Wh_Log(L"prewarm: %.2f ms", QpcToMs(QpcNow() - q0));
}
static DWORD WINAPI AnimThreadProc(void*) {
  t_bypass = true;
  // The overlay never takes input. Without this, the thread's first window
  // creates an IME window and initializes text services, which loads DLLs
  // under the loader lock at the very moment the app is showing its window.
  ImmDisableIME(GetCurrentThreadId());
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  Prewarm();
  RegisterOverlayClass();

  bool pacing = false;
  while (!g_unloading.load()) {
    bool animating = false;
    bool holding = false;
    bool waiting = false;
    // One timestamp for every window this frame, as niri does: the moment the
    // frame will be on screen, so frames stay evenly spaced even when this
    // loop runs late.
    const long long frameTime = PresentTime();
    for (Slot& a : g_slots) {
      int st = a.state.load(std::memory_order_acquire);
      if (st == kPending) {
        a.state.store(kActive);
        if (!g_overlayClassRegistered || !StartSlot(&a)) {
          FinishSlot(&a);
          continue;
        }
        st = kActive;
      }
      if (st != kActive) continue;
      const long long t0 = QpcNow();
      const int r = IsOpenKind(a.kind) ? StepOpen(&a, frameTime) : StepClose(&a, frameTime);
      const double cost = QpcToMs(QpcNow() - t0);
      if (cost > a.maxStepMs) a.maxStepMs = cost;
      a.frames++;
      if (r == kStepDone) {
        FinishSlot(&a);
      } else if (r == kStepAnimating) {
        animating = true;
      } else if (r == kStepWaiting) {
        waiting = true;
      } else {
        holding = true;
      }
    }
    PumpMessages();

    if (animating && (g_vsyncThread || EnsureVsyncThread())) {
      if (!pacing) {
        SetEvent(g_vsyncRun);
        pacing = true;
      }
      // One step per composed frame; messages are answered while waiting.
      HANDLE handles[2] = {g_frameEvent, g_wakeEvent};
      for (;;) {
        const DWORD r = MsgWaitForMultipleObjects(2, handles, FALSE, 50, QS_ALLINPUT);
        if (r != WAIT_OBJECT_0 + 2 || g_unloading.load()) break;
        PumpMessages();
      }
      continue;
    }
    if (pacing) {
      ResetEvent(g_vsyncRun);
      pacing = false;
    }
    if (animating) {
      if (FAILED(DwmFlush())) Sleep(8);  // no pacing thread: fall back
      continue;
    }
    // Waiting for a window to become visible polls briefly; holding for a
    // slow app is event driven (paint completion and the app's own uncloak
    // wake this thread at once).
    MsgWaitForMultipleObjects(1, &g_wakeEvent, FALSE, waiting ? 1 : (holding ? 16 : INFINITE),
                              QS_ALLINPUT);
  }

  for (Slot& a : g_slots) {
    const int st = a.state.load();
    if (st == kPending || st == kActive) FinishSlot(&a);
  }
  DestroyOverlays();
  return 0;
}
