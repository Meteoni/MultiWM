#pragma once

#include <windhawk_utils.h>
#include <windows.h>
#include <dwmapi.h>
#include <imm.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cwchar>

#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif
#ifndef DWM_CLOAKED_APP
#define DWM_CLOAKED_APP 0x1
#endif
#ifndef WS_EX_NOREDIRECTIONBITMAP
#define WS_EX_NOREDIRECTIONBITMAP 0x00200000L
#endif

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

struct Settings {
  bool open = true;
  bool close = true;
  bool minimizeRestore = true;
  bool hideAsClose = true;
  bool dialogs = false;
  int openMs = 420;
  int closeMs = 360;
  int maxWaitMs = 5000;
  int handoffMs = 120;
  int tileSize = 96;
  int iconSize = 64;
  int cornerRadius = 8;
  int bounce = 0;
  int background = 0;  // 0 auto, 1 light, 2 dark
};

static SRWLOCK g_settingsLock = SRWLOCK_INIT;
static Settings g_settings;
// Read by the hooks on every call, so it is kept outside the lock.
static std::atomic<bool> g_anyEnabled{true};

static int ClampInt(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static Settings GetSettings() {
  AcquireSRWLockShared(&g_settingsLock);
  Settings s = g_settings;
  ReleaseSRWLockShared(&g_settingsLock);
  return s;
}

static void LoadSettings() {
  Settings s;
  s.open = Wh_GetIntSetting(L"openAnimation") != 0;
  s.close = Wh_GetIntSetting(L"closeAnimation") != 0;
  s.minimizeRestore = Wh_GetIntSetting(L"minimizeRestore") != 0;
  s.hideAsClose = Wh_GetIntSetting(L"hideAsClose") != 0;
  s.dialogs = Wh_GetIntSetting(L"animateDialogs") != 0;
  s.openMs = ClampInt(Wh_GetIntSetting(L"openDuration"), 50, 3000);
  s.closeMs = ClampInt(Wh_GetIntSetting(L"closeDuration"), 50, 3000);
  s.maxWaitMs = ClampInt(Wh_GetIntSetting(L"maxWait"), 0, 30000);
  s.handoffMs = ClampInt(Wh_GetIntSetting(L"revealFade"), 0, 1000);
  s.tileSize = ClampInt(Wh_GetIntSetting(L"tileSize"), 24, 400);
  s.iconSize = ClampInt(Wh_GetIntSetting(L"iconSize"), 0, 256);
  s.cornerRadius = ClampInt(Wh_GetIntSetting(L"cornerRadius"), 0, 64);
  s.bounce = ClampInt(Wh_GetIntSetting(L"bounce"), 0, 100);
  PCWSTR bg = Wh_GetStringSetting(L"background");
  s.background = wcscmp(bg, L"light") == 0 ? 1 : (wcscmp(bg, L"dark") == 0 ? 2 : 0);
  Wh_FreeStringSetting(bg);

  AcquireSRWLockExclusive(&g_settingsLock);
  g_settings = s;
  ReleaseSRWLockExclusive(&g_settingsLock);
  g_anyEnabled.store(s.open || s.close, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Globals shared by the hooks and the animation thread
// ---------------------------------------------------------------------------

static HINSTANCE g_module = nullptr;
static std::atomic<bool> g_unloading{false};
static bool g_isWin11 = true;

// Set on the animation thread for its whole life, and around the original
// calls made from a hook, so that nested calls pass straight through.
static thread_local bool t_bypass = false;

using DwmSetWindowAttribute_t = decltype(&DwmSetWindowAttribute);
static DwmSetWindowAttribute_t g_origDwmSetWindowAttribute = DwmSetWindowAttribute;

// The mod's own DWM calls always go to the original, never through its hook.
static bool SetCloak(HWND hwnd, bool cloak) {
  BOOL v = cloak ? TRUE : FALSE;
  return SUCCEEDED(g_origDwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &v, sizeof(v)));
}

static void SetTransitionsDisabled(HWND hwnd, bool disabled) {
  BOOL v = disabled ? TRUE : FALSE;
  g_origDwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &v, sizeof(v));
}

// Tells window managers that the cloak on an opening or restoring window is
// only this animation's, so they lay the window out as shown rather than
// waiting for it to appear: MultiWM tiles it at once, and the animation, which
// follows the window's frame, ends in its tile. The value is the tick count
// when the mark was set, never 0; MultiWM ignores a mark older than 10 seconds.
static const wchar_t kAnimationCloakProperty[] = L"MultiWM.AnimationCloak";

static void MarkAnimationCloak(HWND hwnd) {
  const DWORD now = GetTickCount();
  SetPropW(hwnd, kAnimationCloakProperty, (HANDLE)(ULONG_PTR)(now ? now : 1));
}

static void ClearAnimationCloak(HWND hwnd) {
  RemovePropW(hwnd, kAnimationCloakProperty);
}

static DWORD GetCloakedFlags(HWND hwnd) {
  DWORD v = 0;
  if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &v, sizeof(v)))) return 0;
  return v;
}

// ---------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------

static long long g_qpcFreq = 1;

static long long QpcNow() {
  LARGE_INTEGER li;
  QueryPerformanceCounter(&li);
  return li.QuadPart;
}

static double QpcToMs(long long ticks) {
  return (double)ticks * 1000.0 / (double)g_qpcFreq;
}

static long long MsToQpc(double ms) {
  return (long long)(ms * (double)g_qpcFreq / 1000.0);
}
