#pragma once

#include "common.h"
#include "curves.h"
#include "panel.h"
#include "store_apps.h"

// ---------------------------------------------------------------------------
// Animation slots
//
// A hook claims a slot, prepares the window (cloaks it for an open, holds it
// for a close) and publishes the slot. Everything else happens on a single
// animation thread per process, started when the process creates its first
// app window, so it is warm by the time that window is shown.
// ---------------------------------------------------------------------------

// kMove: a move or resize made from another process (a tiling window manager),
// which the window makes under the overlay while that glides to the new frame.
enum Kind { kOpen, kRestore, kClose, kHide, kMinimize, kMove };

static bool IsOpenKind(int kind) {
  return kind == kOpen || kind == kRestore;
}

// Animations that keep the window cloaked until they hand it back.
static bool HoldsCloak(int kind) {
  return IsOpenKind(kind) || kind == kMove;
}

static const wchar_t* KindName(int kind) {
  switch (kind) {
    case kOpen: return L"open";
    case kRestore: return L"restore";
    case kClose: return L"close";
    case kHide: return L"hide";
    case kMinimize: return L"minimize";
    case kMove: return L"move";
  }
  return L"?";
}

// kShowing: the window is being shown, and not picked up yet (see ShowSettled).
enum SlotState { kFree, kClaimed, kShowing, kPending, kActive };
// kWaitReady: an open starts when the window is drawn, as on Hyprland, where a
// window animates in once it has its first frame.
enum Phase { kWaitShown, kWaitReady, kCover, kAnimate, kHandoff };
// Whether the overlay covers a closing window, settled once: by the animation
// thread (covered, failed) or by a hook that gave up waiting (abandoned).
enum Gate { kGateWaiting, kGateCovered, kGateAbandoned, kGateFailed };
enum Step { kStepDone, kStepAnimating, kStepHolding, kStepWaiting };

static const int kMaxSlots = 16;

struct Look {
  double l, t, r, b;  // the window's edges, physical px
  double radius;
  double alpha;
};

// Who cloaked a window: this mod, and what the app itself last asked for
// meanwhile (-1 nothing, 0 uncloaked, 1 cloaked). The frame of an opening Store app
// is transparent instead (MakeTransparent).
struct Cloak {
  bool ours = false;
  int app = -1;
  bool transparent = false;
};

// An animation's own state, used by the animation thread alone. A claimed slot
// starts with these defaults.
struct Animation {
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
  bool measured = false;      // the values above are this animation's own
  bool measureFailed = false;  // they are out of date (see ReadFrame)
  // A move's thumbnail source (see UpdateSourceScale): its shape and scale,
  // measured before the move, and drawnW/H, the size in window px of the
  // window as the app last drew it.
  bool srcWindowShaped = false;
  double srcSx = 1.0, srcSy = 1.0;
  double drawnW = 0.0, drawnH = 0.0;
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
  // Continues another animation, from its look and at its width velocity
  // (px/s), which a spring keeps.
  bool adopted = false;
  double adoptVelPx = 0.0;
  long long lastStepQpc = 0;
  bool moved = false;  // a move's window has left where it was
  long long takenOverQpc = 0;
  long long readyQpc = 0;
  int handoffFrames = 0;
  int coverFrames = 0;
  long long hiddenSince = 0;
  long long visibleSince = 0;  // while kShowing
  // Diagnostics.
  long long startQpc = 0;
  long long shownQpc = 0;
  int frames = 0;
  double maxStepMs = 0.0;
};

struct Slot : Animation {
  std::atomic<int> state{kFree};
  // The animation thread holds one reference; a hook holds another while it
  // may still touch the slot. The slot is free again when both let go.
  std::atomic<int> refs{0};
  // The window, for as long as this slot owns its cloak and transitions: the
  // hooks look the slot up by it. Ownership is given up by clearing it, and
  // whoever clears it (HandBack, or a close that takes the window over) gives
  // the window back.
  std::atomic<HWND> key{nullptr};

  // Written by the claiming hook before the slot is published.
  HWND target = nullptr;
  int kind = kOpen;
  Settings s;
  long long requestQpc = 0;

  // Shared with the hooks.
  std::atomic<bool> cloakedByUs{false};  // see Cloak
  std::atomic<int> appCloak{-1};
  std::atomic<bool> transparent{false};
  std::atomic<bool> appUncloaked{false};
  std::atomic<long long> lastPaint{0};
  std::atomic<bool> paintDone{false};
  std::atomic<int> gate{kGateWaiting};
  HANDLE gateEvent = nullptr;
  // Whether the overlay shows the window's live content. A window must not be
  // destroyed while it does: its composition thumbnail would turn into DWM's
  // placeholder image. contentEvent is set once DWM has taken the content off
  // screen, and dropContent asks for that at once.
  std::atomic<bool> showingContent{false};
  std::atomic<bool> dropContent{false};
  HANDLE contentEvent = nullptr;
  // When the window was let go to be hidden or destroyed (QPC), or 0. It stays
  // cloaked until it is gone, and the hook's reference with it (Leave).
  std::atomic<long long> leaving{0};
};

static Slot g_slots[kMaxSlots];
static std::atomic<int> g_activeSlots{0};
static HANDLE g_wakeEvent = nullptr;
static HANDLE g_animThread = nullptr;
static SRWLOCK g_threadLock = SRWLOCK_INIT;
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
    static_cast<Animation&>(a) = {};
    a.target = hwnd;
    a.kind = kind;
    a.s = s;
    a.requestQpc = QpcNow();
    a.cloakedByUs.store(false);
    a.appCloak.store(-1);
    a.transparent.store(false);
    a.appUncloaked.store(false);
    a.lastPaint.store(0);
    a.paintDone.store(false);
    a.gate.store(kGateWaiting);
    a.showingContent.store(false);
    a.dropContent.store(false);
    a.leaving.store(0);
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

static Cloak CloakOf(Slot* a) {
  return {a->cloakedByUs.load(), a->appCloak.load(), a->transparent.load()};
}

// Puts the window back the way the app wants it: visible unless the app asked
// for its own cloak while we held ours. Every animated window ends here. The
// window manager mark (MarkAnimationCloak) goes after the uncloak: a window
// the app keeps cloaked then reads as hidden.
static void GiveBackWindow(HWND h, const Cloak& c) {
  if (!IsWindow(h)) return;
  if (c.ours || c.app != -1) SetCloak(h, c.app == 1);
  if (c.transparent) MakeOpaque(h);
  ClearAnimationCloak(h);
  SetTransitionsDisabled(h, false);
}

// Held while a slot gives up its window and while a hook records what the app
// asks of the cloak. The app's request is then either recorded before the window
// is given back, or applied after it; between the two it would be undone, and
// the window could stay invisible. Re-entrant (not an SRWLOCK), because Windows
// can call the app back on this thread when the cloak changes.
static CRITICAL_SECTION g_cloakLock;

// Takes window `h` from the slot, if it still owns it, for a close to continue.
static bool TakeOver(Slot* a, HWND h, Cloak* cloak) {
  EnterCriticalSection(&g_cloakLock);
  HWND expected = h;
  const bool owned = a->key.compare_exchange_strong(expected, nullptr);
  if (owned) *cloak = CloakOf(a);
  LeaveCriticalSection(&g_cloakLock);
  return owned;
}

// Gives the window back if this slot still owns it.
static bool HandBack(Slot* a) {
  EnterCriticalSection(&g_cloakLock);
  Cloak cloak;
  const bool owned = TakeOver(a, a->target, &cloak);
  if (owned) GiveBackWindow(a->target, cloak);
  LeaveCriticalSection(&g_cloakLock);
  return owned;
}

// An opening or moving window that a close took over. This animation keeps
// its look until the close continues from it (see FindDonor).
static bool TakenOver(Slot* a) {
  return HoldsCloak(a->kind) && a->phase != kHandoff && !a->key.load();
}

// Gives a leaving window back now that it is gone (which shows nothing), or is
// not going after all: an app can refuse a hide. Its thread does so as Windows
// reports the change, or else the animation thread, a second later.
static void FinishLeaving(Slot* a) {
  if (!a->leaving.exchange(0)) return;
  GiveBackWindow(a->target, CloakOf(a));
  UnrefSlot(a);
}

static void FinishLeaving(HWND h) {
  if (g_activeSlots.load(std::memory_order_relaxed) == 0) return;
  for (Slot& a : g_slots) {
    if (a.leaving.load() && a.target == h) FinishLeaving(&a);
  }
}

static bool IsLeaving(HWND h) {
  for (Slot& a : g_slots) {
    if (a.leaving.load() && a.target == h) return true;
  }
  return false;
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

// The window of `a` is on its way out. Takes over the caller's reference.
static void Leave(Slot* a) {
  a->leaving.store(QpcNow());
  Wake();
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
    if (a->measured) {
      // The thumbnail still shows the window; ReadFrame measures again.
      if (!a->measureFailed) {
        Wh_Log(L"%s: source size %s %ldx%ld, the last one kept", KindName(a->kind), sized ? L"ok" : L"failed",
               src.cx, src.cy);
      }
      a->measureFailed = true;
      return;
    }
    Wh_Log(L"%s: no content, source size %s %ldx%ld", KindName(a->kind), sized ? L"ok" : L"failed",
           src.cx, src.cy);
    ReleaseContent(a);
    return;
  }
  a->measured = true;
  a->measureFailed = false;
  const double frameErr = std::fabs(src.cx * fh - src.cy * fw);
  const double windowErr = std::fabs(src.cx * wh - src.cy * ww);
  const bool windowShaped = windowErr < frameErr;
  if (a->kind == kMove) {
    // A thumbnail made for one source size shows a resized window's new size
    // unscaled until it is remade, a frame after the resize. A move's has no
    // source rectangle instead: DWM stretches the whole source over it on
    // every frame, so the resize changes nothing here. The source's shape and
    // scale are the window's own, measured once, before the move.
    if (!a->contentSize.cx) {
      a->srcWindowShaped = windowShaped;
      a->srcSx = src.cx / (a->srcWindowShaped ? ww : fw);
      a->srcSy = src.cy / (a->srcWindowShaped ? wh : fh);
      if (!SetLayerThumb(a->ov->host, a->ov->contentLayer, a->target, {0, 0, src.cx, src.cy}, true)) {
        Wh_Log(L"%s: no content, composition thumbnail failed", KindName(a->kind));
        ReleaseContent(a);
        return;
      }
      a->contentSize = src;
    }
    // The window as the app last drew it, in window px: it keeps its old size
    // until the app draws again.
    const double insW = a->insets.left + a->insets.right;
    const double insH = a->insets.top + a->insets.bottom;
    a->drawnW = src.cx / a->srcSx + (a->srcWindowShaped ? 0.0 : insW);
    a->drawnH = src.cy / a->srcSy + (a->srcWindowShaped ? 0.0 : insH);
    // The visible frame in the thumbnail's units: all of it, or the window
    // without its invisible borders.
    const double D = a->contentSize.cx, E = a->contentSize.cy;
    a->srcX = a->srcWindowShaped ? a->insets.left * D / ww : 0.0;
    a->srcY = a->srcWindowShaped ? a->insets.top * E / wh : 0.0;
    a->srcW = a->srcWindowShaped ? fw * D / ww : D;
    a->srcH = a->srcWindowShaped ? fh * E / wh : E;
    return;
  }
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
  } else if (a->contentLive && a->measureFailed) {
    UpdateSourceScale(a);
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

  // The content fills the rectangle. A move stretches it (niri also fades from
  // the window's old image); otherwise, when the two differ in shape (an
  // animation that took over another's), it is cropped to it.
  if (a->contentLive) {
    const double kx = w / a->srcW;
    const double ky = h / a->srcH;
    if (a->kind == kMove) {
      SetLayerTransform(o->contentLayer, kx, ky, L - a->srcX * kx, T - a->srcY * ky);
    } else {
      const double kk = kx > ky ? kx : ky;
      const double cx0 = a->srcX + (a->srcW - w / kk) / 2.0;
      const double cy0 = a->srcY + (a->srcH - h / kk) / 2.0;
      SetLayerTransform(o->contentLayer, kk, kk, L - cx0 * kk, T - cy0 * kk);
    }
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
  return HoldsCloak(a->kind) ? a->frame : a->closeTarget;
}

static bool ViaTaskbar(Slot* a) {
  return a->s.viaTaskbar && (a->kind == kMinimize || a->kind == kRestore);
}

// Where a fresh animation starts: an open or restore from the window at its
// popin size (or the taskbar), invisible; a close, hide, minimize or move from
// the window itself.
static Look FreshStart(Slot* a) {
  if (!IsOpenKind(a->kind)) return LookAt(a->frame, a->rWin, 1.0);
  if (ViaTaskbar(a)) return LookAt(TaskbarRect(a), 0.0, 0.0);
  return LookAt(ScaleRect(a->frame, a->m.scale), a->rWin, 0.0);
}

// Starts the motion at `from`, at rest.
static void StartMotion(Slot* a, const Look& from) {
  a->from = from;
  const RECT& to = MotionTarget(a);
  a->clockMs = 0.0;
  a->springP = a->springV = 0.0;
  a->springDone = false;
  const double travel = std::fmax(std::fmax(std::fabs(a->from.l - to.left), std::fabs(a->from.t - to.top)),
                                  std::fmax(std::fabs(a->from.r - to.right), std::fabs(a->from.b - to.bottom)));
  a->springPx = travel > 1.0 ? travel : 1.0;
}

static void BeginMotion(Slot* a) {
  if (!a->adopted) {
    StartMotion(a, FreshStart(a));
    return;
  }
  StartMotion(a, a->from);
  // A spring carries on at the speed of the animation it took over.
  const RECT& to = MotionTarget(a);
  const double dw = (to.right - to.left) - (a->from.r - a->from.l);
  if (std::fabs(dw) >= 1.0) a->springV = a->adoptVelPx / dw;
}

static void AdvanceMotion(Slot* a, double dtMs) {
  const double dt = dtMs * a->speed;
  a->clockMs += dt;
  if (!IsSpring(a->m.curve) || a->springDone) return;
  AdvanceSpring(a->m.curve, &a->springP, &a->springV, dt / 1000.0);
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
  if (IsSpring(a->m.curve)) return a->springP;
  return a->m.ms > 0 ? Ease(a->m.curve, a->clockMs / a->m.ms) : 1.0;
}

static bool MotionDone(Slot* a) {
  const bool moved = IsSpring(a->m.curve) ? a->springDone : a->clockMs >= a->m.ms;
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

// How fast the motion's progress is changing, per second.
static double ProgressRate(Slot* a) {
  if (IsSpring(a->m.curve)) return a->springV * a->speed;  // 0 once done
  if (a->m.ms <= 0 || a->clockMs >= a->m.ms) return 0.0;
  const double x = a->clockMs / a->m.ms;
  const double h = 0.001;
  return (Ease(a->m.curve, x + h) - Ease(a->m.curve, x)) / h * 1000.0 / a->m.ms * a->speed;
}

// How fast the window's width is changing (px/s), for an animation that takes
// this one over.
static double WidthVelocity(Slot* a) {
  if (a->phase != kAnimate) return 0.0;
  const RECT& to = MotionTarget(a);
  return ProgressRate(a) * ((to.right - to.left) - (a->from.r - a->from.l));
}

// A move whose window got a new frame: the motion continues from where it is
// on screen towards the new frame, at its current speed, as Hyprland and niri
// retarget a window that moves again.
static void Retarget(Slot* a, const RECT& oldTo) {
  const double rate = ProgressRate(a);
  const double oldD[4] = {oldTo.left - a->from.l, oldTo.top - a->from.t, oldTo.right - a->from.r,
                          oldTo.bottom - a->from.b};
  StartMotion(a, a->cur);
  a->readyQpc = 0;  // at rest again only at the new frame
  // The mark expires (AnimationProtocol::kCloakMaxAgeMs), and a window can keep moving
  // for longer. Not if a close took the window over: it is not this slot's to mark.
  EnterCriticalSection(&g_cloakLock);
  if (a->key.load()) MarkAnimationCloak(a->target);
  LeaveCriticalSection(&g_cloakLock);
  // The spring's new rate keeps the edge that travels farthest at its speed.
  const RECT& to = a->frame;
  const double d[4] = {to.left - a->from.l, to.top - a->from.t, to.right - a->from.r,
                       to.bottom - a->from.b};
  int e = 0;
  for (int i = 1; i < 4; i++) {
    if (std::fabs(d[i]) > std::fabs(d[e])) e = i;
  }
  if (IsSpring(a->m.curve) && std::fabs(d[e]) >= 1.0) a->springV = rate * oldD[e] / d[e];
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

// The overlay shows a closing window's image: the window is cloaked under it,
// and the hook goes on. False if the hook has given up waiting.
static bool CoverClosing(Slot* a) {
  int expected = kGateWaiting;
  if (!a->gate.compare_exchange_strong(expected, kGateCovered)) return false;
  if (SetCloak(a->target, true)) {
    a->cloakedByUs.store(true);
    // Taken over while opening: the cloak hides it now.
    if (a->transparent.load()) MakeOpaque(a->target);
  }
  a->phase = kAnimate;
  // DWM keeps drawing a minimized window's last frame in its thumbnails (the
  // taskbar's previews need it), so a minimize goes ahead now: the app is not
  // held, and a restore can continue this animation. A hidden window keeps its
  // frame only for some apps (File Explorer's turns into DWM's placeholder at
  // once), so a hide waits, as a close does, until the content is gone.
  if (a->kind == kMinimize) a->key.store(nullptr);
  SetEvent(a->gateEvent);
  return true;
}

// Ends the slot's hold on its window: an opening or moving one is given back,
// a hook still waiting for a closing one to be covered goes on without.
static void LetGo(Slot* a) {
  if (HoldsCloak(a->kind)) {
    HandBack(a);
    return;
  }
  int expected = kGateWaiting;
  a->gate.compare_exchange_strong(expected, kGateFailed);
  SetEvent(a->gateEvent);
}

// Reports the content gone (see Slot::showingContent) once DWM has applied
// its release. Called a frame after ReleaseContent, by when it has, so the
// wait costs nothing; at once when the slot ends.
static void SettleContentRelease(Slot* a) {
  if (a->contentLive || !a->showingContent.load()) return;
  g_dcomp->WaitForCommitCompletion();
  a->showingContent.store(false);
  SetEvent(a->contentEvent);
}

static void ReleaseContent(Slot* a) {
  if (a->ov && a->contentLive) {
    ClearLayerThumb(a->ov->contentLayer);
    g_dcomp->Commit();
  }
  a->contentLive = false;
  a->contentSize = {};
}

// ---------------------------------------------------------------------------
// Slot lifecycle on the animation thread
// ---------------------------------------------------------------------------

static void FinishSlot(Slot* a) {
  // An opening or moving window is back before its overlay goes; a closing one
  // only goes on once its content is gone (see Slot::showingContent).
  if (HoldsCloak(a->kind)) LetGo(a);
  ReleaseContent(a);
  SettleContentRelease(a);
  ReleaseOverlay(a->ov);
  a->ov = nullptr;
  if (!HoldsCloak(a->kind)) LetGo(a);
  if (a->transparent.load()) EndTransparency(a->target);
  if (a->startQpc) {
    Wh_Log(L"%s done: %d frames, max step %.2f ms, total %.0f ms", KindName(a->kind),
           a->frames, a->maxStepMs, QpcToMs(QpcNow() - a->requestQpc));
  }
  a->key.store(nullptr);
  // Parked until any hook still holding the slot lets go; never picked up again.
  a->state.store(kClaimed);
  UnrefSlot(a);
}

// A running animation of the same window that this one continues from: a
// close of a window that is still opening or moving (the hook took it over),
// or an open or restore of one that is still closing, hiding or minimizing.
static Slot* FindDonor(Slot* a) {
  if (a->kind == kMove) return nullptr;
  for (Slot& b : g_slots) {
    if (&b == a || b.state.load() != kActive || b.target != a->target || !b.ov) continue;
    if (IsOpenKind(a->kind) ? !HoldsCloak(b.kind) : TakenOver(&b)) return &b;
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
  a->phase = opening ? kWaitShown : (a->kind == kMove ? kAnimate : kCover);
  a->m = opening ? a->s.in : (a->kind == kMove ? a->s.move : a->s.out);
  a->startQpc = QpcNow();
  if (!IsWindow(h)) return false;
  // Kept out of screenshots and recordings, which the overlay would not be. Asked only
  // now, as Windows reports a hidden window as not protected.
  DWORD affinity = WDA_NONE;
  if (GetWindowDisplayAffinity(h, &affinity) && affinity != WDA_NONE) return false;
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
    // Taken over from an opening window, which this overlay already covers.
    if (!CoverClosing(a)) return false;
  }
  AnswerSentMessages();
  if (a->kind == kMove) {
    // Right above the window, so it stays under the windows that are over it,
    // and the hand-off changes nothing on screen.
    HWND above = GetWindow(h, GW_HWNDPREV);
    if (above == a->ov->host) above = GetWindow(above, GW_HWNDPREV);
    const bool topmost = (GetWindowLongW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (!topmost) {
      SetWindowPos(a->ov->host, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    SetWindowPos(a->ov->host, above ? above : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  } else {
    SetWindowPos(a->ov->host, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }
  wchar_t cls[64] = L"";
  GetClassNameW(h, cls, 64);
  Wh_Log(L"%s start: setup %.2f ms, %ldx%ld, radius %.1f, dpi %u, class %s", KindName(a->kind),
         QpcToMs(QpcNow() - a->startQpc), a->frame.right - a->frame.left,
         a->frame.bottom - a->frame.top, a->rWin, dpi, cls);
  return true;
}

// Ends an open or a move: the real window is uncloaked under the overlay,
// which shows exactly its image, and which StepSlot then takes away. A close
// that takes the window over at this very moment has it instead.
static int Reveal(Slot* a) {
  if (!HandBack(a)) return kStepHolding;
  a->phase = kHandoff;
  return kStepAnimating;
}

static int StepOpen(Slot* a, long long now, double dtMs) {
  HWND h = a->target;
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
  if (!a->contentLive) return Reveal(a);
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

  ApplyLook(a, MotionLook(a, a->rWin, 1.0));
  if (!MotionDone(a)) return kStepAnimating;
  if (!a->readyQpc) return kStepHolding;
  Wh_Log(L"%s reveal: shown at %.0f ms, ready at %.0f ms, revealed at %.0f ms",
         KindName(a->kind), QpcToMs(a->shownQpc - a->requestQpc),
         QpcToMs(a->readyQpc - a->requestQpc), QpcToMs(now - a->requestQpc));
  return Reveal(a);
}

static int StepClose(Slot* a, double dtMs) {
  // Asked to by a hook that cannot wait any longer, or destroyed by a path the
  // hooks do not hold: drop the content at once, which ends the animation.
  if (a->contentLive && (a->dropContent.load() || !IsWindow(a->target))) {
    Wh_Log(L"%s: content dropped (%s)", KindName(a->kind), a->dropContent.load() ? L"asked" : L"window gone");
    ReleaseContent(a);
  }
  if (!a->contentLive) return a->showingContent.load() ? kStepAnimating : kStepDone;
  const bool wasAnimating = a->phase == kAnimate;
  if (a->phase == kCover) {
    if (++a->coverFrames < 2) return kStepAnimating;
    if (!CoverClosing(a)) return kStepDone;
  }
  if (wasAnimating) AdvanceMotion(a, dtMs);
  const Look k = MotionLook(a, a->closeRadius, 0.0);
  ApplyLook(a, k);
  if (k.alpha <= 0.0 || MotionDone(a)) {
    // Faded out: the window may go once DWM has taken its image off screen.
    ReleaseContent(a);
    a->key.store(nullptr);
  }
  return kStepAnimating;
}

static int StepMove(Slot* a, long long now, double dtMs) {
  if (!IsWindowVisible(a->target) || IsIconic(a->target)) return kStepDone;
  const RECT before = a->frame;
  ReadFrame(a, false);
  if (!EqualRect(&before, &a->frame)) {
    Retarget(a, before);
    a->moved = true;
  } else {
    AdvanceMotion(a, dtMs);
  }
  // A resized app hands DWM its new size when it next draws.
  if (a->moved) UpdateSourceScale(a);
  if (!a->contentLive) return Reveal(a);
  ApplyLook(a, MotionLook(a, a->rWin, 1.0));
  // The window is moved right after it is covered; one that is not (the move
  // was refused, or changed nothing) is given back as it is.
  if (!a->moved) return QpcToMs(now - a->startQpc) > 250 ? Reveal(a) : kStepAnimating;
  if (!MotionDone(a)) return kStepAnimating;
  // At rest: handed back once the app has drawn its new size (the real window
  // would show its old drawing unstretched), or after half a second.
  if (!a->readyQpc) a->readyQpc = now;
  const bool drawn = std::fabs(a->drawnW - a->winSize.cx) <= 2.0 &&
                     std::fabs(a->drawnH - a->winSize.cy) <= 2.0;
  if (!drawn && QpcToMs(now - a->readyQpc) < 500) return kStepHolding;
  return Reveal(a);
}

static int StepSlot(Slot* a, long long now) {
  SettleContentRelease(a);
  const double dtMs = QpcToMs(now - a->lastStepQpc);
  a->lastStepQpc = now;
  if (!HoldsCloak(a->kind)) return StepClose(a, dtMs);

  if (a->dropContent.load() || !IsWindow(a->target)) return kStepDone;
  if (a->phase == kHandoff) {
    // The overlay stays up for two compositions, so the real window is on
    // screen underneath it before it goes.
    if (++a->handoffFrames >= 2 || !ReadFrame(a, false)) return kStepDone;
    ApplyLook(a, LookAt(a->frame, a->rWin, 1.0));
    return kStepAnimating;
  }
  if (TakenOver(a)) {
    if (!a->takenOverQpc) a->takenOverQpc = now;
    return QpcToMs(now - a->takenOverQpc) > 250 ? kStepDone : kStepHolding;
  }
  return a->kind == kMove ? StepMove(a, now, dtMs) : StepOpen(a, now, dtMs);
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

static bool HasSlotIn(int state) {
  for (Slot& a : g_slots) {
    if (a.state.load() == state) return true;
  }
  return false;
}

// Lets the app finish showing a window before doing any window work.
static void YieldToShows() {
  for (int i = 0; i < 20 && HasSlotIn(kShowing) && !g_unloading.load(); i++) {
    AnswerSentMessages();
    Sleep(1);
  }
  AnswerSentMessages();
}

// Whether a window has been visible, though cloaked, for a frame. Overlay work
// while the app is showing a window competes with it for the window manager's
// lock and measurably slows it down, and the app's call has normally returned by
// then (File Explorer's can take 150 ms).
static bool ShowSettled(Slot* a, long long now) {
  if (!IsWindowVisible(a->target) || IsIconic(a->target)) return false;
  // An app that has asked for its uncloak by now is still cloaked: it was only noted.
  if (!a->transparent.load() && !(GetCloakedFlags(a->target) & DWM_CLOAKED_APP)) return false;
  if (!a->visibleSince) a->visibleSince = now;
  return QpcToMs(now - a->visibleSince) >= 16.0;
}

// Done once per process, after it creates its first app window: the first
// window creation on a thread and the composition device are the expensive
// parts of an animation and would otherwise delay its first frame. It waits
// for the app to settle first and steps aside whenever the app is showing a
// window, so it never competes with the app's own startup. If the app shows
// its window before this has run, that animation simply sets things up itself.
static void Prewarm() {
  const long long q0 = QpcNow();
  if (WaitForSingleObject(g_wakeEvent, 50) == WAIT_OBJECT_0) SetEvent(g_wakeEvent);
  if (g_unloading.load() || HasSlotIn(kPending)) return;
  YieldToShows();
  Overlay* o = AcquireOverlay();
  if (!o) return;
  ReleaseOverlay(o);
  EnsureVsyncThread();
  Wh_Log(L"prewarm: %.2f ms", QpcToMs(QpcNow() - q0));
}

// The animation thread's message-only window. Other processes' copies of the
// mod find it by its class and process (FindAnimator): it tells them that the
// mod runs here, and they ask it (kMoveRequestMsg, wParam the window, sent) to
// cover one of this process's windows before they move it.
//
// Covering waits for DWM, a frame or so. MultiWM therefore first posts
// kPrepareMoveMsg (wParam the window) for every window a layout is about to
// move, so that all apps cover theirs at the same time, each with one wait. It
// is only a hint: the request that follows decides, and a window that is not
// moved after all is soon given back (StepMove).
static const UINT kMoveRequestMsg = WM_APP + 1;
// Explorer is about to show the frame of a Store app (AnnounceOpen).
static const UINT kOpenRequestMsg = WM_APP + 3;
// The answers to a move request. Preparing: this thread is busy, ask again.
enum MoveAnswer { kMoveUncovered, kMoveCovered, kMovePreparing };
// Set while this thread steps or starts animations. A request can arrive then
// (see AnswerSentMessages); its work must not nest.
static bool g_inSlotWork = false;
static void CoverForMove(HWND animator, HWND h);
static bool IsCovered(HWND h);
static void AnimateStoreOpen(HWND h);

static LRESULT CALLBACK AnimatorWndProc(HWND w, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (msg == kMoveRequestMsg || msg == AnimationProtocol::kPrepareMoveMsg) {
    if (g_inSlotWork) return kMovePreparing;
    g_inSlotWork = true;
    CoverForMove(w, (HWND)wParam);
    g_inSlotWork = false;
    return IsCovered((HWND)wParam) ? kMoveCovered : kMoveUncovered;
  }
  if (msg == kOpenRequestMsg) {
    AnimateStoreOpen((HWND)wParam);
    return IsCovered((HWND)wParam) ? kMoveCovered : kMoveUncovered;
  }
  return DefWindowProcW(w, msg, wParam, lParam);
}

static HWND FindAnimator(DWORD pid) {
  HWND w = nullptr;
  while ((w = FindWindowExW(HWND_MESSAGE, w, AnimationProtocol::kAnimatorClass, nullptr))) {
    DWORD owner = 0;
    if (GetWindowThreadProcessId(w, &owner) && owner == pid) break;
  }
  return w;
}

static void RegisterWindowClass(PCWSTR name, WNDPROC proc) {
  WNDCLASSEXW wc = {sizeof(wc)};
  wc.lpfnWndProc = proc;
  wc.hInstance = g_module;
  wc.lpszClassName = name;
  RegisterClassExW(&wc);
}

static void CloseHandleAndClear(HANDLE& h) {
  if (h) CloseHandle(h);
  h = nullptr;
}

// Everything this thread makes (window classes, windows, the pacing thread,
// the composition device) it also takes down before it ends.
static DWORD WINAPI AnimThreadProc(void*) {
  t_bypass = true;
  // The overlay never takes input. Without this, the thread's first window
  // creates an IME window and initializes text services, which loads DLLs
  // under the loader lock at the very moment the app is showing its window.
  ImmDisableIME(GetCurrentThreadId());
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  RegisterWindowClass(kOverlayClass, OverlayWndProc);
  RegisterWindowClass(AnimationProtocol::kAnimatorClass, AnimatorWndProc);
  Prewarm();
  const HWND animator = CreateWindowExW(0, AnimationProtocol::kAnimatorClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                        nullptr, g_module, nullptr);

  bool pacing = false;
  while (!g_unloading.load()) {
    bool animating = false;
    bool holding = false;
    bool waiting = false;
    // One timestamp for every window this frame, as niri does: the moment the
    // frame will be on screen, so frames stay evenly spaced even when this
    // loop runs late.
    const long long frameTime = PresentTime();
    g_inSlotWork = true;
    for (Slot& a : g_slots) {
      int st = a.state.load(std::memory_order_acquire);
      if (const long long since = a.leaving.load()) {
        holding = true;
        if (!IsWindow(a.target) || QpcToMs(QpcNow() - since) > 1000) FinishLeaving(&a);
      }
      if (st == kShowing) {
        // Not shown after all (an app can refuse a restore), or taken over by a close.
        if (!a.key.load() || (!a.visibleSince && QpcToMs(QpcNow() - a.requestQpc) > 1000)) {
          FinishSlot(&a);
          continue;
        }
        waiting = true;
        if (!ShowSettled(&a, QpcNow())) continue;
        a.state.store(st = kPending);
      }
      if (st == kPending) {
        a.state.store(kActive);
        if (!StartSlot(&a)) {
          FinishSlot(&a);
          continue;
        }
        st = kActive;
      }
      if (st != kActive) continue;
      const long long t0 = QpcNow();
      const int r = StepSlot(&a, frameTime);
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
    g_inSlotWork = false;
    PumpMessages();

    if (animating && EnsureVsyncThread()) {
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
    if (st == kShowing || st == kPending || st == kActive) FinishSlot(&a);
  }
  if (animator) DestroyWindow(animator);
  DestroyOverlays();
  UnregisterClassW(AnimationProtocol::kAnimatorClass, g_module);
  UnregisterClassW(kOverlayClass, g_module);
  if (g_vsyncThread) {
    SetEvent(g_vsyncRun);  // it sees g_unloading
    WaitForSingleObject(g_vsyncThread, INFINITE);
  }
  CloseHandleAndClear(g_vsyncThread);
  CloseHandleAndClear(g_vsyncRun);
  CloseHandleAndClear(g_frameEvent);
  return 0;
}
