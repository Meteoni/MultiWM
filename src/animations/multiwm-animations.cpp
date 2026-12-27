// ==WindhawkMod==
// @id              multiwm-animations
// @name            MultiWM Animations
// @description     Hyprland-style animations for opening, closing, minimizing and moving windows. MultiWM not required.
// @version         1.0.0
// @author          meteoni
// @github          https://github.com/Meteoni
// @include         *
// @exclude         ShellExperienceHost.exe
// @exclude         StartMenuExperienceHost.exe
// @exclude         SearchHost.exe
// @exclude         SearchApp.exe
// @exclude         LockApp.exe
// @exclude         TextInputHost.exe
// @exclude         Widgets.exe
// @exclude         WidgetBoard.exe
// @exclude         SystemSettings.exe
// @exclude         PhoneExperienceHost.exe
// @exclude         GameBarPresenceWriter.exe
// @exclude         RuntimeBroker.exe
// @exclude         dllhost.exe
// @exclude         sihost.exe
// @exclude         taskhostw.exe
// @exclude         ctfmon.exe
// @exclude         CredentialUIBroker.exe
// @exclude         backgroundTaskHost.exe
// @exclude         SecurityHealthSystray.exe
// @exclude         msedgewebview2.exe
// @exclude         dwm.exe
// @compilerOptions -lcomctl32 -ldwmapi -luser32 -limm32
// @license         MIT
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# MultiWM Animations

Animates windows when they open, close, minimize, restore and move, in the style
of the Linux compositors Hyprland and niri.

![MultiWM without animations on the left, with them on the right](https://raw.githubusercontent.com/Meteoni/meteoni-assets/main/MultiWM/MultiWM-Animations.gif)

*Left: MultiWM and its companion. Right: with this mod added, in the Hyprland style.*

Works on its own. With [MultiWM](https://windhawk.net/mods/multiwm), tiles glide
together and new windows animate straight into their tile.

An animation that is interrupted continues from where it is: closing a window
that is still opening doesn't make it jump.

Windows 11 only.

## Styles

- **Hyprland**: windows grow and shrink slightly, with a springy motion.
- **niri**: windows grow from half their size, quickly and without a bounce.
- **Custom**: your own sizes, curves and durations.

## Tiling

When another app moves or resizes a window, it glides to its new place. This
works best with [MultiWM](https://windhawk.net/mods/multiwm): the tiles move
together, and a new window animates straight into its tile.

Other window animation mods focus on single windows opening, closing or
minimizing. This one is built for window managers, where several windows move at
once.

## Notes

- If another mod changes the corner radius of your windows, set **Window corner
  radius** to the same value.
- Turn off the open and close animations of other window animation mods.
- Windows have no shadow while they animate.
- Nothing animates over Remote Desktop, or while **Animation effects** is off in
  Windows' accessibility settings.
- Apps that Titlebar For Everyone runs in don't animate: it changes a window this
  mod needs. After turning it off there, restart those apps.
- Moves aren't animated when an app moves another app's window without waiting
  for it (`SWP_ASYNCWINDOWPOS`).
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- preset: hyprland
  $name: Style
  $options:
  - hyprland: Hyprland
  - niri: niri
  - custom: Custom (set below)
- openAnimation: true
  $name: Animate opening
- closeAnimation: true
  $name: Animate closing
- minimizeRestore: true
  $name: Animate minimizing and restoring
  $description: Uses the close and open animations, which must be on too.
- minimizeStyle: inPlace
  $name: Minimize style
  $options:
  - inPlace: In place
  - taskbar: Into the taskbar
- windowMoves: true
  $name: Animate moves
  $description: When another app, such as a tiling window manager, moves or resizes a window.
- hideAsClose: true
  $name: Animate closing to the tray
  $description: Play the close animation when an app hides its window.
- animateDialogs: false
  $name: Animate dialogs
- maxWait: 5000
  $name: Longest wait for an app (ms)
  $description: >-
    A new window animates once the app has drawn it, or after this time, 8000
    at most. 0 animates right away.
- cornerRadius: 8
  $name: Window corner radius
  $description: The Windows 11 default is 8.
- custom:
  - openScale: 87
    $name: Open size (%)
    $description: The size a window opens from.
  - openCurve: spring
    $name: Open curve
    $options:
    - spring: Spring (Hyprland)
    - niriSpring: Spring without a bounce (niri)
    - easeOutQuint: Ease out (quint)
    - easeOutExpo: Ease out (expo)
    - easeOutCubic: Ease out (cubic)
    - easeOutQuad: Ease out (quad)
    - almostLinear: Almost linear
    - linear: Linear
  - openDuration: 410
    $name: Open duration (ms)
  - fadeInDuration: 173
    $name: Fade in (ms)
    $description: 0 fades with the motion.
  - closeScale: 87
    $name: Close size (%)
    $description: The size a window closes to.
  - closeCurve: linear
    $name: Close curve
    $options:
    - spring: Spring (Hyprland)
    - niriSpring: Spring without a bounce (niri)
    - easeOutQuint: Ease out (quint)
    - easeOutExpo: Ease out (expo)
    - easeOutCubic: Ease out (cubic)
    - easeOutQuad: Ease out (quad)
    - almostLinear: Almost linear
    - linear: Linear
  - closeDuration: 149
    $name: Close duration (ms)
  - fadeOutDuration: 146
    $name: Fade out (ms)
    $description: 0 fades with the motion.
  - moveCurve: spring
    $name: Move curve
    $options:
    - spring: Spring (Hyprland)
    - niriSpring: Spring without a bounce (niri)
    - easeOutQuint: Ease out (quint)
    - easeOutExpo: Ease out (expo)
    - easeOutCubic: Ease out (cubic)
    - easeOutQuad: Ease out (quad)
    - almostLinear: Almost linear
    - linear: Linear
  - moveDuration: 479
    $name: Move duration (ms)
  $name: Custom style
  $description: Used when Style is Custom. Springs ignore the durations.
*/
// ==/WindhawkModSettings==

#include "../shared/animation_protocol.h"

#include "common.h"
#include "curves.h"
#include "panel.h"
#include "store_apps.h"
#include "engine.h"

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

static int CurveSetting(PCWSTR name, int fallback) {
  PCWSTR value = Wh_GetStringSetting(name);
  const int index = CurveIndex(value, fallback);
  Wh_FreeStringSetting(value);
  return index;
}

static Motion CustomMotion(PCWSTR scale, PCWSTR curve, int curveFallback, PCWSTR duration,
                           PCWSTR fade) {
  Motion m;
  m.scale = ClampInt(Wh_GetIntSetting(scale), 10, 100) / 100.0;
  m.curve = CurveSetting(curve, curveFallback);
  m.ms = ClampInt(Wh_GetIntSetting(duration), 0, 3000);
  m.fadeMs = ClampInt(Wh_GetIntSetting(fade), 0, 3000);
  return m;
}

static void LoadSettings() {
  Settings s;
  s.open = Wh_GetIntSetting(L"openAnimation") != 0;
  s.close = Wh_GetIntSetting(L"closeAnimation") != 0;
  s.minimizeRestore = Wh_GetIntSetting(L"minimizeRestore") != 0;
  PCWSTR minimizeStyle = Wh_GetStringSetting(L"minimizeStyle");
  s.viaTaskbar = wcscmp(minimizeStyle, L"taskbar") == 0;
  Wh_FreeStringSetting(minimizeStyle);
  s.moves = Wh_GetIntSetting(L"windowMoves") != 0;
  s.hideAsClose = Wh_GetIntSetting(L"hideAsClose") != 0;
  s.dialogs = Wh_GetIntSetting(L"animateDialogs") != 0;
  s.maxWaitMs = ClampInt(Wh_GetIntSetting(L"maxWait"), 0, 8000);  // below AnimationProtocol::kCloakMaxAgeMs
  s.cornerRadius = ClampInt(Wh_GetIntSetting(L"cornerRadius"), 0, 64);
  PCWSTR preset = Wh_GetStringSetting(L"preset");
  if (wcscmp(preset, L"niri") == 0) {
    // niri's window-open, window-close and window-movement defaults.
    s.in = {0.5, kEaseOutExpo, 150, 0};
    s.out = {0.8, kEaseOutQuad, 150, 0};
    s.move = {1.0, kNiriSpring, 0, 0};
  } else if (wcscmp(preset, L"custom") == 0) {
    s.in = CustomMotion(L"custom.openScale", L"custom.openCurve", kSpring, L"custom.openDuration",
                        L"custom.fadeInDuration");
    s.out = CustomMotion(L"custom.closeScale", L"custom.closeCurve", kLinear,
                         L"custom.closeDuration", L"custom.fadeOutDuration");
    s.move = {1.0, CurveSetting(L"custom.moveCurve", kSpring),
              ClampInt(Wh_GetIntSetting(L"custom.moveDuration"), 0, 3000), 0};
  } else {
    // Hyprland's defaults: windowsIn (spring "easy", popin 87%), windowsOut
    // (speed 1.49, linear, popin 87%), fadeIn (1.73), fadeOut (1.46) and
    // windowsMove (spring "easy"; as a bezier, the windows leaf's speed 4.79,
    // the Custom move duration's default).
    s.in = {0.87, kSpring, 0, 173};
    s.out = {0.87, kLinear, 149, 146};
    s.move = {1.0, kSpring, 0, 0};
  }
  Wh_FreeStringSetting(preset);
  // A spring has no duration; what needs one uses its settling time.
  for (Motion* m : {&s.in, &s.out, &s.move}) {
    if (IsSpring(m->curve)) m->ms = SpringSettleMs(m->curve);
  }

  AcquireSRWLockExclusive(&g_settingsLock);
  g_settings = s;
  ReleaseSRWLockExclusive(&g_settingsLock);
  g_anyEnabled.store(s.open || s.close || s.moves, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Which windows animate
// ---------------------------------------------------------------------------

static const wchar_t* const kExcludedClasses[] = {
    L"Windows.UI.Core.CoreWindow",
    L"Microsoft.UI.Content.PopupWindowSiteBridge",
    L"XamlExplorerHostIslandWindow",
    L"Windows.UI.Composition.DesktopWindowContentBridge",
    L"Shell_TrayWnd",
    L"Shell_SecondaryTrayWnd",
    L"NotifyIconOverflowWindow",
    L"Progman",
    L"WorkerW",
    L"TaskListThumbnailWnd",
    L"MultitaskingViewFrame",
    L"ForegroundStaging",
    L"#32768",
    L"Ghost",
    L"MsoSplash",
    L"CEF-OSC-WIDGET",
    kOverlayClass,
};

// A caption, or a sizing border with minimize or maximize: an app's window.
static bool HasAppFrame(LONG style) {
  return (style & WS_CAPTION) == WS_CAPTION ||
         ((style & WS_THICKFRAME) && (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)));
}

// `cloaks` are the kinds of cloak (DWM_CLOAKED_*) it may have.
static bool IsCandidate(HWND h, const Settings& s, DWORD cloaks) {
  if (g_overlayBlocked.load()) return false;
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(h, &pid) || pid != g_pid) return false;
  const LONG style = GetWindowLongW(h, GWL_STYLE);
  if (style & WS_CHILD) return false;
  const LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
  if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
  if (!HasAppFrame(style)) return false;
  if (!s.dialogs) {
    HWND owner = GetWindow(h, GW_OWNER);
    if (owner && IsWindowVisible(owner)) return false;
  }
  wchar_t cls[96] = L"";
  if (!GetClassNameW(h, cls, 96)) return false;
  if (!s.dialogs && wcscmp(cls, L"#32770") == 0) return false;
  for (const wchar_t* c : kExcludedClasses) {
    if (wcscmp(cls, c) == 0) return false;
  }
  if (!IsIconic(h)) {
    RECT r;
    if (!GetWindowRect(h, &r) || r.right - r.left < 160 || r.bottom - r.top < 100) {
      return false;
    }
  }
  // A window cloaked by the shell lives on another virtual desktop; one that
  // is cloaked when it goes away is not on screen to begin with.
  return (GetCloakedFlags(h) & ~cloaks) == 0;
}

using RtlDllShutdownInProgress_t = BOOLEAN(NTAPI*)();
static RtlDllShutdownInProgress_t g_shutdownInProgress = nullptr;

// ---------------------------------------------------------------------------
// Open: cloak before the window becomes visible. The animation thread takes
// over once the window has been visible for a frame (ShowSettled).
// ---------------------------------------------------------------------------

static void CloakForOpen(Slot* a) {
  HWND h = a->target;
  if (GetCloakedFlags(h) & DWM_CLOAKED_APP) {
    // Chromium and friends cloak their window until the first frame; their
    // own uncloak becomes our ready signal. It may already have been recorded.
    int none = -1;
    a->appCloak.compare_exchange_strong(none, 1);
  } else if (SetCloak(h, true)) {
    a->cloakedByUs.store(true);
  } else {
    ClearAnimationCloak(h);
  }
}

// `h` is about to be shown, or restored from minimized.
static void AnimateOpen(HWND h) {
  const Settings s = GetSettings();
  const int kind = IsWindowVisible(h) ? kRestore : kOpen;
  if (!s.open || (kind == kRestore && !s.minimizeRestore)) return;
  if (FindSlot(h) || !IsCandidate(h, s, DWM_CLOAKED_APP) || !EnsureAnimThread()) return;
  Slot* a = ClaimSlot(h, kind, s);
  if (!a) return;
  // Marked before the cloak, so a window manager reacting to the cloak or the
  // show already sees the mark. GiveBackWindow clears it.
  MarkAnimationCloak(h);
  CloakForOpen(a);
  SetTransitionsDisabled(h, true);
  a->state.store(kShowing);
  Wake();
}

// Explorer is about to uncloak `h`, the frame of a Store app, for the first time.
static void AnimateStoreOpen(HWND h) {
  const Settings s = GetSettings();
  if (!s.open || g_unloading.load() || !IsWindowVisible(h) || IsIconic(h)) return;
  if (FindSlot(h) || !IsCandidate(h, s, DWM_CLOAKED_SHELL)) return;
  Slot* a = ClaimSlot(h, kOpen, s);
  if (!a) return;
  if (MakeTransparent(h)) a->transparent.store(true);
  // Explorer waits a moment only. If it went on, the app is on screen already.
  if (!a->transparent.load() || !(GetCloakedFlags(h) & DWM_CLOAKED_SHELL)) {
    FinishSlot(a);
    return;
  }
  SetTransitionsDisabled(h, true);
  a->state.store(kShowing);
  Wake();
}

// ---------------------------------------------------------------------------
// Close: let the overlay take over the window's image, hold the window until
// its image has faded out, then let it really go away.
// ---------------------------------------------------------------------------

// Waits for the overlay while still answering messages other threads send to
// this one (posted messages stay queued). Other apps' broadcasts and DWM never
// wait on a closing window, and nothing runs that the app did not already
// allow by making cross-thread calls.
static void WaitAnsweringSent(HANDLE ev, ULONGLONG end) {
  for (;;) {
    const ULONGLONG now = GetTickCount64();
    if (now >= end) return;
    const DWORD r = MsgWaitForMultipleObjectsEx(1, &ev, (DWORD)(end - now), QS_SENDMESSAGE, 0);
    if (r != WAIT_OBJECT_0 + 1) return;
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
  }
}

// A window must not die while the overlay shows its live content (see
// Slot::showingContent). Waits until `deadline` (a tick count) for the content
// to fade out, then has it dropped at once.
static void WaitForContentGone(Slot* a, ULONGLONG deadline) {
  if (!a->showingContent.load()) return;
  WaitAnsweringSent(a->contentEvent, deadline);
  if (!a->showingContent.load()) return;
  Wh_Log(L"%s: window going away, its content dropped", KindName(a->kind));
  a->dropContent.store(true);
  Wake();
  WaitAnsweringSent(a->contentEvent, GetTickCount64() + 100);
}

// How long a window is held at most: until its image has faded, plus the
// overlay's setup.
static ULONGLONG HoldDeadline(const Settings& s) {
  return GetTickCount64() + 300 + FadeOutMs(s);
}

// A minimized window can still be on screen in an animation: a minimize lets
// the app go on as soon as the overlay covers the window, and an app may then
// destroy it. The destroy waits for the image to fade out, as a close would
// have; an opening window's image is dropped at once. (A visible window's
// destroy is animated as a close, and a hide is held until its image faded.)
static void WaitForContentRelease(HWND h) {
  if (g_activeSlots.load(std::memory_order_relaxed) == 0) return;
  if (IsWindowVisible(h) && !IsIconic(h)) return;
  for (Slot& a : g_slots) {
    if (a.state.load() != kActive || a.target != h) continue;
    // Hold a reference, so the slot cannot be reused while this waits on it.
    int r = a.refs.load();
    do {
      if (r <= 0) break;
    } while (!a.refs.compare_exchange_weak(r, r + 1));
    if (r <= 0) continue;
    if (a.state.load() == kActive && a.target == h) {
      WaitForContentGone(&a, HoldsCloak(a.kind) ? 0 : HoldDeadline(a.s));
    }
    UnrefSlot(&a);
  }
}

static bool IsOwnedBy(HWND w, HWND owner) {
  while ((w = GetWindow(w, GW_OWNER))) {
    if (w == owner) return true;
  }
  return false;
}

// When the window in front goes away, Windows focuses the next one behind it
// but skips cloaked windows, and so one that is only cloaked for its animation.
// Focuses that one before `h` goes, and returns true; any other choice is left
// to Windows. A window with a visible owner is left alone too: its owner is next.
static bool FocusAnimatingNext(HWND h) {
  if (GetForegroundWindow() != h) return false;
  HWND owner = GetWindow(h, GW_OWNER);
  if (owner && IsWindowVisible(owner)) return false;
  for (HWND next = GetWindow(h, GW_HWNDNEXT); next; next = GetWindow(next, GW_HWNDNEXT)) {
    // The windows Windows skips, and those that go away with `h`.
    if (!IsWindowVisible(next) || IsIconic(next) || !IsWindowEnabled(next) ||
        (GetWindowLongW(next, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || IsOwnedBy(next, h)) {
      continue;
    }
    const DWORD cloaked = GetCloakedFlags(next);
    if (!cloaked) return false;
    if (cloaked == DWM_CLOAKED_APP && GetPropW(next, AnimationProtocol::kCloakProperty)) {
      return SetForegroundWindow(next);
    }
  }
  return false;
}

// Plays the animation of `h` going away, up to where it may really go. Returns
// its slot, with a reference for the caller, who gives the window back once it
// is gone. Null if nothing animates; the window is as it was then.
// `cloak` is the window's when this takes it over from an open or a move.
static Slot* HoldForFade(HWND h, int kind, const Settings& s, Cloak cloak) {
  Slot* a = ClaimSlot(h, kind, s);
  bool covered = false;
  if (a && EnsureAnimThread()) {
    a->cloakedByUs.store(cloak.ours);
    a->appCloak.store(cloak.app);
    a->transparent.store(cloak.transparent);
    SetTransitionsDisabled(h, true);
    const ULONGLONG deadline = HoldDeadline(s);
    a->refs.fetch_add(1);
    PublishSlot(a);
    WaitAnsweringSent(a->gateEvent, deadline);
    // Without an overlay by now, the window goes natively.
    int g = kGateWaiting;
    covered = !a->gate.compare_exchange_strong(g, kGateAbandoned) && g == kGateCovered;
    // A minimized window can still be shown (see CoverClosing).
    if (covered && kind != kMinimize) WaitForContentGone(a, deadline);
    cloak = CloakOf(a);
  }
  if (covered) return a;
  if (a) UnrefSlot(a);
  GiveBackWindow(h, cloak);
  return nullptr;
}

static Slot* AnimateAway(HWND h, int kind, const Settings& s) {
  // During process shutdown other threads may already be gone; never wait.
  if (g_shutdownInProgress && g_shutdownInProgress()) return nullptr;
  Cloak cloak;
  bool taken = false;
  if (Slot* opening = FindSlot(h)) {
    // A window that is still opening or moving continues that animation.
    if (!HoldsCloak(opening->kind) || !TakeOver(opening, h, &cloak)) return nullptr;
    taken = true;
    Wake();
  }
  // A window taken over is cloaked by this mod, which the open check allows.
  if (IsCandidate(h, s, taken ? DWM_CLOAKED_APP : 0)) return HoldForFade(h, kind, s, cloak);
  if (taken) GiveBackWindow(h, cloak);
  return nullptr;
}

// ---------------------------------------------------------------------------
// Move: another process (a tiling window manager) is about to move or resize
// some of this process's windows and says so first (kPrepareMoveMsg,
// AnnounceMove). The overlay takes a window's place, then the window is
// cloaked: DWM applies the two in that order, so the move happens out of
// sight, and the overlay glides to the new frame. Runs on the animation thread.
// ---------------------------------------------------------------------------

// Puts the overlay over `h`, which is not cloaked yet. Null if the window is
// not one to animate, or already animates.
static Slot* StartMove(HWND h, const Settings& s) {
  if (!IsWindow(h) || FindSlot(h)) return nullptr;
  if (!IsWindowVisible(h) || IsIconic(h) || IsZoomed(h) || !IsCandidate(h, s, 0)) return nullptr;
  Slot* a = ClaimSlot(h, kMove, s);
  if (!a) return nullptr;
  MarkAnimationCloak(h);  // so MultiWM keeps laying the window out
  a->state.store(kActive);
  if (StartSlot(a)) return a;
  FinishSlot(a);
  return nullptr;
}

// Covers `h` and every other window announced so far, with one wait for DWM.
// The others are read from the queue here because a request, which is sent,
// arrives before the announcements posted ahead of it. It is waiting, so on a
// busy PC, where each overlay takes long, those not reached in time stay queued
// for the next call.
static void CoverForMove(HWND animator, HWND h) {
  const Settings s = GetSettings();
  if (!s.moves || g_unloading.load()) return;
  Slot* started[kMaxSlots];
  int count = 0;
  const long long t0 = QpcNow();
  if (Slot* a = StartMove(h, s)) started[count++] = a;
  MSG msg;
  while (QpcToMs(QpcNow() - t0) < 40.0 &&
         PeekMessageW(&msg, animator, AnimationProtocol::kPrepareMoveMsg,
                      AnimationProtocol::kPrepareMoveMsg, PM_REMOVE)) {
    if (Slot* a = StartMove((HWND)msg.wParam, s)) started[count++] = a;
  }
  if (!count) return;
  g_dcomp->WaitForCommitCompletion();
  for (int i = 0; i < count; i++) {
    Slot* a = started[i];
    if (!SetCloak(a->target, true)) {
      FinishSlot(a);  // the window would show twice
      continue;
    }
    a->cloakedByUs.store(true);
    SetTransitionsDisabled(a->target, true);
  }
  Wake();
}

// Whether `h` can move out of sight: covered for a move, or opening. Either
// animation follows the window's frame.
static bool IsCovered(HWND h) {
  Slot* a = FindSlot(h);
  return a && HoldsCloak(a->kind);
}

static bool HooksActive() {
  return !t_bypass && g_anyEnabled.load(std::memory_order_relaxed) &&
         !g_unloading.load(std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Where windows are seen to come and go
//
// Whichever call shows, hides, minimizes, restores or destroys a window, from
// whichever thread or process, Windows tells the window's own thread before it
// does. A CBT hook on that thread sees minimize, restore and destroy, and a
// subclass on the window sees show and hide. (Seen too late: a minimize made by
// another process with a call that waits, such as ShowWindow.)
//
// The subclass goes on as the window is first shown, in front of the procedure an
// app may install after creating it (Firefox). Until then, a message hook on the
// thread waits for that show. It doesn't stay: with one, every message a thread
// sends to its own windows goes through the kernel, some hundred times slower.
//
// The app is inside its own call here, or another process waits in one, so
// nothing may run that the app has not allowed for (WaitAnsweringSent).
// ---------------------------------------------------------------------------

static bool IsMinimizeCmd(int cmd) {
  return cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE ||
         cmd == SW_FORCEMINIMIZE;
}

static bool IsOnScreen(HWND h) {
  return IsWindowVisible(h) && !IsIconic(h);
}

// Windows owned by another are shown, hidden and destroyed along with it, and
// only their owner animates then: the window being destroyed, and the one being
// shown or hidden with its owner, from Windows' notice of that to the change.
static thread_local HWND t_destroying = nullptr;
static thread_local HWND t_withOwner = nullptr;

static bool GoesWithDestroyed(HWND h) {
  return IsWindow(t_destroying) && IsOwnedBy(h, t_destroying);
}

// A window whose focus was passed on during its hide. Windows chose how to end the
// hide while the window was still active, and would now activate it again, hidden;
// LibreWolf then shows it again. That activation is refused (CbtHook).
static thread_local HWND t_passedFocus = nullptr;

static void OnHiding(HWND h) {
  // A hide is announced twice; by the second time the window is leaving.
  if (!IsOnScreen(h) || IsLeaving(h) || GoesWithDestroyed(h)) return;
  const Settings s = GetSettings();
  // A Store app's frame is hidden as it closes, and only then destroyed.
  Slot* a = s.close && (s.hideAsClose || IsStoreFrame(h)) ? AnimateAway(h, kHide, s) : nullptr;
  if (FocusAnimatingNext(h)) t_passedFocus = h;
  if (a) Leave(a);
}

static void OnDestroying(HWND h) {
  if (GetWindowLongW(h, GWL_STYLE) & WS_CHILD) return;
  WaitForContentRelease(h);
  if (!IsOnScreen(h) || IsLeaving(h) || GoesWithDestroyed(h)) return;
  t_destroying = h;
  const Settings s = GetSettings();
  Slot* a = s.close ? AnimateAway(h, kClose, s) : nullptr;
  FocusAnimatingNext(h);
  if (a) Leave(a);
}

// Minimizes `h` here, and returns true, if it animates or if the focus is to go
// to a window that Windows would skip: Windows' own minimize would choose again,
// a moment later. The minimize that is under way is then refused.
static bool OnMinimizing(HWND h, int cmd) {
  const Settings s = GetSettings();
  Slot* a = s.close && s.minimizeRestore ? AnimateAway(h, kMinimize, s) : nullptr;
  const bool passed = FocusAnimatingNext(h);
  if (!a && !passed) return false;
  t_bypass = true;
  ShowWindow(h, passed ? SW_SHOWMINNOACTIVE : cmd);
  t_bypass = false;
  if (a) {
    GiveBackWindow(h, CloakOf(a));
    UnrefSlot(a);
  }
  return true;
}

// After a display change (plugging in the charger can change the refresh rate),
// Windows updates a minimized window's position as its restore starts, and can
// minimize it once more before the restore goes on. For a window hidden in the
// tray, that focuses the next window, which then stays in front. (That update is
// put off while a window is cloaked, and would minimize it at our uncloak; so a
// restore is only cloaked once Windows announces it, which is after the update.)
//
// A minimize of a window that is hidden and minimized is therefore refused, and
// asked for again to run after the current call. If the window was restored
// meanwhile it is dropped then; if not, the app wanted it, and it goes ahead.
static thread_local HWND t_postponed = nullptr;
static thread_local bool t_postponedDropped = false;

static bool PostponeMinimize(HWND h, int cmd) {
  if (t_postponed == h) {
    t_postponed = nullptr;
    return t_postponedDropped;
  }
  if (IsWindowVisible(h) || !IsIconic(h)) return false;
  t_postponed = h;
  t_postponedDropped = false;
  if (!ShowWindowAsync(h, cmd)) t_postponed = nullptr;
  Wh_Log(L"minimize of a hidden, minimized window put off (command %d)", cmd);
  return t_postponed == h;
}

// Counts the threads inside a hook below, so the mod isn't unloaded under them. They
// still are while the hooks after it run.
static std::atomic<int> g_inThreadHook{0};
struct ThreadHookScope {
  ThreadHookScope() { g_inThreadHook.fetch_add(1); }
  ~ThreadHookScope() { g_inThreadHook.fetch_sub(1); }
};

static void OnShowOrHide(HWND h, bool show) {
  if (t_withOwner == h || (GetWindowLongW(h, GWL_STYLE) & WS_CHILD)) return;
  if (!show) {
    OnHiding(h);
  } else if (!IsWindowVisible(h) && !IsIconic(h)) {
    AnimateOpen(h);
  }
}

static bool TellsOfShowOrHide(UINT message) {
  return message == WM_WINDOWPOSCHANGING || message == WM_WINDOWPOSCHANGED || message == WM_SHOWWINDOW ||
         message == WM_QUERYOPEN;
}

static bool IsShow(UINT message, WPARAM wParam, LPARAM lParam) {
  return message == WM_SHOWWINDOW ? wParam != 0
                                  : message == WM_WINDOWPOSCHANGING &&
                                        (((const WINDOWPOS*)lParam)->flags & SWP_SHOWWINDOW);
}

// One of the messages above, before the app gets it.
static void OnWindowMessage(HWND h, UINT message, WPARAM wParam, LPARAM lParam) {
  if (message == WM_WINDOWPOSCHANGED) {
    FinishLeaving(h);
    if (t_withOwner == h) t_withOwner = nullptr;
    if (t_passedFocus == h) t_passedFocus = nullptr;
  } else if (HooksActive()) {
    if (message == WM_SHOWWINDOW) {
      if (lParam) {
        t_withOwner = h;
      } else {
        OnShowOrHide(h, wParam != 0);
      }
    } else if (message == WM_WINDOWPOSCHANGING) {
      const UINT flags = ((const WINDOWPOS*)lParam)->flags;
      if (flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) OnShowOrHide(h, (flags & SWP_SHOWWINDOW) != 0);
    } else if (IsIconic(h)) {
      AnimateOpen(h);  // restored by another process, which the CBT hook does not see
    }
  }
}

// The windows with the subclass. One that an app's own procedure is in front of
// may miss messages, so the message hook keeps serving it.
struct WatchedWindow {
  HWND h;
  bool byHook;
};
static SRWLOCK g_watchedLock = SRWLOCK_INIT;
static std::vector<WatchedWindow> g_watched;

enum class Watch { None, BySubclass, ByHook };

static Watch WatchOf(HWND h) {
  Watch watch = Watch::None;
  AcquireSRWLockShared(&g_watchedLock);
  for (const WatchedWindow& w : g_watched) {
    if (w.h == h) watch = w.byHook ? Watch::ByHook : Watch::BySubclass;
  }
  ReleaseSRWLockShared(&g_watchedLock);
  return watch;
}

static void SetWatch(HWND h, Watch watch) {
  AcquireSRWLockExclusive(&g_watchedLock);
  std::erase_if(g_watched, [&](const WatchedWindow& w) { return w.h == h; });
  if (watch != Watch::None) g_watched.push_back({h, watch == Watch::ByHook});
  ReleaseSRWLockExclusive(&g_watchedLock);
}

static LRESULT CALLBACK WatchProc(HWND h, UINT message, WPARAM wParam, LPARAM lParam, DWORD_PTR) {
  if (TellsOfShowOrHide(message)) {
    ThreadHookScope scope;
    if (WatchOf(h) == Watch::BySubclass) OnWindowMessage(h, message, wParam, lParam);
  } else if (message == WM_NCDESTROY) {
    SetWatch(h, Watch::None);
  }
  return DefSubclassProc(h, message, wParam, lParam);
}

// All subclasses on a window share one procedure of comctl32's.
static bool IsSubclassInFront(HWND h) {
  HMODULE module = nullptr;
  wchar_t path[MAX_PATH];
  if (!GetModuleHandleExW(
          GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          (LPCWSTR)GetWindowLongPtrW(h, GWLP_WNDPROC), &module)) {
    return false;
  }
  const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
  const wchar_t* name = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
  return name && _wcsicmp(name + 1, L"comctl32.dll") == 0;
}

// Puts the subclass on `h`, or notes that an app's procedure has gone in front.
static void WatchWindow(HWND h) {
  const Watch before = WatchOf(h);
  if (before == Watch::ByHook || g_unloading.load()) return;
  if (before == Watch::None) {
    SetWatch(h, Watch::BySubclass);
    if (!WindhawkUtils::SetWindowSubclassFromAnyThread(h, WatchProc, 0)) {
      SetWatch(h, Watch::None);
      return;
    }
  }
  if (!IsSubclassInFront(h)) SetWatch(h, Watch::ByHook);
}

static void UnwatchWindows() {
  std::vector<WatchedWindow> watched;
  AcquireSRWLockExclusive(&g_watchedLock);
  watched.swap(g_watched);
  ReleaseSRWLockExclusive(&g_watchedLock);
  for (const WatchedWindow& w : watched) {
    DWORD pid = 0;
    if (GetWindowThreadProcessId(w.h, &pid) && pid == g_pid) {
      WindhawkUtils::RemoveWindowSubclassFromAnyThread(w.h, WatchProc);
    }
  }
}

static LRESULT CALLBACK CbtHook(int code, WPARAM wParam, LPARAM lParam);
static LRESULT CALLBACK SentMessageHook(int code, WPARAM wParam, LPARAM lParam);

struct HookedThread {
  DWORD id;
  HANDLE thread;  // kept open, so the id isn't used again
  HHOOK cbt;
  HHOOK sent;  // null while no window needs it
};
static SRWLOCK g_hookedLock = SRWLOCK_INIT;
static std::vector<HookedThread> g_hooked;

// Hooks the thread, with the message hook or without.
static void HookThread(DWORD id, bool messages) {
  AcquireSRWLockExclusive(&g_hookedLock);
  // Windows removes the hooks of a thread that ends.
  std::erase_if(g_hooked, [](const HookedThread& t) {
    if (WaitForSingleObject(t.thread, 0) != WAIT_OBJECT_0) return false;
    CloseHandle(t.thread);
    return true;
  });
  if (!g_unloading.load()) {
    auto it = std::find_if(g_hooked.begin(), g_hooked.end(), [&](const HookedThread& t) { return t.id == id; });
    if (it == g_hooked.end()) {
      if (HANDLE thread = OpenThread(SYNCHRONIZE, FALSE, id)) {
        it = g_hooked.insert(it, {id, thread, SetWindowsHookExW(WH_CBT, CbtHook, nullptr, id), nullptr});
      }
    }
    if (it != g_hooked.end() && messages != (it->sent != nullptr)) {
      if (messages) {
        it->sent = SetWindowsHookExW(WH_CALLWNDPROC, SentMessageHook, nullptr, id);
      } else {
        UnhookWindowsHookEx(it->sent);
        it->sent = nullptr;
      }
    }
  }
  ReleaseSRWLockExclusive(&g_hookedLock);
}

static void UnhookThreads() {
  AcquireSRWLockExclusive(&g_hookedLock);
  for (const HookedThread& t : g_hooked) {
    if (t.cbt) UnhookWindowsHookEx(t.cbt);
    if (t.sent) UnhookWindowsHookEx(t.sent);
    CloseHandle(t.thread);
  }
  g_hooked.clear();
  ReleaseSRWLockExclusive(&g_hookedLock);
}

// Whether the thread needs the message hook: one of its windows, other than
// `leaving`, is an app's window still to be shown, or one the hook serves for good.
struct MessageHookNeed {
  HWND leaving;
  bool needed;
};

static BOOL CALLBACK FindMessageHookNeed(HWND h, LPARAM param) {
  MessageHookNeed& need = *(MessageHookNeed*)param;
  if (h == need.leaving) return TRUE;
  const Watch watch = WatchOf(h);
  need.needed = watch == Watch::ByHook || (watch == Watch::None && HasAppFrame(GetWindowLongW(h, GWL_STYLE)));
  return !need.needed;
}

static void HookThreadAsNeeded(DWORD id, HWND leaving = nullptr) {
  MessageHookNeed need{leaving, false};
  EnumThreadWindows(id, FindMessageHookNeed, (LPARAM)&need);
  HookThread(id, need.needed);
}

static LRESULT CALLBACK SentMessageHook(int code, WPARAM wParam, LPARAM lParam) {
  ThreadHookScope scope;
  const CWPSTRUCT* m = (const CWPSTRUCT*)lParam;
  // Every message sent to the thread passes here, so the others leave at once.
  if (code != HC_ACTION || !TellsOfShowOrHide(m->message)) return CallNextHookEx(nullptr, code, wParam, lParam);
  if (WatchOf(m->hwnd) == Watch::None && IsShow(m->message, m->wParam, m->lParam) && HooksActive() &&
      HasAppFrame(GetWindowLongW(m->hwnd, GWL_STYLE)) && !(GetWindowLongW(m->hwnd, GWL_STYLE) & WS_CHILD)) {
    WatchWindow(m->hwnd);  // it gets this message too
    HookThreadAsNeeded(GetCurrentThreadId());
  }
  if (WatchOf(m->hwnd) != Watch::BySubclass) OnWindowMessage(m->hwnd, m->message, m->wParam, m->lParam);
  return CallNextHookEx(nullptr, code, wParam, lParam);
}

// `h` is getting the focus. That finds windows whose first show was not seen as an
// app's window (they got their frame later, or have none), and those an app has
// since put its procedure on: Firefox does so after showing its startup placeholder.
static void OnFocusing(HWND h) {
  h = GetAncestor(h, GA_ROOT);
  if (!h || GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId() || WatchOf(h) == Watch::ByHook) return;
  if (WatchOf(h) == Watch::BySubclass && IsSubclassInFront(h)) return;
  WatchWindow(h);
  HookThreadAsNeeded(GetCurrentThreadId());
}

static LRESULT CALLBACK CbtHook(int code, WPARAM wParam, LPARAM lParam) {
  ThreadHookScope scope;
  const HWND h = (HWND)wParam;
  if (code == HCBT_ACTIVATE && h == t_passedFocus && !IsWindowVisible(h)) return 1;
  if ((code == HCBT_ACTIVATE || code == HCBT_SETFOCUS) && h && HooksActive()) OnFocusing(h);
  if ((code == HCBT_MINMAX || code == HCBT_DESTROYWND) && HooksActive()) {
    const int cmd = LOWORD(lParam);
    if (code == HCBT_DESTROYWND) {
      OnDestroying(h);
      if (WatchOf(h) != Watch::BySubclass && HasAppFrame(GetWindowLongW(h, GWL_STYLE)) && !IsLeaving(h)) {
        HookThreadAsNeeded(GetCurrentThreadId(), h);
      }
    } else if (!IsMinimizeCmd(cmd)) {
      if (t_postponed == h) t_postponedDropped = true;
      if (IsIconic(h)) AnimateOpen(h);
    } else if (PostponeMinimize(h, cmd) || (IsOnScreen(h) && OnMinimizing(h, cmd))) {
      return 1;
    }
  }
  return CallNextHookEx(nullptr, code, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Function hooks
// ---------------------------------------------------------------------------

// The window this process is dragging. Tools that drag other apps' windows
// (AltSnap's Alt+drag) post them WM_ENTERSIZEMOVE first and WM_EXITSIZEMOVE
// after, as Windows' own move loop sends them; MultiWM's companion counts a
// drag by the same two messages. Seen here, where they are posted, because
// the window may read the first one only after the drag's first move.
static std::atomic<HWND> g_dragged{nullptr};

static void NoteSizeMove(HWND h, UINT msg) {
  if (msg == WM_ENTERSIZEMOVE) {
    g_dragged.store(h);
  } else if (msg == WM_EXITSIZEMOVE) {
    HWND expected = h;
    g_dragged.compare_exchange_strong(expected, nullptr);
  }
}

using PostMessageW_t = decltype(&PostMessageW);
static PostMessageW_t PostMessageW_Original = PostMessageW;
static BOOL WINAPI PostMessageW_Hook(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
  NoteSizeMove(h, msg);
  return PostMessageW_Original(h, msg, wParam, lParam);
}

using PostMessageA_t = decltype(&PostMessageA);
static PostMessageA_t PostMessageA_Original = PostMessageA;
static BOOL WINAPI PostMessageA_Hook(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
  NoteSizeMove(h, msg);
  return PostMessageA_Original(h, msg, wParam, lParam);
}

// Asks another process's animation thread to cover its window `h`, and waits
// until it has, 100 ms at most.
static bool RequestCover(HWND animator, UINT request, HWND h, UINT flags) {
  const ULONGLONG end = GetTickCount64() + 100;
  HANDLE pause = nullptr;
  DWORD_PTR answer = kMovePreparing;
  while (answer == kMovePreparing) {
    const ULONGLONG now = GetTickCount64();
    if (now >= end || !SendMessageTimeoutW(animator, request, (WPARAM)h, 0,
                                           SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT | flags, (UINT)(end - now),
                                           &answer)) {
      answer = kMoveUncovered;
    } else if (answer == kMovePreparing) {
      // Asking again at once would keep that thread answering instead of
      // preparing. Sleep's shortest pause is up to 16 ms, this timer's is not.
      if (!pause) {
        pause = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                       TIMER_ALL_ACCESS);
      }
      LARGE_INTEGER due;
      due.QuadPart = -5000;  // 0.5 ms
      if (pause && SetWaitableTimer(pause, &due, 0, nullptr, nullptr, FALSE)) {
        WaitForSingleObject(pause, 20);
      } else {
        Sleep(1);
      }
    }
  }
  if (pause) CloseHandle(pause);
  return answer == kMoveCovered;
}

// A move or resize of another process's window, about to be made from this
// one (MultiWM places tiles this way): has the copy of the mod in that process
// cover the window first (CoverForMove). Where that copy is missing or stuck, the
// window just moves. So it does for a caller that asked not to wait for the other
// process (SWP_ASYNCWINDOWPOS). A dragged window follows the pointer as it is.
// Windows refuses the request where it refuses the move too: from a normal app to
// an elevated one, unless the caller has UIAccess.
static void AnnounceMove(HWND h, int x, int y, int cx, int cy, UINT flags) {
  if (flags & SWP_ASYNCWINDOWPOS) return;
  if ((flags & (SWP_NOMOVE | SWP_NOSIZE)) == (SWP_NOMOVE | SWP_NOSIZE)) return;
  if (h == g_dragged.load()) return;
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(h, &pid) || pid == g_pid) return;
  if (!GetSettings().moves) return;
  if ((GetWindowLongW(h, GWL_STYLE) & WS_CHILD) || !IsWindowVisible(h) || IsIconic(h) ||
      IsZoomed(h)) {
    return;
  }
  RECT r;
  if (!GetWindowRect(h, &r)) return;
  const bool moves = !(flags & SWP_NOMOVE) && (x != r.left || y != r.top);
  const bool sizes = !(flags & SWP_NOSIZE) && (cx != r.right - r.left || cy != r.bottom - r.top);
  if (!moves && !sizes) return;
  // Already covered, most often because it was prepared (kPrepareMoveMsg): seen
  // from here, which saves waiting for the other process to say so.
  if (GetPropW(h, AnimationProtocol::kCloakProperty) && GetCloakedFlags(h) == DWM_CLOAKED_APP) return;
  HWND animator = FindAnimator(pid);
  if (!animator) return;
  const long long t0 = QpcNow();
  const bool covered = RequestCover(animator, kMoveRequestMsg, h, 0);
  Wh_Log(L"move of another process's window: %s in %.2f ms", covered ? L"covered" : L"not covered",
         QpcToMs(QpcNow() - t0));
}

using SetWindowPos_t = decltype(&SetWindowPos);
static SetWindowPos_t SetWindowPos_Original = SetWindowPos;

BOOL WINAPI SetWindowPos_Hook(HWND h, HWND after, int x, int y, int cx, int cy,
                              UINT flags) {
  if (!(flags & SWP_HIDEWINDOW) && HooksActive()) AnnounceMove(h, x, y, cx, cy, flags);
  return SetWindowPos_Original(h, after, x, y, cx, cy, flags);
}

using MoveWindow_t = decltype(&MoveWindow);
static MoveWindow_t MoveWindow_Original = MoveWindow;

BOOL WINAPI MoveWindow_Hook(HWND h, int x, int y, int cx, int cy, BOOL repaint) {
  if (HooksActive()) AnnounceMove(h, x, y, cx, cy, 0);
  return MoveWindow_Original(h, x, y, cx, cy, repaint);
}

// A thread is hooked before it creates its first top-level window, and gets the
// message hook before each app's window, which can be shown while it is created
// (WS_VISIBLE).
static void BeforeCreate(DWORD style, HWND parent) {
  static thread_local bool hooked = false;
  if ((style & WS_CHILD) || parent == HWND_MESSAGE || !HooksActive()) return;
  if (HasAppFrame((LONG)style)) {
    HookThread(GetCurrentThreadId(), true);
  } else if (!hooked) {
    HookThread(GetCurrentThreadId(), false);
  }
  hooked = true;
}

// The animation thread is started (and warmed up) as soon as the process
// creates its first app-like window, which is normally well before it is
// shown. Processes that never create one never get the thread; every process
// with one has it, whichever animations are on, to answer other processes
// (see FindAnimator).
static void OnCreated(HWND h, DWORD style, DWORD exStyle) {
  if (h && !(style & WS_CHILD) && !(exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) &&
      HasAppFrame((LONG)style) && HooksActive()) {
    EnsureAnimThread();
  }
}

using CreateWindowExW_t = decltype(&CreateWindowExW);
static CreateWindowExW_t CreateWindowExW_Original = CreateWindowExW;

HWND WINAPI CreateWindowExW_Hook(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x,
                                 int y, int w, int h, HWND parent, HMENU menu,
                                 HINSTANCE inst, LPVOID param) {
  BeforeCreate(style, parent);
  HWND hwnd = CreateWindowExW_Original(ex, cls, name, style, x, y, w, h, parent, menu,
                                       inst, param);
  OnCreated(hwnd, style, ex);
  return hwnd;
}

using CreateWindowExA_t = decltype(&CreateWindowExA);
static CreateWindowExA_t CreateWindowExA_Original = CreateWindowExA;

HWND WINAPI CreateWindowExA_Hook(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x,
                                 int y, int w, int h, HWND parent, HMENU menu,
                                 HINSTANCE inst, LPVOID param) {
  BeforeCreate(style, parent);
  HWND hwnd = CreateWindowExA_Original(ex, cls, name, style, x, y, w, h, parent, menu,
                                       inst, param);
  OnCreated(hwnd, style, ex);
  return hwnd;
}

// The frames of Store apps are created with this instead.
using CreateWindowInBandEx_t = HWND(WINAPI*)(DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU,
                                             HINSTANCE, LPVOID, DWORD, DWORD);
static CreateWindowInBandEx_t CreateWindowInBandEx_Original = nullptr;

HWND WINAPI CreateWindowInBandEx_Hook(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param, DWORD band, DWORD type) {
  BeforeCreate(style, parent);
  HWND hwnd = CreateWindowInBandEx_Original(ex, cls, name, style, x, y, w, h, parent, menu, inst, param, band, type);
  OnCreated(hwnd, style, ex);
  return hwnd;
}

// Explorer's side of Store apps (see store_apps.h): the frame it is closing on this
// thread, whose cloak comes next, and those it is opening, which it uncloaks from
// another thread.
static TransitionWindow_t TransitionWindow_Original = nullptr;
static thread_local HWND t_closingFrame = nullptr;
static thread_local DWORD t_closingSince = 0;
static SRWLOCK g_openingLock = SRWLOCK_INIT;
static std::vector<HWND> g_openingFrames;

static void RememberOpening(HWND frame) {
  AcquireSRWLockExclusive(&g_openingLock);
  // Also drops the frames of apps that never got as far as being shown.
  std::erase_if(g_openingFrames, [&](HWND h) { return h == frame || !IsWindow(h); });
  g_openingFrames.push_back(frame);
  ReleaseSRWLockExclusive(&g_openingLock);
}

static bool TakeOpening(HWND frame) {
  AcquireSRWLockExclusive(&g_openingLock);
  const bool opening = std::erase(g_openingFrames, frame) != 0;
  ReleaseSRWLockExclusive(&g_openingLock);
  return opening;
}

static HWND FrameAnimator(HWND frame) {
  DWORD pid = 0;
  return GetWindowThreadProcessId(frame, &pid) ? FindAnimator(pid) : nullptr;
}

static HRESULT WINAPI TransitionWindow_Hook(HWND h, DWORD transition) {
  if (HooksActive() && IsStoreFrame(h)) {
    if (transition == kClosingTransition && GetSettings().close && FrameAnimator(h)) {
      t_closingFrame = h;
      t_closingSince = GetTickCount();
      return S_OK;  // in place of Windows' own animation
    }
    if (transition == kOpeningTransition && GetCloakedFlags(h) == DWM_CLOAKED_SHELL) RememberOpening(h);
  }
  return TransitionWindow_Original(h, transition);
}

// Has ApplicationFrameHost's copy of the mod hide the frame its own way before
// Explorer uncloaks it. Explorer can hold a lock here, so this thread answers no
// messages meanwhile (SMTO_BLOCK).
static void AnnounceOpen(HWND frame) {
  if (!GetSettings().open) return;
  HWND animator = FrameAnimator(frame);
  if (!animator) return;
  const long long t0 = QpcNow();
  const bool covered = RequestCover(animator, kOpenRequestMsg, frame, SMTO_BLOCK);
  Wh_Log(L"Store app opening: %s in %.2f ms", covered ? L"covered" : L"not covered", QpcToMs(QpcNow() - t0));
}

// Explorer cloaks or uncloaks a frame. Returns true if that is to be left out.
static bool OnFrameCloak(HWND frame, bool cloak) {
  if (cloak) {
    // Later than that, the close came to nothing and this is a desktop switch.
    return std::exchange(t_closingFrame, nullptr) == frame && GetTickCount() - t_closingSince < kClosingMs &&
           LeaveUncloaked(frame);
  }
  ForgetUncloaked(frame);
  if (TakeOpening(frame) && HooksActive()) AnnounceOpen(frame);
  return false;
}

// Paint tracking, used to decide when an opening window is ready. Costs one
// atomic read while nothing is animating.
using EndPaint_t = decltype(&EndPaint);
static EndPaint_t EndPaint_Original = EndPaint;

BOOL WINAPI EndPaint_Hook(HWND h, const PAINTSTRUCT* ps) {
  const BOOL result = EndPaint_Original(h, ps);
  if (g_activeSlots.load(std::memory_order_relaxed) > 0) {
    HWND root = GetAncestor(h, GA_ROOT);
    Slot* a = FindSlot(root ? root : h);
    if (a && a->kind == kOpen && !a->paintDone.load()) {
      a->lastPaint.store(QpcNow());
      // This runs on the painting thread itself. Once it has no window left
      // to paint (the frame and all of its child controls), the app is drawn.
      if (!(HIWORD(GetQueueStatus(QS_PAINT)) & QS_PAINT)) {
        a->paintDone.store(true);
        Wake();
      }
    }
  }
  return result;
}

// While the mod holds a window's cloak, the app's own cloak requests are
// recorded instead of applied, and an uncloak means "my first frame is ready".
// An app that cloaks a window on screen is hiding it: Discord does so right before
// it hides it, which is then too late to animate.
HRESULT WINAPI DwmSetWindowAttribute_Hook(HWND h, DWORD attr, LPCVOID data, DWORD size) {
  if (attr == DWMWA_CLOAK && data && size >= sizeof(BOOL) && !t_bypass) {
    const bool cloak = *(const BOOL*)data != FALSE;
    if (TransitionWindow_Original && IsStoreFrame(h) && OnFrameCloak(h, cloak)) return S_OK;
    EnterCriticalSection(&g_cloakLock);
    Slot* a = FindSlot(h);
    if (a) {
      a->appCloak.store(cloak ? 1 : 0);
      if (!cloak) a->appUncloaked.store(true);
    }
    LeaveCriticalSection(&g_cloakLock);
    if (a) {
      Wake();
      return S_OK;
    }
    if (cloak && HooksActive() && GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) {
      const Settings s = GetSettings();
      if (IsOnScreen(h) && s.close && s.hideAsClose && IsCandidate(h, s, 0)) {
        Slot* hiding = HoldForFade(h, kHide, s, {});
        FocusAnimatingNext(h);
        const HRESULT result = g_origDwmSetWindowAttribute(h, attr, data, size);
        if (hiding) {
          GiveBackWindow(h, {false, 1});  // it stays cloaked
          UnrefSlot(hiding);
        }
        return result;
      }
    }
  }
  return g_origDwmSetWindowAttribute(h, attr, data, size);
}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

static bool IsWindows11() {
  using RtlGetVersion_t = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
  auto fn = (RtlGetVersion_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
  RTL_OSVERSIONINFOW v = {sizeof(v)};
  if (!fn || fn(&v) != 0) return true;
  return v.dwBuildNumber >= 22000;
}

BOOL Wh_ModInit() {
  // Services have no desktop to animate on, and Chromium/Electron helper
  // processes (renderers, GPU, utilities) never own a top-level window.
  DWORD session = 0;
  if (ProcessIdToSessionId(GetCurrentProcessId(), &session) && session == 0) return FALSE;
  if (wcsstr(GetCommandLineW(), L" --type=")) return FALSE;

  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_qpcFreq = f.QuadPart ? f.QuadPart : 1;
  // The overlay is built on Windows 11's DWM (shared composition thumbnails).
  if (!IsWindows11()) return FALSE;
  g_pid = GetCurrentProcessId();
  GetModuleHandleExW(
      GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      (LPCWSTR)&OverlayWndProc, (HMODULE*)&g_module);
  g_shutdownInProgress = (RtlDllShutdownInProgress_t)GetProcAddress(
      GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");
  InitializeCriticalSection(&g_cloakLock);
  LoadSettings();

  WindhawkUtils::SetFunctionHook(SetWindowPos, SetWindowPos_Hook, &SetWindowPos_Original);
  WindhawkUtils::SetFunctionHook(MoveWindow, MoveWindow_Hook, &MoveWindow_Original);
  WindhawkUtils::SetFunctionHook(PostMessageW, PostMessageW_Hook, &PostMessageW_Original);
  WindhawkUtils::SetFunctionHook(PostMessageA, PostMessageA_Hook, &PostMessageA_Original);
  WindhawkUtils::SetFunctionHook(CreateWindowExW, CreateWindowExW_Hook,
                                 &CreateWindowExW_Original);
  WindhawkUtils::SetFunctionHook(CreateWindowExA, CreateWindowExA_Hook,
                                 &CreateWindowExA_Original);
  WindhawkUtils::SetFunctionHook(EndPaint, EndPaint_Hook, &EndPaint_Original);
  WindhawkUtils::SetFunctionHook(DwmSetWindowAttribute, DwmSetWindowAttribute_Hook,
                                 &g_origDwmSetWindowAttribute);
  if (IsProcess(L"ApplicationFrameHost.exe")) {
    if (auto create = (CreateWindowInBandEx_t)GetProcAddress(GetModuleHandleW(L"user32.dll"), "CreateWindowInBandEx")) {
      WindhawkUtils::SetFunctionHook(create, CreateWindowInBandEx_Hook, &CreateWindowInBandEx_Original);
    }
  } else if (IsProcess(L"explorer.exe") && (g_uncloakedTimers = CreateTimerQueue())) {
    if (TransitionWindow_t transition = FindTransitionWindow()) {
      WindhawkUtils::SetFunctionHook(transition, TransitionWindow_Hook, &TransitionWindow_Original);
    }
  }
  return TRUE;
}

// The threads that already have an app's window when the mod loads, or when its
// animations are turned on, are hooked now. With a window on screen, the process
// also gets its animation thread, so it can answer other processes before it
// next creates a window.
static BOOL CALLBACK HookAppWindowThread(HWND w, LPARAM) {
  DWORD pid = 0;
  const DWORD thread = GetWindowThreadProcessId(w, &pid);
  if (pid != g_pid || !HasAppFrame(GetWindowLongW(w, GWL_STYLE))) return TRUE;
  if (IsWindowVisible(w)) {
    if (!IsHungAppWindow(w)) WatchWindow(w);
    EnsureAnimThread();
  }
  HookThreadAsNeeded(thread);
  return TRUE;
}

void Wh_ModAfterInit() {
  if (g_anyEnabled.load()) EnumWindows(HookAppWindowThread, 0);
}

void Wh_ModSettingsChanged() {
  LoadSettings();
  Wh_ModAfterInit();
}

void Wh_ModBeforeUninit() {
  g_unloading.store(true);
  Wake();
  UnhookThreads();
}

void Wh_ModUninit() {
  g_unloading.store(true);
  Wake();
  CloakLeftovers();
  if (g_animThread) WaitForSingleObject(g_animThread, INFINITE);
  CloseHandleAndClear(g_animThread);
  for (Slot& a : g_slots) {
    // Claimed but never picked up by the thread: give the window back and
    // release any hook that is still waiting.
    if (a.state.load() != kFree) LetGo(&a);
  }
  UnwatchWindows();
  // An app's thread can still be in a thread hook, which Windhawk doesn't know of.
  while (g_inThreadHook.load() > 0) Sleep(1);
  // Only now, as those threads can still let a window go (Leave).
  CloseHandleAndClear(g_wakeEvent);
  for (Slot& a : g_slots) {
    FinishLeaving(&a);
    if (a.state.load() != kFree) continue;  // a function hook may still use its events
    CloseHandleAndClear(a.gateEvent);
    CloseHandleAndClear(a.contentEvent);
  }
  DeleteCriticalSection(&g_cloakLock);
}
