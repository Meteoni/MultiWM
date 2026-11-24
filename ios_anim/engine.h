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
enum Phase { kWaitShown, kCover, kAnimate, kHold, kHandoff };
// Close handshake between the hook (which must not hide the window before the
// overlay covers it) and the animation thread.
enum Gate { kGateWaiting, kGateCovered, kGateProceed, kGateAbandoned, kGateFailed };
enum Step { kStepDone, kStepAnimating, kStepHolding, kStepWaiting };

static const int kMaxSlots = 16;
static const int kContentPieces = 3;

struct Look {
  double l, t, r, b;  // blob edges, physical px
  double radius;
  int panelA, iconA, contentA;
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
  HICON hookIcon = nullptr;

  // Shared with the hooks.
  std::atomic<bool> cancel{false};
  std::atomic<bool> cloakedByUs{false};
  std::atomic<int> appCloak{-1};  // the app's own cloak request: -1 none, 0, 1
  std::atomic<bool> appUncloaked{false};
  std::atomic<long long> lastPaint{0};
  std::atomic<bool> paintDone{false};
  std::atomic<int> gate{kGateWaiting};
  HANDLE gateEvent = nullptr;
  // A close of the process's last window holds the window for the whole
  // animation: the process usually exits right after, taking the overlay
  // (which lives in it) along.
  bool holdToEnd = false;

  // Animation thread only.
  int phase = kAnimate;
  Overlay* ov = nullptr;
  POINT hostOrg{};
  Thumb content[kContentPieces];
  bool contentLive = false;
  double scale = 1.0;
  RECT frame{};
  RECT insets{};
  SIZE winSize{};
  double srcScaleX = 1.0, srcScaleY = 1.0;
  RECT farRect{};
  double rFar = 0.0, rWin = 0.0;
  Spring spring;
  long long t0 = 0;
  double durMs = 0.0;
  double crossMs = 0.0;
  long long readyQpc = 0;
  long long handoffQpc = 0;
  double handoffDurMs = 0.0;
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
    a.hookIcon = nullptr;
    a.cancel.store(false);
    a.cloakedByUs.store(false);
    a.appCloak.store(-1);
    a.appUncloaked.store(false);
    a.lastPaint.store(0);
    a.paintDone.store(false);
    a.gate.store(kGateWaiting);
    a.holdToEnd = false;
    a.refs.store(1);
    if (!a.gateEvent) a.gateEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (a.gateEvent) ResetEvent(a.gateEvent);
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

static double WindowRadius(Slot* a) {
  HWND h = a->target;
  if (!g_isWin11 || IsZoomed(h)) return 0.0;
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

static void UpdateSourceScale(Slot* a) {
  SIZE src = {};
  if (a->content[1].h && SUCCEEDED(DwmQueryThumbnailSourceSize(a->content[1].h, &src)) &&
      src.cx > 0 && src.cy > 0 && a->winSize.cx > 0 && a->winSize.cy > 0) {
    a->srcScaleX = (double)src.cx / a->winSize.cx;
    a->srcScaleY = (double)src.cy / a->winSize.cy;
  } else {
    a->srcScaleX = a->srcScaleY = 1.0;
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
  if (resized && !force) {
    a->rWin = WindowRadius(a);
    if (a->contentLive) UpdateSourceScale(a);
  }
  return a->frame.right > a->frame.left && a->frame.bottom > a->frame.top;
}

// ---------------------------------------------------------------------------
// Applying a frame
// ---------------------------------------------------------------------------

static void SetThumb(Thumb& t, RECT dst, RECT src, int alpha, bool show) {
  if (!t.h) return;
  alpha = ClampInt(alpha, 0, 255);
  show = show && alpha > 0 && dst.right > dst.left && dst.bottom > dst.top &&
         src.right > src.left && src.bottom > src.top;
  DWM_THUMBNAIL_PROPERTIES p = {};
  if (!show) {
    if (!t.visible && t.alpha >= 0) return;
    p.dwFlags = DWM_TNP_VISIBLE;
    p.fVisible = FALSE;
    DwmUpdateThumbnailProperties(t.h, &p);
    t.visible = false;
    t.alpha = 0;
    return;
  }
  if (t.visible && t.alpha == alpha && EqualRect(&t.dst, &dst) && EqualRect(&t.src, &src)) {
    return;
  }
  p.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE | DWM_TNP_OPACITY |
              DWM_TNP_VISIBLE | DWM_TNP_SOURCECLIENTAREAONLY;
  p.rcDestination = dst;
  p.rcSource = src;
  p.opacity = (BYTE)alpha;
  p.fVisible = TRUE;
  p.fSourceClientAreaOnly = FALSE;
  DwmUpdateThumbnailProperties(t.h, &p);
  t.dst = dst;
  t.src = src;
  t.alpha = alpha;
  t.visible = true;
}

static void ApplyLook(Slot* a, const Look& k) {
  const int ox = a->hostOrg.x;
  const int oy = a->hostOrg.y;
  const int L = (int)std::lround(k.l) - ox;
  const int T = (int)std::lround(k.t) - oy;
  int R = (int)std::lround(k.r) - ox;
  int B = (int)std::lround(k.b) - oy;
  if (R < L + 2) R = L + 2;
  if (B < T + 2) B = T + 2;
  const int w = R - L;
  const int h = B - T;
  int rr = (int)std::lround(k.radius);
  rr = ClampInt(rr, 0, (w < h ? w : h) / 2);

  // Rounded blob: four scaled corners and three solid bands. The small-radius
  // tile is used whenever it is large enough, so the corners stay crisp near
  // the window's own radius.
  const SourceLayout& lay = a->ov->layout;
  const bool useB = rr <= lay.rsB;
  const int tx = useB ? lay.xB : 0;
  const int rs = useB ? lay.rsB : lay.rsA;
  const int tile = useB ? lay.tileB : lay.tileA;
  const int solid0 = lay.rsA + 2;
  const int solid1 = lay.rsA + SourceLayout::kSolid - 2;
  const RECT solid = {solid0, solid0, solid1, solid1};

  const RECT dTL = {L, T, L + rr, T + rr};
  const RECT dTR = {R - rr, T, R, T + rr};
  const RECT dBL = {L, B - rr, L + rr, B};
  const RECT dBR = {R - rr, B - rr, R, B};
  const RECT dTop = {L + rr, T, R - rr, T + rr};
  const RECT dMid = {L, T + rr, R, B - rr};
  const RECT dBot = {L + rr, B - rr, R - rr, B};
  const bool corners = rr > 0;

  SetThumb(a->ov->panel[0], dTL, {tx, 0, tx + rs, rs}, k.panelA, corners);
  SetThumb(a->ov->panel[1], dTR, {tx + tile - rs, 0, tx + tile, rs}, k.panelA, corners);
  SetThumb(a->ov->panel[2], dBL, {tx, tile - rs, tx + rs, tile}, k.panelA, corners);
  SetThumb(a->ov->panel[3], dBR, {tx + tile - rs, tile - rs, tx + tile, tile}, k.panelA,
           corners);
  SetThumb(a->ov->panel[4], dTop, solid, k.panelA, corners);
  SetThumb(a->ov->panel[5], dMid, solid, k.panelA, true);
  SetThumb(a->ov->panel[6], dBot, solid, k.panelA, corners);

  // The icon keeps its size, shrinking only when the blob is too small for it.
  if (lay.iconPx > 0) {
    int isz = lay.iconPx;
    const int fit = (int)((w < h ? w : h) * 0.68);
    if (isz > fit) isz = fit;
    const int ix = L + (w - isz) / 2;
    const int iy = T + (h - isz) / 2;
    SetThumb(a->ov->icon, {ix, iy, ix + isz, iy + isz},
             {lay.iconX, 0, lay.iconX + lay.iconPx, lay.iconPx}, k.iconA, isz >= 4);
  }

  // The app's live content, scaled to fill the blob (cropped to its aspect,
  // like iOS does) and kept out of the four corner squares.
  if (a->contentLive) {
    const double fsx = a->insets.left * a->srcScaleX;
    const double fsy = a->insets.top * a->srcScaleY;
    const double fsw = (a->frame.right - a->frame.left) * a->srcScaleX;
    const double fsh = (a->frame.bottom - a->frame.top) * a->srcScaleY;
    const double kx = w / fsw;
    const double ky = h / fsh;
    const double kk = kx > ky ? kx : ky;
    const double cx0 = fsx + (fsw - w / kk) / 2.0;
    const double cy0 = fsy + (fsh - h / kk) / 2.0;
    auto map = [&](const RECT& d) {
      RECT s;
      s.left = (LONG)std::lround(cx0 + (d.left - L) / kk);
      s.top = (LONG)std::lround(cy0 + (d.top - T) / kk);
      s.right = (LONG)std::lround(cx0 + (d.right - L) / kk);
      s.bottom = (LONG)std::lround(cy0 + (d.bottom - T) / kk);
      return s;
    };
    SetThumb(a->content[0], dTop, map(dTop), k.contentA, corners);
    SetThumb(a->content[1], dMid, map(dMid), k.contentA, true);
    SetThumb(a->content[2], dBot, map(dBot), k.contentA, corners);
  }
}

// ---------------------------------------------------------------------------
// Timelines
// ---------------------------------------------------------------------------

static Look OpenLook(Slot* a, long long now, double t) {
  const double e = a->spring(t);
  const RECT& f = a->frame;
  Look k;
  k.l = Lerp(a->farRect.left, f.left, e);
  k.t = Lerp(a->farRect.top, f.top, e);
  k.r = Lerp(a->farRect.right, f.right, e);
  k.b = Lerp(a->farRect.bottom, f.bottom, e);
  k.radius = Lerp(a->rFar, a->rWin, e);
  k.panelA = (int)std::lround(255.0 * Clamp01(t / 0.06));
  k.contentA = 0;
  if (a->readyQpc && a->contentLive) {
    // The content never fades in before the tile has been seen for a moment.
    long long from = a->t0 + MsToQpc(0.12 * a->durMs);
    if (a->readyQpc > from) from = a->readyQpc;
    if (now > from) {
      k.contentA = (int)std::lround(255.0 * SmoothStep(QpcToMs(now - from) / a->crossMs));
    }
  }
  k.iconA = k.panelA * (255 - k.contentA) / 255;
  return k;
}

static Look CloseLook(Slot* a, double t) {
  const double e = a->spring(t);
  const RECT& f = a->frame;
  Look k;
  k.l = Lerp(f.left, a->farRect.left, e);
  k.t = Lerp(f.top, a->farRect.top, e);
  k.r = Lerp(f.right, a->farRect.right, e);
  k.b = Lerp(f.bottom, a->farRect.bottom, e);
  k.radius = Lerp(a->rWin, a->rFar, e);
  const double crossT = a->crossMs / a->durMs;
  k.contentA = (int)std::lround(255.0 * (1.0 - SmoothStep(t / crossT)));
  const double fadeFrom = a->kind == kMinimize ? 0.55 : 0.45;
  const double keep = 1.0 - SmoothStep((t - fadeFrom) / (1.0 - fadeFrom));
  k.panelA = (int)std::lround(255.0 * keep);
  k.iconA = (int)std::lround((255 - k.contentA) * keep);
  return k;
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

static void UnregisterThumbs(Thumb* t, int count) {
  for (int i = 0; i < count; i++) {
    if (t[i].h) DwmUnregisterThumbnail(t[i].h);
    t[i] = Thumb();
  }
}

static void ReleaseContent(Slot* a) {
  UnregisterThumbs(a->content, kContentPieces);
  a->contentLive = false;
}

// For a close: the content has dissolved into the tile, so the window may now
// really go away. Wakes the hook that is holding it.
static void OpenGate(Slot* a, int value) {
  int g = a->gate.load();
  while ((g == kGateWaiting || g == kGateCovered) &&
         !a->gate.compare_exchange_weak(g, value)) {
  }
  if (a->gateEvent) SetEvent(a->gateEvent);
}

// ---------------------------------------------------------------------------
// Slot lifecycle on the animation thread
// ---------------------------------------------------------------------------

static void FinishSlot(Slot* a) {
  ReleaseContent(a);
  ReleaseOverlay(a->ov);
  a->ov = nullptr;
  if (IsOpenKind(a->kind)) {
    if (a->key.load()) {
      // Never revealed (cancelled, failed or unloading): give the window back.
      a->key.store(nullptr);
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

static bool StartSlot(Slot* a) {
  HWND h = a->target;
  a->phase = IsOpenKind(a->kind) ? kWaitShown : kCover;
  a->frames = 0;
  a->maxStepMs = 0;
  a->readyQpc = a->handoffQpc = a->shownQpc = 0;
  a->handoffFrames = a->coverFrames = 0;
  a->hiddenSince = 0;
  a->winSize = {};
  a->contentLive = false;
  a->startQpc = QpcNow();
  if (!IsWindow(h)) return false;
  // An opening window may not be visible yet: the slot is published before
  // the app's ShowWindow runs, so this setup overlaps with it.
  if (!ReadFrame(a, true)) return false;

  MONITORINFO mi = {sizeof(mi), {}, {}, 0};
  if (!GetMonitorInfoW(MonitorFromRect(&a->frame, MONITOR_DEFAULTTONEAREST), &mi)) {
    return false;
  }

  AnswerSentMessages();
  a->ov = AcquireOverlay();
  if (!a->ov) return false;
  // The host covers the window's monitor. It is only moved when that changes,
  // and it is shown (topmost) with a single call once the first frame is set.
  RECT hostRect;
  UnionRect(&hostRect, &mi.rcMonitor, &a->frame);
  if (!EqualRect(&hostRect, &a->ov->hostRect)) {
    SetWindowPos(a->ov->host, nullptr, hostRect.left, hostRect.top,
                 hostRect.right - hostRect.left, hostRect.bottom - hostRect.top,
                 SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOREDRAW);
    a->ov->hostRect = hostRect;
  }
  a->hostOrg = {hostRect.left, hostRect.top};
  const UINT dpi = GetDpiForWindow(a->ov->host);
  a->scale = dpi ? dpi / 96.0 : 1.0;
  a->rWin = WindowRadius(a);

  AnswerSentMessages();
  POINT cursor;
  const bool onTaskbar = CursorOnTaskbar(&cursor);
  POINT farPt = {(a->frame.left + a->frame.right) / 2, (a->frame.top + a->frame.bottom) / 2};
  // Minimizing goes to the taskbar; restoring and opening from a taskbar or
  // tray button grow out of it; hiding into the tray goes back to it. A plain
  // close collapses in place.
  if (a->kind == kMinimize) {
    farPt = onTaskbar ? cursor : TaskbarPoint(a->frame, mi);
  } else if (onTaskbar && a->kind != kClose) {
    farPt = cursor;
  }
  const double farSize = a->s.tileSize * a->scale * (a->kind == kMinimize ? 0.5 : 1.0);
  a->farRect = {(LONG)std::lround(farPt.x - farSize / 2),
                (LONG)std::lround(farPt.y - farSize / 2),
                (LONG)std::lround(farPt.x + farSize / 2),
                (LONG)std::lround(farPt.y + farSize / 2)};
  a->rFar = farSize * 0.2237;  // the corner radius of an iOS app icon
  if (IsOpenKind(a->kind)) {
    // Emerge just above (or beside) a taskbar button rather than under it.
    const RECT& w = mi.rcWork;
    const LONG fw = a->farRect.right - a->farRect.left;
    const LONG fh = a->farRect.bottom - a->farRect.top;
    LONG dx = 0, dy = 0;
    if (a->farRect.left < w.left) dx = w.left - a->farRect.left;
    if (a->farRect.right > w.right) dx = w.right - a->farRect.right;
    if (a->farRect.top < w.top) dy = w.top - a->farRect.top;
    if (a->farRect.bottom > w.bottom) dy = w.bottom - a->farRect.bottom;
    if (fw <= w.right - w.left && fh <= w.bottom - w.top) OffsetRect(&a->farRect, dx, dy);
  }

  const int iconPx = ClampInt((int)std::lround(a->s.iconSize * a->scale), 0, 256);
  HICON icon = nullptr;
  if (iconPx > 0) {
    icon = ExeIcon(iconPx);
    if (!icon) icon = a->hookIcon;
    if (!icon) icon = (HICON)GetClassLongPtrW(h, GCLP_HICON);
    if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);
  }
  // Depends only on the settings and the monitor's scale, so the source is
  // normally reused as it is.
  const double tileR = a->s.tileSize * a->scale * 0.2237;
  const double largeR = tileR > a->rWin ? tileR : a->rWin;
  if (!PrepareSource(a->ov, TileColor(a->s.background), icon, iconPx,
                     (int)std::ceil(largeR), (int)std::ceil(a->rWin))) {
    return false;
  }

  AnswerSentMessages();
  // The live content is drawn above the tile and the icon.
  a->contentLive = true;
  for (Thumb& t : a->content) {
    if (FAILED(DwmRegisterThumbnail(a->ov->host, h, &t.h))) {
      ReleaseContent(a);
      break;
    }
  }
  if (a->contentLive) UpdateSourceScale(a);

  a->spring.Init(a->s.bounce);
  a->durMs = IsOpenKind(a->kind) ? a->s.openMs : a->s.closeMs;
  if (IsOpenKind(a->kind)) {
    a->crossMs = ClampInt((int)(a->durMs * 0.3), 60, 160);
  } else {
    a->crossMs = ClampInt((int)(a->durMs * 0.25), 50, 120);
    if (a->crossMs > a->durMs * 0.6) a->crossMs = a->durMs * 0.6;
  }

  const long long now = QpcNow();
  a->t0 = now;
  if (IsOpenKind(a->kind)) {
    if (a->kind == kRestore) a->readyQpc = now;
    ApplyLook(a, OpenLook(a, now, 0.0));
  } else {
    // A close starts on the window's exact image; the window is only cloaked
    // once this frame is on screen.
    ApplyLook(a, CloseLook(a, 0.0));
  }
  AnswerSentMessages();
  SetWindowPos(a->ov->host, HWND_TOPMOST, 0, 0, 0, 0,
               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
  Wh_Log(L"%s start: setup %.2f ms, %ldx%ld, radius %.1f, dpi %u", KindName(a->kind),
         QpcToMs(QpcNow() - a->startQpc), a->frame.right - a->frame.left,
         a->frame.bottom - a->frame.top, a->rWin, dpi);
  return true;
}
static int StepOpen(Slot* a, long long now) {
  HWND h = a->target;
  if (a->cancel.load() || !IsWindow(h)) return kStepDone;
  const bool shown = IsWindowVisible(h) && !IsIconic(h);

  if (a->phase == kWaitShown) {
    // The app's ShowWindow is still running. The timeline starts when the
    // window really becomes visible, which is when it would have appeared.
    if (!shown) {
      if (QpcToMs(now - a->startQpc) > 1000) return kStepDone;
      return kStepWaiting;
    }
    a->shownQpc = now;
    a->t0 = now;
    a->phase = kAnimate;
    ReadFrame(a, true);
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

  if (a->phase == kAnimate) {
    const double t = QpcToMs(now - a->t0) / a->durMs;
    if (t < 1.0) {
      ApplyLook(a, OpenLook(a, now, t));
      return kStepAnimating;
    }
    a->phase = kHold;
  }

  Look k = OpenLook(a, now, 1.0);
  if (a->phase == kHold) {
    if (!a->readyQpc) {
      ApplyLook(a, k);  // follows the window if the app moves it
      return kStepHolding;
    }
    // Reveal the real window the moment it is ready. It sits under the
    // overlay, which is pixel-aligned with it, then the overlay goes away.
    a->key.store(nullptr);
    RestoreTargetCloak(a);
    SetTransitionsDisabled(h, false);
    a->handoffDurMs = a->s.handoffMs * (255 - k.contentA) / 255.0;
    a->phase = kHandoff;
    Wh_Log(L"%s reveal: shown at %.0f ms, ready at %.0f ms, revealed at %.0f ms",
           KindName(a->kind), QpcToMs(a->shownQpc - a->requestQpc),
           QpcToMs(a->readyQpc - a->requestQpc), QpcToMs(now - a->requestQpc));
  }

  // Keep the overlay up for two compositions so the real window is on screen
  // underneath it before the overlay starts to fade.
  if (a->handoffFrames < 2) {
    a->handoffFrames++;
    a->handoffQpc = now;
    ApplyLook(a, k);
    return kStepAnimating;
  }
  const double f = a->handoffDurMs > 0 ? QpcToMs(now - a->handoffQpc) / a->handoffDurMs : 1.0;
  if (f >= 1.0) return kStepDone;
  const double keep = 1.0 - SmoothStep(f);
  k.panelA = (int)std::lround(k.panelA * keep);
  k.iconA = (int)std::lround(k.iconA * keep);
  k.contentA = (int)std::lround(k.contentA * keep);
  ApplyLook(a, k);
  return kStepAnimating;
}

static int StepClose(Slot* a, long long now) {
  if (a->phase == kCover) {
    if (++a->coverFrames < 2) return kStepAnimating;
    int expected = kGateWaiting;
    if (!a->gate.compare_exchange_strong(expected, kGateCovered)) return kStepDone;
    if (IsWindow(a->target) && SetCloak(a->target, true)) a->cloakedByUs.store(true);
    a->t0 = now;
    a->phase = kAnimate;
  }
  const double t = QpcToMs(now - a->t0) / a->durMs;
  const Look k = CloseLook(a, t > 1.0 ? 1.0 : t);
  if (a->contentLive && k.contentA <= 0) {
    ReleaseContent(a);
    a->key.store(nullptr);
    if (!a->holdToEnd) OpenGate(a, kGateProceed);
  }
  ApplyLook(a, k);
  return t >= 1.0 ? kStepDone : kStepAnimating;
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

static DWORD WINAPI VsyncThreadProc(void*) {
  while (!g_unloading.load()) {
    WaitForSingleObject(g_vsyncRun, INFINITE);
    if (g_unloading.load()) break;
    if (FAILED(DwmFlush())) Sleep(8);
    SetEvent(g_frameEvent);
  }
  return 0;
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
// window creation on a thread, the icon extraction and the first render are
// the expensive parts of an animation and would otherwise delay its first
// frame. It waits for the app to settle first and steps aside whenever the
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
  YieldToShows();
  const Settings s = GetSettings();
  const double scale = GetDpiForSystem() / 96.0;
  const int iconPx = ClampInt((int)std::lround(s.iconSize * scale), 0, 256);
  HICON icon = iconPx > 0 ? ExeIcon(iconPx) : nullptr;
  YieldToShows();
  const double rFar = s.tileSize * scale * 0.2237;
  const double rWin = g_isWin11 ? s.cornerRadius * scale : 0.0;
  PrepareSource(o, TileColor(s.background), icon, iconPx,
                (int)std::ceil(rFar > rWin ? rFar : rWin), (int)std::ceil(rWin));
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
      const int r = IsOpenKind(a.kind) ? StepOpen(&a, t0) : StepClose(&a, t0);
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