#pragma once

#include <windhawk_utils.h>
#include <windows.h>
#include <dwmapi.h>
#include <imm.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <utility>
#include <vector>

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

// One direction of the animation: the window grows from (or shrinks to)
// `scale` of its size around its centre while it fades in (or out).
struct Motion {
  double scale = 0.87;
  int curve = 0;    // see Curve
  int ms = 410;     // a curve's duration; for the spring, its settling time
  int fadeMs = 0;   // the fade's own duration; 0 fades with the motion (niri)
};

struct Settings {
  bool open = true;
  bool close = true;
  bool minimizeRestore = true;
  bool viaTaskbar = false;  // minimize into the taskbar and restore out of it
  bool hideAsClose = true;
  bool dialogs = false;
  bool moves = true;  // moves and resizes made from another process
  Motion in;   // open and restore
  Motion out;  // close, hide and minimize
  Motion move; // scale and fade unused
  int maxWaitMs = 5000;
  int cornerRadius = 8;
};

// How long a closing window's image takes to fade away completely.
static int FadeOutMs(const Settings& s) {
  return s.out.fadeMs > 0 ? s.out.fadeMs : s.out.ms;
}

static SRWLOCK g_settingsLock = SRWLOCK_INIT;
static Settings g_settings;
// Read by the hooks on every call, so it is kept outside the lock.
static std::atomic<bool> g_anyEnabled{true};

static int ClampInt(int v, int lo, int hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

// Animation effects can be turned off in Windows' accessibility settings. A
// remote session would have to send every frame.
static bool WindowsWantsAnimations() {
  BOOL effects = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &effects, 0);
  return effects && !GetSystemMetrics(SM_REMOTESESSION);
}

static Settings GetSettings() {
  AcquireSRWLockShared(&g_settingsLock);
  Settings s = g_settings;
  ReleaseSRWLockShared(&g_settingsLock);
  if (!WindowsWantsAnimations()) s.open = s.close = s.moves = false;
  return s;
}

// ---------------------------------------------------------------------------
// Globals shared by the hooks and the animation thread
// ---------------------------------------------------------------------------

static HINSTANCE g_module = nullptr;
static std::atomic<bool> g_unloading{false};

// Set on the animation thread for its whole life, and around the calls a hook
// makes itself, so that those pass straight through.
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

// Tells window managers that the cloak on an opening, restoring or moving
// window is only this animation's, so they lay the window out as shown rather than
// waiting for it to appear (AnimationProtocol::kCloakProperty).
static void MarkAnimationCloak(HWND hwnd) {
  const DWORD now = GetTickCount();
  SetPropW(hwnd, AnimationProtocol::kCloakProperty, (HANDLE)(ULONG_PTR)(now ? now : 1));
}

static void ClearAnimationCloak(HWND hwnd) {
  RemovePropW(hwnd, AnimationProtocol::kCloakProperty);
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
