// ==WindhawkMod==
// @id              ios-app-animations
// @name            iOS App Animations
// @description     iOS-style app animations: windows grow out of a rounded app-icon tile when they open and shrink back into it when they close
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
// @compilerOptions -ldwmapi -lgdi32 -luser32 -ladvapi32 -limm32
// @license         MIT
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# iOS App Animations

Windows open and close the way apps do on an iPhone.

- **Open**: a rounded tile with the app's icon appears and springs open to the
  window's size. As soon as the app has drawn itself, its live content fades
  in inside the tile, and the real window takes over seamlessly.
- **Close, minimize, hide**: the window's live content shrinks into a rounded
  tile, dissolves into the app icon, and fades away. Minimized windows go to
  the taskbar; closed ones collapse in place.
- **Restore**: from the taskbar, the window grows back out of the button you
  clicked.

## Never slower than without it

If the app is still loading when the open animation finishes, the tile simply
waits at full size. The real window is revealed the moment the app has drawn
it: a slow app shows up exactly when it would have without the mod, and a
fast app is covered by the animation instead of flashing in half-drawn.

## Lightweight

Each animation is composed by DWM from a tiny pre-drawn tile and a live
thumbnail of the window, so a frame costs a handful of property updates no
matter how large the window is. Nothing is copied from the screen, and there
is no per-frame drawing. Processes only get an animation thread the first time
one of their windows animates.

## Notes

- If you use another mod that changes window corner radius (such as **Custom
  Window Corner Radius**), set **Window corner radius** to the same value so
  the hand-off is seamless.
- Disable the launch and close options of other window animation mods
  (Windows Animations, Mobile Open Animation) to avoid double animations.
- UWP apps (Settings, Calculator, ...) have their own system animations and
  are left alone.
- With **MultiWM**, opening and restored windows are tiled while they animate,
  so the animation ends in the window's tile and the other windows make room
  at the same time. With **MultiWM Companion** too, it starts there.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- openAnimation: true
  $name: Open animation
  $description: Windows grow out of an app-icon tile when they appear.
- closeAnimation: true
  $name: Close animation
  $description: Windows shrink into an app-icon tile when they go away.
- minimizeRestore: true
  $name: Animate minimize and restore
  $description: Minimizing shrinks the window into the taskbar; restoring grows it back out.
- hideAsClose: true
  $name: Animate hidden windows
  $description: Play the close animation when an app hides its window instead of closing it (apps that close to the tray).
- openDuration: 420
  $name: Open duration (ms)
- closeDuration: 360
  $name: Close duration (ms)
- maxWait: 5000
  $name: Wait for slow apps (ms)
  $description: >-
    If the app has not drawn its window when the open animation ends, the
    tile holds at full size until it has, at most this long. The window is
    revealed the moment it is ready. 0 reveals it right away.
- revealFade: 120
  $name: Reveal fade (ms)
  $description: When an app finishes loading after the open animation, the tile fades away over the already visible window in this time.
- tileSize: 96
  $name: Tile size
  $description: Size of the app tile the animation starts from and ends in, at 100% scaling.
- iconSize: 64
  $name: Icon size
  $description: Size of the app icon on the tile, at 100% scaling. 0 hides the icon.
- cornerRadius: 8
  $name: Window corner radius
  $description: >-
    Corner radius of your windows at 100% scaling. Windows 11 uses 8. Change
    it to match if another mod changes the corners.
- bounce: 0
  $name: Spring bounce (%)
  $description: 0 is the smooth, critically damped iOS motion. Higher values overshoot slightly.
- background: auto
  $name: Tile colour
  $options:
  - auto: Follow the app theme (light / dark)
  - light: Light
  - dark: Dark
- animateDialogs: false
  $name: Animate dialogs
  $description: Also animate dialog boxes and other windows owned by a visible window.
*/
// ==/WindhawkModSettings==

#include "ios_anim/common.h"
#include "ios_anim/curves.h"
#include "ios_anim/panel.h"
#include "ios_anim/engine.h"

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

static bool IsCandidate(HWND h, const Settings& s, bool forOpen) {
  DWORD pid = 0;
  if (!GetWindowThreadProcessId(h, &pid) || pid != g_pid) return false;
  const LONG style = GetWindowLongW(h, GWL_STYLE);
  if (style & WS_CHILD) return false;
  const LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
  if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
  const bool caption = (style & WS_CAPTION) == WS_CAPTION;
  const bool framed =
      (style & WS_THICKFRAME) && (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX));
  if (!caption && !framed) return false;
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

// Only generic host processes need the window's own icon; everyone else uses
// the high-resolution icon of the exe, which is cached.
static HICON HookIcon(HWND h) {
  if (!g_exeIsHost) return nullptr;
  DWORD_PTR icon = 0;
  if (SendMessageTimeoutW(h, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 20,
                          &icon) &&
      icon) {
    return (HICON)icon;
  }
  return (HICON)GetClassLongPtrW(h, GCLP_HICON);
}

using RtlDllShutdownInProgress_t = BOOLEAN(NTAPI*)();
static RtlDllShutdownInProgress_t g_shutdownInProgress = nullptr;

// ---------------------------------------------------------------------------
// Open: cloak before the window becomes visible, show, hand over.
// ---------------------------------------------------------------------------

static Slot* BeginOpen(HWND h, int kind, const Settings& s) {
  Slot* a = ClaimSlot(h, kind, s);
  if (!a) return nullptr;
  a->hookIcon = HookIcon(h);
  // Marked before the cloak, so a window manager reacting to the cloak or the
  // show already sees the mark. RestoreTargetCloak clears it.
  MarkAnimationCloak(h);
  if (GetCloakedFlags(h) & DWM_CLOAKED_APP) {
    // Chromium and friends cloak their window until the first frame; their
    // own uncloak becomes our ready signal.
    a->appCloak.store(1);
  } else if (SetCloak(h, true)) {
    a->cloakedByUs.store(true);
  } else {
    ClearAnimationCloak(h);
  }
  SetTransitionsDisabled(h, true);
  return a;
}

static void AbortOpen(Slot* a) {
  HWND h = a->target;
  a->key.store(nullptr);
  RestoreTargetCloak(a);
  if (IsWindow(h)) SetTransitionsDisabled(h, false);
  a->refs.store(1);
  UnrefSlot(a);
}

static bool CommitOpen(Slot* a) {
  if (!g_unloading.load() && EnsureAnimThread()) {
    PublishSlot(a);
    return true;
  }
  AbortOpen(a);
  return false;
}

// ---------------------------------------------------------------------------
// Close: let the overlay take over the window's image, hold the window until
// its content has dissolved into the tile (a fraction of the animation), then
// let it really go away.
// ---------------------------------------------------------------------------

struct OtherWindowSearch {
  HWND closing;
  bool found;
};

static BOOL CALLBACK FindOtherAppWindow(HWND w, LPARAM lp) {
  auto* s = (OtherWindowSearch*)lp;
  if (w == s->closing) return TRUE;
  DWORD pid = 0;
  GetWindowThreadProcessId(w, &pid);
  if (pid != g_pid || !IsWindowVisible(w)) return TRUE;
  if (GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return TRUE;
  if (GetWindow(w, GW_OWNER) == s->closing) return TRUE;  // goes away with it
  if (GetCloakedFlags(w)) return TRUE;
  s->found = true;
  return FALSE;
}

// Whether the window being closed is the last one the process shows, in which
// case the process is about to exit.
static bool IsLastAppWindow(HWND h) {
  OtherWindowSearch s = {h, false};
  EnumWindows(FindOtherAppWindow, (LPARAM)&s);
  return !s.found;
}

// Waits for the overlay while still answering messages other threads send to
// this one (posted messages stay queued). Other apps' broadcasts and DWM never
// wait on a closing window, and nothing runs that the app did not already
// allow by making cross-thread calls.
static void WaitAnsweringSent(HANDLE ev, DWORD timeoutMs) {
  const ULONGLONG end = GetTickCount64() + timeoutMs;
  for (;;) {
    const ULONGLONG now = GetTickCount64();
    if (now >= end) return;
    const DWORD r = MsgWaitForMultipleObjectsEx(1, &ev, (DWORD)(end - now), QS_SENDMESSAGE, 0);
    if (r != WAIT_OBJECT_0 + 1) return;
    MSG msg;
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
  }
}

template <typename F>
static auto RunClose(HWND h, int kind, const Settings& s, F&& callOriginal)
    -> decltype(callOriginal()) {
  // During process shutdown other threads may already be gone; never wait.
  Slot* a = nullptr;
  if (!(g_shutdownInProgress && g_shutdownInProgress())) a = ClaimSlot(h, kind, s);
  bool covered = false;
  if (a && a->gateEvent && EnsureAnimThread()) {
    a->hookIcon = HookIcon(h);
    // Apps often hide their last window just before exiting, so a hide is
    // treated like a close there.
    a->holdToEnd = (kind == kClose || kind == kHide) && IsLastAppWindow(h);
    SetTransitionsDisabled(h, true);
    const int crossMs = ClampInt((int)(s.closeMs * 0.25), 50, 120);
    const DWORD budget =
        a->holdToEnd ? 300 + (DWORD)s.closeMs : 150 + (DWORD)crossMs + 150;
    HANDLE ev = a->gateEvent;
    a->refs.fetch_add(1);  // keeps the slot ours until the gate has been read
    PublishSlot(a);
    WaitAnsweringSent(ev, budget);
    int g = kGateWaiting;
    if (a->gate.compare_exchange_strong(g, kGateAbandoned)) {
      covered = false;  // the overlay never showed up; animate natively
    } else {
      covered = g == kGateCovered || g == kGateProceed;
    }
    UnrefSlot(a);
    if (!covered) SetTransitionsDisabled(h, false);
  } else if (a) {
    UnrefSlot(a);
  }

  t_bypass = true;
  auto result = callOriginal();
  t_bypass = false;

  if (covered && kind != kClose && IsWindow(h)) {
    // Hidden or minimized now, so lifting the cloak shows nothing.
    SetCloak(h, false);
    SetTransitionsDisabled(h, false);
  }
  return result;
}

template <typename F>
static auto Animated(HWND h, int kind, const Settings& s, F&& callOriginal)
    -> decltype(callOriginal()) {
  if (FindSlot(h) || !IsCandidate(h, s, IsOpenKind(kind))) return callOriginal();
  if (!IsOpenKind(kind)) return RunClose(h, kind, s, callOriginal);

  // The window is cloaked before it is shown, and handed to the animation
  // thread only after the app's ShowWindow has returned: overlay work while
  // the app is showing a window competes with it for the window manager's
  // lock and measurably slows the app down.
  Slot* a = BeginOpen(h, kind, s);
  if (!a) return callOriginal();
  g_showsInProgress.fetch_add(1);
  auto result = callOriginal();
  g_showsInProgress.fetch_sub(1);
  if (IsWindowVisible(h) && !IsIconic(h)) {
    CommitOpen(a);
  } else {
    AbortOpen(a);
  }
  return result;
}

static bool HooksActive() {
  return !t_bypass && g_anyEnabled.load(std::memory_order_relaxed) &&
         !g_unloading.load(std::memory_order_relaxed);
}

static bool IsRestoreCmd(int cmd) {
  return cmd == SW_RESTORE || cmd == SW_SHOWNORMAL || cmd == SW_SHOWMAXIMIZED ||
         cmd == SW_SHOWNOACTIVATE || cmd == SW_SHOWDEFAULT;
}

static int ClassifyShowCmd(HWND h, int cmd, const Settings& s) {
  const bool visible = IsWindowVisible(h) != FALSE;
  switch (cmd) {
    case SW_HIDE:
      return visible && s.close && s.hideAsClose && !IsIconic(h) ? kHide : -1;
    case SW_MINIMIZE:
    case SW_SHOWMINIMIZED:
    case SW_SHOWMINNOACTIVE:
    case SW_FORCEMINIMIZE:
      return visible && !IsIconic(h) && s.close && s.minimizeRestore ? kMinimize : -1;
  }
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
  if (kind < 0) return ShowWindow_Original(h, cmd);
  return Animated(h, kind, s, [&] { return ShowWindow_Original(h, cmd); });
}

using SetWindowPlacement_t = decltype(&SetWindowPlacement);
static SetWindowPlacement_t SetWindowPlacement_Original = SetWindowPlacement;

BOOL WINAPI SetWindowPlacement_Hook(HWND h, const WINDOWPLACEMENT* wp) {
  if (!HooksActive() || !wp || wp->length != sizeof(WINDOWPLACEMENT)) {
    return SetWindowPlacement_Original(h, wp);
  }
  const Settings s = GetSettings();
  const int kind = ClassifyShowCmd(h, (int)wp->showCmd, s);
  if (kind < 0) return SetWindowPlacement_Original(h, wp);
  return Animated(h, kind, s, [&] { return SetWindowPlacement_Original(h, wp); });
}

using SetWindowPos_t = decltype(&SetWindowPos);
static SetWindowPos_t SetWindowPos_Original = SetWindowPos;

BOOL WINAPI SetWindowPos_Hook(HWND h, HWND after, int x, int y, int cx, int cy,
                              UINT flags) {
  if (!(flags & (SWP_SHOWWINDOW | SWP_HIDEWINDOW)) || !HooksActive()) {
    return SetWindowPos_Original(h, after, x, y, cx, cy, flags);
  }
  const Settings s = GetSettings();
  const bool visible = IsWindowVisible(h) != FALSE;
  int kind = -1;
  if ((flags & SWP_SHOWWINDOW) && !visible && s.open) {
    kind = kOpen;
  } else if ((flags & SWP_HIDEWINDOW) && visible && s.close && s.hideAsClose && !IsIconic(h)) {
    kind = kHide;
  }
  if (kind < 0) return SetWindowPos_Original(h, after, x, y, cx, cy, flags);
  return Animated(h, kind, s,
                  [&] { return SetWindowPos_Original(h, after, x, y, cx, cy, flags); });
}

// Windows created with WS_VISIBLE are shown inside CreateWindowEx without
// going through ShowWindow. They have not painted yet when it returns, so
// cloaking them right then hides them before anything is drawn.
static void OnCreatedVisible(HWND h) {
  const Settings s = GetSettings();
  if (!s.open || !IsWindowVisible(h) || IsIconic(h) || FindSlot(h)) return;
  if (!IsCandidate(h, s, true)) return;
  if (Slot* a = BeginOpen(h, kOpen, s)) CommitOpen(a);
}

// The animation thread is started (and warmed up) as soon as the process
// creates its first app-like window, which is normally well before it is
// shown. Processes that never create one never get the thread.
static void OnCreated(HWND h, DWORD style, DWORD exStyle) {
  if (style & WS_CHILD) return;
  if (style & WS_VISIBLE) {
    OnCreatedVisible(h);
    return;
  }
  if (g_animThread || (exStyle & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE))) return;
  if ((style & WS_CAPTION) == WS_CAPTION ||
      ((style & WS_THICKFRAME) && (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)))) {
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

using DestroyWindow_t = decltype(&DestroyWindow);
static DestroyWindow_t DestroyWindow_Original = DestroyWindow;

BOOL WINAPI DestroyWindow_Hook(HWND h) {
  if (!HooksActive()) return DestroyWindow_Original(h);
  const LONG style = GetWindowLongW(h, GWL_STYLE);
  if ((style & (WS_CHILD | WS_VISIBLE | WS_MINIMIZE)) != WS_VISIBLE) {
    return DestroyWindow_Original(h);
  }
  const Settings s = GetSettings();
  if (!s.close || GetWindowThreadProcessId(h, nullptr) != GetCurrentThreadId() ||
      !IsWindowVisible(h)) {
    return DestroyWindow_Original(h);
  }
  return Animated(h, kClose, s, [&] { return DestroyWindow_Original(h); });
}

// The minimize button and the taskbar both reach the window as WM_SYSCOMMAND,
// which DefWindowProc carries out without going through ShowWindow.
template <typename F>
static LRESULT OnSysCommand(HWND h, WPARAM wParam, F&& callOriginal) {
  const UINT cmd = (UINT)(wParam & 0xFFF0);
  if ((cmd != SC_MINIMIZE && cmd != SC_RESTORE) || !HooksActive()) return callOriginal();
  const Settings s = GetSettings();
  if (!s.minimizeRestore) return callOriginal();
  if (cmd == SC_MINIMIZE && s.close && IsWindowVisible(h) && !IsIconic(h)) {
    return Animated(h, kMinimize, s, callOriginal);
  }
  if (cmd == SC_RESTORE && s.open && IsIconic(h)) {
    return Animated(h, kRestore, s, callOriginal);
  }
  return callOriginal();
}

using DefWindowProcW_t = decltype(&DefWindowProcW);
static DefWindowProcW_t DefWindowProcW_Original = DefWindowProcW;

LRESULT WINAPI DefWindowProcW_Hook(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (msg != WM_SYSCOMMAND) return DefWindowProcW_Original(h, msg, wParam, lParam);
  return OnSysCommand(h, wParam,
                      [&] { return DefWindowProcW_Original(h, msg, wParam, lParam); });
}

using DefWindowProcA_t = decltype(&DefWindowProcA);
static DefWindowProcA_t DefWindowProcA_Original = DefWindowProcA;

LRESULT WINAPI DefWindowProcA_Hook(HWND h, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (msg != WM_SYSCOMMAND) return DefWindowProcA_Original(h, msg, wParam, lParam);
  return OnSysCommand(h, wParam,
                      [&] { return DefWindowProcA_Original(h, msg, wParam, lParam); });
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
HRESULT WINAPI DwmSetWindowAttribute_Hook(HWND h, DWORD attr, LPCVOID data, DWORD size) {
  if (attr == DWMWA_CLOAK && data && size >= sizeof(BOOL) && !t_bypass &&
      g_activeSlots.load(std::memory_order_relaxed) > 0) {
    if (Slot* a = FindSlot(h)) {
      const bool cloak = *(const BOOL*)data != FALSE;
      a->appCloak.store(cloak ? 1 : 0);
      if (!cloak) {
        a->appUncloaked.store(true);
        Wake();
      }
      return S_OK;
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
  g_pid = GetCurrentProcessId();
  GetModuleHandleExW(
      GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
      (LPCWSTR)&OverlayWndProc, (HMODULE*)&g_module);
  g_isWin11 = IsWindows11();
  g_shutdownInProgress = (RtlDllShutdownInProgress_t)GetProcAddress(
      GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");
  InitExeInfo();
  LoadSettings();

  WindhawkUtils::SetFunctionHook(ShowWindow, ShowWindow_Hook, &ShowWindow_Original);
  WindhawkUtils::SetFunctionHook(SetWindowPlacement, SetWindowPlacement_Hook,
                                 &SetWindowPlacement_Original);
  WindhawkUtils::SetFunctionHook(SetWindowPos, SetWindowPos_Hook, &SetWindowPos_Original);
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

void Wh_ModSettingsChanged() {
  LoadSettings();
}

void Wh_ModBeforeUninit() {
  g_unloading.store(true);
  if (g_wakeEvent) SetEvent(g_wakeEvent);
  if (g_vsyncRun) SetEvent(g_vsyncRun);
}

void Wh_ModUninit() {
  g_unloading.store(true);
  if (g_animThread) {
    if (g_wakeEvent) SetEvent(g_wakeEvent);
    WaitForSingleObject(g_animThread, INFINITE);
    CloseHandle(g_animThread);
    g_animThread = nullptr;
  }
  if (g_vsyncThread) {
    SetEvent(g_vsyncRun);
    WaitForSingleObject(g_vsyncThread, INFINITE);
    CloseHandle(g_vsyncThread);
    g_vsyncThread = nullptr;
  }
  // Anything claimed but never picked up by the thread: give the window back
  // and release any hook that is still waiting.
  for (Slot& a : g_slots) {
    if (a.state.load() != kFree) {
      if (IsOpenKind(a.kind)) {
        RestoreTargetCloak(&a);
        if (IsWindow(a.target)) SetTransitionsDisabled(a.target, false);
      } else {
        OpenGate(&a, kGateFailed);
      }
    }
  }
  if (g_overlayClassRegistered) {
    UnregisterClassW(kOverlayClass, g_module);
    g_overlayClassRegistered = false;
  }
  FreeIconCache();
}
