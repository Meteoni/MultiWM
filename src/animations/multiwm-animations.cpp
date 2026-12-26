// ==WindhawkMod==
// @id              multiwm-animations
// @name            MultiWM Animations
// @description     Hyprland-style animations for opening, closing, minimizing and moving windows. MultiWM not required.
// @version         1.0.0
// @author          meteoni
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
// @exclude         ApplicationFrameHost.exe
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
// @compilerOptions -ldwmapi -luser32 -limm32
// @license         MIT
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# MultiWM Animations

Animates windows when they open, close, minimize, restore and move, in the style
of the Linux compositors Hyprland and niri.

Works on its own. With [MultiWM](https://github.com/Meteoni/MultiWM), tiles glide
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

## Notes

- If another mod changes the corner radius of your windows, set **Window corner
  radius** to the same value.
- Turn off the open and close animations of other window animation mods.
- Windows have no shadow while they animate.
- Nothing animates over Remote Desktop, or while **Animation effects** is off in
  Windows' accessibility settings.
- Apps that Titlebar For Everyone runs in don't animate: it changes a window this
  mod needs.
- Store apps such as Calculator keep their own animations.
- Moves aren't animated when a normal app moves the window of an app that runs
  as administrator.
- An app that hides to the tray when you minimize it now also does so when you
  minimize it from the taskbar.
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
    L"ApplicationFrameWindow",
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

static bool IsCandidate(HWND h, const Settings& s, bool forOpen) {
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
  const DWORD cloaked = GetCloakedFlags(h);
  if (forOpen ? (cloaked & ~(DWORD)DWM_CLOAKED_APP) != 0 : cloaked != 0) return false;
  return true;
}

using RtlDllShutdownInProgress_t = BOOLEAN(NTAPI*)();
static RtlDllShutdownInProgress_t g_shutdownInProgress = nullptr;

// ---------------------------------------------------------------------------
// Open: cloak before the window becomes visible, show, hand over.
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

static Slot* BeginOpen(HWND h, int kind, const Settings& s) {
  Slot* a = ClaimSlot(h, kind, s);
  if (!a) return nullptr;
  // Marked before the cloak, so a window manager reacting to the cloak or the
  // show already sees the mark. GiveBackWindow clears it.
  MarkAnimationCloak(h);
  if (!IsIconic(h)) CloakForOpen(a);  // else see CloakOnRestore
  SetTransitionsDisabled(h, true);
  return a;
}

// A minimized window is cloaked during the restore, just before it leaves the
// taskbar. After a display change (plugging in the charger can change the
// refresh rate), Windows updates a minimized window's position as the restore
// starts, but puts that off while the window is cloaked. It would then happen
// at our uncloak, and minimize the window again.
//
// The update can minimize the window once more before the restore goes on.
// Windows skips that for a visible window, but for one hidden in the tray it
// focuses the next window, which then stays in front. So it is refused.
static thread_local Slot* t_restoring = nullptr;
static thread_local bool t_minimizeRefused = false;

static bool IsMinimizeCmd(int cmd) {
  return cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE ||
         cmd == SW_FORCEMINIMIZE;
}

static bool StartedMinimized() {
  STARTUPINFOW startup = {sizeof(startup)};
  GetStartupInfoW(&startup);
  return (startup.dwFlags & STARTF_USESHOWWINDOW) && IsMinimizeCmd(startup.wShowWindow);
}

static LRESULT CALLBACK CloakOnRestore(int code, WPARAM wParam, LPARAM lParam) {
  if (code == HCBT_MINMAX && t_restoring && (HWND)wParam == t_restoring->target) {
    if (IsMinimizeCmd(LOWORD(lParam))) {
      Wh_Log(L"restore: refused a minimize inside it (command %d)", LOWORD(lParam));
      t_minimizeRefused = true;
      return 1;
    }
    CloakForOpen(std::exchange(t_restoring, nullptr));
  }
  return CallNextHookEx(nullptr, code, wParam, lParam);
}

// Hands the window to the animation thread, or back if it was not shown.
static void EndOpen(Slot* a, bool shown) {
  if (shown && !g_unloading.load() && EnsureAnimThread()) {
    PublishSlot(a);
    return;
  }
  HandBack(a);
  UnrefSlot(a);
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

// Called right before `h` closes, hides or minimizes, whether that is animated
// or not: the windows behind it can be animating either way.
static void PassFocus(HWND h, bool minimize) {
  if (!FocusAnimatingNext(h) || !minimize) return;
  // A plain minimize would have Windows choose again, a moment later.
  const bool bypassed = std::exchange(t_bypass, true);
  ShowWindow(h, SW_SHOWMINNOACTIVE);
  t_bypass = bypassed;
}

// Whether a ShowWindow command takes `h` off the screen.
static bool GoesAway(HWND h, int cmd) {
  return (cmd == SW_HIDE || IsMinimizeCmd(cmd)) && IsWindowVisible(h) && !IsIconic(h);
}

// PassFocus for a ShowWindow command that is not animated.
static void PassFocusBefore(HWND h, int cmd) {
  if (GoesAway(h, cmd)) PassFocus(h, cmd != SW_HIDE);
}

// `cloak` is the window's when the close took it over from an open or a move.
template <typename F>
static auto RunClose(HWND h, int kind, const Settings& s, Cloak cloak, F&& callOriginal)
    -> decltype(callOriginal()) {
  // During process shutdown other threads may already be gone; never wait.
  Slot* a = nullptr;
  if (!(g_shutdownInProgress && g_shutdownInProgress())) a = ClaimSlot(h, kind, s);
  bool covered = false;
  if (a && EnsureAnimThread()) {
    a->cloakedByUs.store(cloak.ours);
    a->appCloak.store(cloak.app);
    SetTransitionsDisabled(h, true);
    const ULONGLONG deadline = HoldDeadline(s);
    a->refs.fetch_add(1);  // keeps the slot ours until the end of this block
    PublishSlot(a);
    WaitAnsweringSent(a->gateEvent, deadline);
    // Without an overlay by now, the window goes natively.
    int g = kGateWaiting;
    covered = !a->gate.compare_exchange_strong(g, kGateAbandoned) && g == kGateCovered;
    // A minimized window can still be shown (see CoverClosing).
    if (covered && kind != kMinimize) WaitForContentGone(a, deadline);
    cloak = CloakOf(a);
    UnrefSlot(a);
  } else if (a) {
    UnrefSlot(a);
  }
  if (!covered) GiveBackWindow(h, cloak);

  t_bypass = true;
  PassFocus(h, kind == kMinimize);
  auto result = callOriginal();
  t_bypass = false;

  // Destroyed, hidden or minimized now, so lifting the cloak shows nothing
  // (or shows the window again, if the app's call failed).
  if (covered) GiveBackWindow(h, cloak);
  return result;
}

template <typename F>
static auto Animated(HWND h, int kind, const Settings& s, F&& callOriginal)
    -> decltype(callOriginal()) {
  auto notAnimated = [&] {
    if (!IsOpenKind(kind)) PassFocus(h, kind == kMinimize);
    return callOriginal();
  };
  Cloak cloak;
  bool taken = false;
  if (Slot* opening = FindSlot(h)) {
    // Only a close, hide or minimize of a window that is still opening or
    // moving continues its animation; anything else on an animating window
    // passes.
    if (IsOpenKind(kind) || !HoldsCloak(opening->kind)) return notAnimated();
    if (!TakeOver(opening, h, &cloak)) return notAnimated();
    taken = true;
    Wake();
  }
  // A window taken over is cloaked by this mod, which the open check allows.
  if (!IsCandidate(h, s, IsOpenKind(kind) || taken)) {
    if (taken) GiveBackWindow(h, cloak);
    return notAnimated();
  }
  if (!IsOpenKind(kind)) return RunClose(h, kind, s, cloak, callOriginal);

  // The window is cloaked before it is shown, and handed to the animation
  // thread only after the app's ShowWindow has returned: overlay work while
  // the app is showing a window competes with it for the window manager's
  // lock and measurably slows the app down. When the call takes long, that
  // thread starts without waiting for it (ShowTakesLong).
  Slot* a = BeginOpen(h, kind, s);
  if (!a) return callOriginal();
  a->refs.fetch_add(1);  // keeps the slot ours until the end of this block
  a->state.store(kShowing);
  Wake();
  g_showsInProgress.fetch_add(1);
  HHOOK hook = nullptr;
  if (IsIconic(h)) {
    t_restoring = a;
    t_minimizeRefused = false;
    hook = SetWindowsHookExW(WH_CBT, CloakOnRestore, nullptr, GetCurrentThreadId());
  }
  auto result = callOriginal();
  if (hook) UnhookWindowsHookEx(hook);
  const bool missed = std::exchange(t_restoring, nullptr) == a;  // shown without the cloak
  // No restore followed. In an app started minimized, Windows can turn a show
  // into a minimize (SW_SHOWDEFAULT), so the refused one was meant. Otherwise
  // the app blocked the restore (WM_QUERYOPEN), and it stays refused.
  if (missed && t_minimizeRefused && StartedMinimized()) result = callOriginal();
  g_showsInProgress.fetch_sub(1);
  int showing = kShowing;
  if (a->state.compare_exchange_strong(showing, kClaimed)) {
    EndOpen(a, !missed && IsWindowVisible(h) && !IsIconic(h));
  }
  UnrefSlot(a);
  return result;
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
  if (!IsWindowVisible(h) || IsIconic(h) || IsZoomed(h) || !IsCandidate(h, s, false)) return nullptr;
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

static bool IsRestoreCmd(int cmd) {
  return cmd == SW_RESTORE || cmd == SW_SHOWNORMAL || cmd == SW_SHOWMAXIMIZED ||
         cmd == SW_SHOWNOACTIVATE || cmd == SW_SHOWDEFAULT;
}

// The animation a ShowWindow command plays, or -1. The other ways to show,
// hide, minimize and restore are translated to these commands.
static int ClassifyShowCmd(HWND h, int cmd, const Settings& s) {
  const bool visible = IsWindowVisible(h) != FALSE;
  if (cmd == SW_HIDE) return visible && s.close && s.hideAsClose && !IsIconic(h) ? kHide : -1;
  if (IsMinimizeCmd(cmd)) return visible && !IsIconic(h) && s.close && s.minimizeRestore ? kMinimize : -1;
  if (!visible) return s.open ? kOpen : -1;
  if (IsIconic(h) && IsRestoreCmd(cmd) && s.open && s.minimizeRestore) return kRestore;
  return -1;
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------

using ShowWindow_t = decltype(&ShowWindow);
static ShowWindow_t ShowWindow_Original = ShowWindow;

BOOL WINAPI ShowWindow_Hook(HWND h, int cmd) {
  if (!HooksActive()) return ShowWindow_Original(h, cmd);
  const Settings s = GetSettings();
  const int kind = ClassifyShowCmd(h, cmd, s);
  if (kind < 0) {
    PassFocusBefore(h, cmd);
    return ShowWindow_Original(h, cmd);
  }
  return Animated(h, kind, s, [&] { return ShowWindow_Original(h, cmd); });
}

// Explorer (the taskbar, Alt+Tab, Task View) and other tools minimize and
// restore other apps' windows from their own process, where they cannot be
// animated. The request is handed to the window as the system command its own
// minimize button sends, so the copy of the mod in the window's process animates
// it (as the Windows 7 Window Animations Restorer mod does). Only where the mod
// runs in that process: elsewhere the app would get the changed request for nothing.
static bool ForwardToOwner(HWND h, int cmd) {
  const bool minimize = cmd == SW_MINIMIZE;
  if (!minimize && cmd != SW_RESTORE) return false;
  const Settings s = GetSettings();
  if (!s.minimizeRestore || !(minimize ? s.close : s.open)) return false;
  if (minimize ? IsIconic(h) : !IsIconic(h)) return false;
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(h, &pid) || pid == g_pid) return false;
  const LONG style = GetWindowLongW(h, GWL_STYLE);
  if ((style & (WS_CHILD | WS_CAPTION | WS_MINIMIZEBOX)) != (WS_CAPTION | WS_MINIMIZEBOX)) return false;
  if (!IsWindowVisible(h) || IsHungAppWindow(h)) return false;
  if (!FindAnimator(pid)) return false;
  // Fails for windows of elevated processes, which then get the original.
  if (!PostMessageW(h, WM_SYSCOMMAND, minimize ? SC_MINIMIZE : SC_RESTORE, 0)) return false;
  Wh_Log(L"%s of another process's window forwarded to it", minimize ? L"minimize" : L"restore");
  return true;
}

// An app can also show, hide, minimize and restore its own window with
// ShowWindowAsync, as Zed and Discord do. Windows carries that out on the
// window's thread, inside its next GetMessage, so this does the same with a
// message hook there. A system command would not do: an app that answers one
// with ShowWindowAsync would get it again, forever.
static SRWLOCK g_ownShowLock = SRWLOCK_INIT;
static HHOOK g_ownShowHook = nullptr;  // on the first such thread; others are not animated
static DWORD g_ownShowThread = 0;
static UINT g_ownShowMsg = 0;  // wParam the ShowWindow command

static LRESULT CALLBACK RunOwnShow(int code, WPARAM wParam, LPARAM lParam) {
  MSG* msg = (MSG*)lParam;
  if (code == HC_ACTION && wParam == PM_REMOVE && msg->message == g_ownShowMsg) {
    const HWND h = msg->hwnd;
    const int cmd = (int)msg->wParam;
    msg->message = WM_NULL;
    ShowWindow_Hook(h, cmd);
  }
  return CallNextHookEx(nullptr, code, wParam, lParam);
}

static bool PostToOwnThread(HWND h, int cmd) {
  DWORD pid = 0;
  const DWORD thread = GetWindowThreadProcessId(h, &pid);
  if (!thread || pid != g_pid) return false;
  // Once one is posted, all of that thread's are, so they stay in order.
  if (ClassifyShowCmd(h, cmd, GetSettings()) < 0 && !GoesAway(h, cmd) && g_ownShowThread != thread) {
    return false;
  }
  AcquireSRWLockExclusive(&g_ownShowLock);
  if (!g_ownShowHook && !g_unloading.load()) {
    g_ownShowMsg = RegisterWindowMessageW(L"MultiWMAnimations.OwnShow");
    if (g_ownShowMsg) g_ownShowHook = SetWindowsHookExW(WH_GETMESSAGE, RunOwnShow, nullptr, thread);
    g_ownShowThread = thread;
  }
  const bool posted = g_ownShowHook && g_ownShowThread == thread &&
                      PostMessageW(h, g_ownShowMsg, (WPARAM)cmd, 0);
  ReleaseSRWLockExclusive(&g_ownShowLock);
  return posted;
}

using ShowWindowAsync_t = decltype(&ShowWindowAsync);
static ShowWindowAsync_t ShowWindowAsync_Original = ShowWindowAsync;

BOOL WINAPI ShowWindowAsync_Hook(HWND h, int cmd) {
  if (HooksActive() && (PostToOwnThread(h, cmd) || ForwardToOwner(h, cmd))) return TRUE;
  return ShowWindowAsync_Original(h, cmd);
}

using SetWindowPlacement_t = decltype(&SetWindowPlacement);
static SetWindowPlacement_t SetWindowPlacement_Original = SetWindowPlacement;

BOOL WINAPI SetWindowPlacement_Hook(HWND h, const WINDOWPLACEMENT* wp) {
  if (!HooksActive() || !wp || wp->length != sizeof(WINDOWPLACEMENT)) {
    return SetWindowPlacement_Original(h, wp);
  }
  const Settings s = GetSettings();
  const int kind = ClassifyShowCmd(h, (int)wp->showCmd, s);
  if (kind < 0) {
    PassFocusBefore(h, (int)wp->showCmd);
    return SetWindowPlacement_Original(h, wp);
  }
  return Animated(h, kind, s, [&] { return SetWindowPlacement_Original(h, wp); });
}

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
static bool RequestCover(HWND animator, HWND h) {
  const ULONGLONG end = GetTickCount64() + 100;
  HANDLE pause = nullptr;
  DWORD_PTR answer = kMovePreparing;
  while (answer == kMovePreparing) {
    const ULONGLONG now = GetTickCount64();
    if (now >= end || !SendMessageTimeoutW(animator, kMoveRequestMsg, (WPARAM)h, 0,
                                           SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT, (UINT)(end - now),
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
// cover the window first (CoverForMove). Where that copy is missing, stuck or
// elevated, the window just moves. A dragged window follows the pointer as it
// is.
static void AnnounceMove(HWND h, int x, int y, int cx, int cy, UINT flags) {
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
  const bool covered = RequestCover(animator, h);
  Wh_Log(L"move of another process's window: %s in %.2f ms", covered ? L"covered" : L"not covered",
         QpcToMs(QpcNow() - t0));
}

using SetWindowPos_t = decltype(&SetWindowPos);
static SetWindowPos_t SetWindowPos_Original = SetWindowPos;

BOOL WINAPI SetWindowPos_Hook(HWND h, HWND after, int x, int y, int cx, int cy,
                              UINT flags) {
  if (!HooksActive()) return SetWindowPos_Original(h, after, x, y, cx, cy, flags);
  if (!(flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW))) {
    AnnounceMove(h, x, y, cx, cy, flags);
    return SetWindowPos_Original(h, after, x, y, cx, cy, flags);
  }
  const Settings s = GetSettings();
  const bool hide =
      (flags & SWP_HIDEWINDOW) && (!(flags & SWP_SHOWWINDOW) || IsWindowVisible(h));
  const int kind = ClassifyShowCmd(h, hide ? SW_HIDE : SW_SHOWNA, s);
  if (kind < 0) {
    // Some window managers pass SWP_SHOWWINDOW with every move.
    if (hide) PassFocusBefore(h, SW_HIDE);
    else AnnounceMove(h, x, y, cx, cy, flags);
    return SetWindowPos_Original(h, after, x, y, cx, cy, flags);
  }
  return Animated(h, kind, s,
                  [&] { return SetWindowPos_Original(h, after, x, y, cx, cy, flags); });
}

using MoveWindow_t = decltype(&MoveWindow);
static MoveWindow_t MoveWindow_Original = MoveWindow;

BOOL WINAPI MoveWindow_Hook(HWND h, int x, int y, int cx, int cy, BOOL repaint) {
  if (HooksActive()) AnnounceMove(h, x, y, cx, cy, 0);
  return MoveWindow_Original(h, x, y, cx, cy, repaint);
}

// Windows created with WS_VISIBLE are shown inside CreateWindowEx without
// going through ShowWindow. They have not painted yet when it returns, so
// cloaking them right then hides them before anything is drawn.
static void OnCreatedVisible(HWND h) {
  const Settings s = GetSettings();
  if (!s.open || !IsWindowVisible(h) || IsIconic(h) || FindSlot(h)) return;
  if (!IsCandidate(h, s, true)) return;
  if (Slot* a = BeginOpen(h, kOpen, s)) EndOpen(a, true);
}

// The animation thread is started (and warmed up) as soon as the process
// creates its first app-like window, which is normally well before it is
// shown. Processes that never create one never get the thread; every process
// with one has it, whichever animations are on, to answer other processes
// (see FindAnimator).
static void OnCreated(HWND h, DWORD style, DWORD exStyle) {
  if (style & WS_VISIBLE) OnCreatedVisible(h);
  if (!(exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) && HasAppFrame((LONG)style)) {
    EnsureAnimThread();
  }
}

using CreateWindowExW_t = decltype(&CreateWindowExW);
static CreateWindowExW_t CreateWindowExW_Original = CreateWindowExW;

HWND WINAPI CreateWindowExW_Hook(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x,
                                 int y, int w, int h, HWND parent, HMENU menu,
                                 HINSTANCE inst, LPVOID param) {
  HWND hwnd = CreateWindowExW_Original(ex, cls, name, style, x, y, w, h, parent, menu,
                                       inst, param);
  if (hwnd && !(style & WS_CHILD) && HooksActive()) OnCreated(hwnd, style, ex);
  return hwnd;
}

using CreateWindowExA_t = decltype(&CreateWindowExA);
static CreateWindowExA_t CreateWindowExA_Original = CreateWindowExA;

HWND WINAPI CreateWindowExA_Hook(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x,
                                 int y, int w, int h, HWND parent, HMENU menu,
                                 HINSTANCE inst, LPVOID param) {
  HWND hwnd = CreateWindowExA_Original(ex, cls, name, style, x, y, w, h, parent, menu,
                                       inst, param);
  if (hwnd && !(style & WS_CHILD) && HooksActive()) OnCreated(hwnd, style, ex);
  return hwnd;
}

template <typename F>
static auto OnDestroy(HWND h, F&& callOriginal) -> decltype(callOriginal()) {
  if (!HooksActive()) return callOriginal();
  WaitForContentRelease(h);
  const LONG style = GetWindowLongW(h, GWL_STYLE);
  if ((style & (WS_CHILD | WS_VISIBLE | WS_MINIMIZE)) != WS_VISIBLE) return callOriginal();
  if (GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId() || !IsWindowVisible(h)) {
    return callOriginal();
  }
  const Settings s = GetSettings();
  if (!s.close) {
    PassFocus(h, false);
    return callOriginal();
  }
  return Animated(h, kClose, s, callOriginal);
}

using DestroyWindow_t = decltype(&DestroyWindow);
static DestroyWindow_t DestroyWindow_Original = DestroyWindow;

BOOL WINAPI DestroyWindow_Hook(HWND h) {
  return OnDestroy(h, [&] { return DestroyWindow_Original(h); });
}

// The minimize button and the taskbar both reach the window as WM_SYSCOMMAND,
// which DefWindowProc carries out without going through ShowWindow. It also
// destroys a window on WM_CLOSE without going through DestroyWindow.
template <typename F>
static LRESULT OnSysCommand(HWND h, WPARAM wParam, F&& callOriginal) {
  const UINT cmd = (UINT)(wParam & 0xFFF0);
  const bool minimize = cmd == SC_MINIMIZE;
  // SC_RESTORE also un-maximizes, which is not animated.
  if (!minimize && !(cmd == SC_RESTORE && IsIconic(h))) return callOriginal();
  if (!HooksActive()) return callOriginal();
  const Settings s = GetSettings();
  const int show = minimize ? SW_MINIMIZE : SW_RESTORE;
  const int kind = ClassifyShowCmd(h, show, s);
  if (kind < 0) {
    PassFocusBefore(h, show);
    return callOriginal();
  }
  return Animated(h, kind, s, callOriginal);
}

using DefWindowProcW_t = decltype(&DefWindowProcW);
static DefWindowProcW_t DefWindowProcW_Original = DefWindowProcW;

LRESULT WINAPI DefWindowProcW_Hook(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
  auto callOriginal = [&] { return DefWindowProcW_Original(h, msg, wParam, lParam); };
  if (msg == WM_SYSCOMMAND) return OnSysCommand(h, wParam, callOriginal);
  if (msg == WM_CLOSE) return OnDestroy(h, callOriginal);
  return callOriginal();
}

using DefWindowProcA_t = decltype(&DefWindowProcA);
static DefWindowProcA_t DefWindowProcA_Original = DefWindowProcA;

LRESULT WINAPI DefWindowProcA_Hook(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
  auto callOriginal = [&] { return DefWindowProcA_Original(h, msg, wParam, lParam); };
  if (msg == WM_SYSCOMMAND) return OnSysCommand(h, wParam, callOriginal);
  if (msg == WM_CLOSE) return OnDestroy(h, callOriginal);
  return callOriginal();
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
// it calls ShowWindow, which is then too late to animate.
HRESULT WINAPI DwmSetWindowAttribute_Hook(HWND h, DWORD attr, LPCVOID data, DWORD size) {
  if (attr == DWMWA_CLOAK && data && size >= sizeof(BOOL) && !t_bypass) {
    const bool cloak = *(const BOOL*)data != FALSE;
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
      if (ClassifyShowCmd(h, SW_HIDE, s) == kHide && IsCandidate(h, s, false)) {
        const Cloak byApp = {false, 1};  // it stays cloaked afterwards
        return RunClose(h, kHide, s, byApp,
                        [&] { return g_origDwmSetWindowAttribute(h, attr, data, size); });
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

  WindhawkUtils::SetFunctionHook(ShowWindow, ShowWindow_Hook, &ShowWindow_Original);
  WindhawkUtils::SetFunctionHook(ShowWindowAsync, ShowWindowAsync_Hook, &ShowWindowAsync_Original);
  WindhawkUtils::SetFunctionHook(SetWindowPlacement, SetWindowPlacement_Hook,
                                 &SetWindowPlacement_Original);
  WindhawkUtils::SetFunctionHook(SetWindowPos, SetWindowPos_Hook, &SetWindowPos_Original);
  WindhawkUtils::SetFunctionHook(MoveWindow, MoveWindow_Hook, &MoveWindow_Original);
  WindhawkUtils::SetFunctionHook(PostMessageW, PostMessageW_Hook, &PostMessageW_Original);
  WindhawkUtils::SetFunctionHook(PostMessageA, PostMessageA_Hook, &PostMessageA_Original);
  WindhawkUtils::SetFunctionHook(CreateWindowExW, CreateWindowExW_Hook,
                                 &CreateWindowExW_Original);
  WindhawkUtils::SetFunctionHook(CreateWindowExA, CreateWindowExA_Hook,
                                 &CreateWindowExA_Original);
  WindhawkUtils::SetFunctionHook(DestroyWindow, DestroyWindow_Hook, &DestroyWindow_Original);
  WindhawkUtils::SetFunctionHook(DefWindowProcW, DefWindowProcW_Hook,
                                 &DefWindowProcW_Original);
  WindhawkUtils::SetFunctionHook(DefWindowProcA, DefWindowProcA_Hook,
                                 &DefWindowProcA_Original);
  WindhawkUtils::SetFunctionHook(EndPaint, EndPaint_Hook, &EndPaint_Original);
  WindhawkUtils::SetFunctionHook(DwmSetWindowAttribute, DwmSetWindowAttribute_Hook,
                                 &g_origDwmSetWindowAttribute);
  return TRUE;
}

static BOOL CALLBACK FindShownAppWindow(HWND w, LPARAM lp) {
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid != g_pid || !IsWindowVisible(w)) return TRUE;
  if (!HasAppFrame(GetWindowLongW(w, GWL_STYLE))) return TRUE;
  *(bool*)lp = true;
  return FALSE;
}

// A process that already shows a window when the mod loads, or when its
// animations are turned on (OnCreated is not called while they are all off),
// gets its animation thread now, so it can answer other processes before it
// next creates a window.
void Wh_ModAfterInit() {
  if (g_animThread) return;
  bool found = false;
  EnumWindows(FindShownAppWindow, (LPARAM)&found);
  if (found) EnsureAnimThread();
}

void Wh_ModSettingsChanged() {
  LoadSettings();
  Wh_ModAfterInit();
}

void Wh_ModBeforeUninit() {
  g_unloading.store(true);
  Wake();
  AcquireSRWLockExclusive(&g_ownShowLock);
  if (g_ownShowHook) UnhookWindowsHookEx(std::exchange(g_ownShowHook, nullptr));
  ReleaseSRWLockExclusive(&g_ownShowLock);
}

void Wh_ModUninit() {
  g_unloading.store(true);
  Wake();
  if (g_animThread) WaitForSingleObject(g_animThread, INFINITE);
  CloseHandleAndClear(g_animThread);
  CloseHandleAndClear(g_wakeEvent);
  for (Slot& a : g_slots) {
    if (a.state.load() != kFree) {
      // Claimed but never picked up by the thread: give the window back and
      // release any hook that is still waiting, on events that must live on.
      LetGo(&a);
      continue;
    }
    CloseHandleAndClear(a.gateEvent);
    CloseHandleAndClear(a.contentEvent);
  }
  DeleteCriticalSection(&g_cloakLock);
}
