// Hooks on the ways an app's own thread makes a top-level window visible.
// Part of the MultiWM Companion mod; see the include order in src/companion/multiwm-companion.cpp.
//
// The window guard (window_guard.h) places windows whoever shows them, so these
// only make sure it is on in time, place a plain show a little earlier, and hold a
// window whose app put its own procedure in front of the guard. The
// win32u entry points are hooked because user32 and the dialog manager call them
// directly, so hooking ShowWindow alone misses most dialogs.

namespace Companion {

using NtUserShowWindow_t = BOOL(WINAPI*)(HWND, int);
static NtUserShowWindow_t g_unhookedShowWindow = nullptr;
static NtUserShowWindow_t g_unhookedShowWindowAsync = nullptr;
static decltype(&DeferWindowPos) g_unhookedDeferWindowPos = nullptr;
static decltype(&SetWindowPlacement) g_unhookedSetWindowPlacement = nullptr;
static decltype(&CreateWindowExW) g_unhookedCreateWindowExW = nullptr;
static decltype(&CreateWindowExA) g_unhookedCreateWindowExA = nullptr;

// Show commands that bring up a restored window. Maximized and minimized shows
// are suspended by MultiWM rather than tiled, so they are left alone.
static int ResolveShowCommand(int command) {
  if (command == SW_SHOWDEFAULT) {
    STARTUPINFOW startup{sizeof(startup)};
    GetStartupInfoW(&startup);
    command = (startup.dwFlags & STARTF_USESHOWWINDOW) ? startup.wShowWindow : SW_SHOWNORMAL;
  }
  return command;
}

static bool IsRestoredShowCommand(int command) {
  command = ResolveShowCommand(command);
  return command == SW_SHOWNORMAL || command == SW_SHOW || command == SW_SHOWNA ||
         command == SW_SHOWNOACTIVATE || command == SW_RESTORE;
}

// Before a call that may show or restore `hwnd`: puts the guard on if it lacks one.
// Not as the window is created: an app may install its own procedure after that,
// and the guard has to be in front of it (window_guard.h).
static void AttachBeforeShow(HWND hwnd) {
  if (!hwnd || (IsWindowVisible(hwnd) && !IsIconic(hwnd) && !IsZoomed(hwnd))) return;
  AttachWindowGuard(hwnd);
}

// ShowWindow and ShowWindowAsync: a hidden window being shown restored is placed
// while still hidden, so it has drawn at its new size by the time it appears.
// The guard does the rest, and doesn't decide this show again. `show` is the
// original entry point, read at call time because Windhawk fills it in after the
// hooks are applied. `path` names the call in logs.
static BOOL ShowWithHint(NtUserShowWindow_t show, HWND hwnd, int command, const char* path) {
  if (command != SW_HIDE) AttachBeforeShow(hwnd);
  if (!hwnd || !IsRestoredShowCommand(command) || IsWindowVisible(hwnd) || IsIconic(hwnd) || IsZoomed(hwnd)) {
    return show(hwnd, command);
  }
  PlaceAtPredictedFrame(hwnd, path);
  const HWND outer = std::exchange(g_preparedShow, hwnd);
  const BOOL result = show(hwnd, command);
  g_preparedShow = outer;
  return result;
}

static BOOL WINAPI ShowWindowHook(HWND hwnd, int command) {
  return ShowWithHint(g_unhookedShowWindow, hwnd, command, "ShowWindow");
}

static BOOL WINAPI ShowWindowAsyncHook(HWND hwnd, int command) {
  return ShowWithHint(g_unhookedShowWindowAsync, hwnd, command, "ShowWindowAsync");
}

static BOOL WINAPI SetWindowPosHook(HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
  if (flags & SWP_SHOWWINDOW) AttachBeforeShow(hwnd);
  WINDOWPOS position{hwnd, after, x, y, cx, cy, flags};
  SteerOwnMove(position);
  return g_unhookedSetWindowPos(hwnd, after, position.x, position.y, position.cx, position.cy, position.flags);
}

static HDWP WINAPI DeferWindowPosHook(
    HDWP batch, HWND hwnd, HWND after, int x, int y, int cx, int cy, UINT flags) {
  if (flags & SWP_SHOWWINDOW) AttachBeforeShow(hwnd);
  return g_unhookedDeferWindowPos(batch, hwnd, after, x, y, cx, cy, flags);
}

// Programs that restore a saved position (7-Zip's file manager, for one) show
// their window this way, with no show call to hook.
static BOOL WINAPI SetWindowPlacementHook(HWND hwnd, const WINDOWPLACEMENT* placement) {
  AttachBeforeShow(hwnd);
  return g_unhookedSetWindowPlacement(hwnd, placement);
}

// A window created hidden is guarded as it is first shown, whoever shows it.
// Visible creation can show inside the kernel. Adjust as soon as creation
// returns; apps that paint during creation may already have exposed a frame.
// `className` is the creation's class argument when it is a Unicode string: a
// desktop switcher (kDesktopSwitcherClasses) named there is passed over without
// reading the window. An atom, or the ANSI path, leaves it to RejectStructurally.
static void FollowCreation(HWND hwnd, DWORD style, HWND parent, LPCWSTR className = nullptr) {
  if (!hwnd || (style & WS_CHILD) || parent == HWND_MESSAGE) return;
  if (className && !IS_INTRESOURCE(className) && IsDesktopSwitcherClass(className)) return;
  if (!(style & WS_VISIBLE)) {
    // The app may have shown it while it was created, which guarded it.
    if ((style & WS_THICKFRAME) && !IsWindowVisible(hwnd) && !FindGuardedWindow(hwnd)) WaitForFirstShow(hwnd);
    return;
  }
  if (style & WS_THICKFRAME) AttachWindowGuard(hwnd);
  PlaceAtPredictedFrame(hwnd, "CreateWindowEx");
}

static HWND WINAPI CreateWindowExWHook(DWORD exStyle, LPCWSTR className, LPCWSTR windowName, DWORD style, int x,
                                       int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                       LPVOID param) {
  const HWND hwnd = g_unhookedCreateWindowExW(exStyle, className, windowName, style, x, y, width, height, parent,
                                              menu, instance, param);
  FollowCreation(hwnd, style, parent, className);
  return hwnd;
}

static HWND WINAPI CreateWindowExAHook(DWORD exStyle, LPCSTR className, LPCSTR windowName, DWORD style, int x,
                                       int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance,
                                       LPVOID param) {
  const HWND hwnd = g_unhookedCreateWindowExA(exStyle, className, windowName, style, x, y, width, height, parent,
                                              menu, instance, param);
  FollowCreation(hwnd, style, parent);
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
  }
  ok &= WindhawkUtils::SetFunctionHook(DeferWindowPos, DeferWindowPosHook, &g_unhookedDeferWindowPos);
  ok &= WindhawkUtils::SetFunctionHook(SetWindowPlacement, SetWindowPlacementHook, &g_unhookedSetWindowPlacement);
  ok &= WindhawkUtils::SetFunctionHook(CreateWindowExW, CreateWindowExWHook, &g_unhookedCreateWindowExW);
  ok &= WindhawkUtils::SetFunctionHook(CreateWindowExA, CreateWindowExAHook, &g_unhookedCreateWindowExA);
  return ok;
}

}  // namespace Companion
