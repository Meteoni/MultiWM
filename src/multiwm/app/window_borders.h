// Window border colors: the focused window's, pinned windows' (shown on every
// desktop), and the rest's, on every window that has a border, in colors the
// user chooses or MultiWM derives from Windows' accent color. Windows draws the
// border (DWMWA_BORDER_COLOR), so a color moves and closes with its window and
// is never left behind on screen. MultiWM sets it on other apps' windows from
// its own process, as komorebi and GlazeWM do. A call Windows refuses (likely
// an elevated window, unless MultiWM runs with UIAccess) is ignored; the next
// change tries again. WM thread only.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace WindowBorders {

// Windows' accent color (Settings > Personalization > Colors), or Windows'
// default blue when it can't be read.
static COLORREF ReadAccentColor() {
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                   L"AccentColorMenu", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) {
    return RGB(0x00, 0x78, 0xD4);
  }
  return value & 0x00FFFFFF;  // Stored as 0xAABBGGRR; a COLORREF is 0x00BBGGRR.
}

// The border of windows that are neither focused nor pinned: Windows' inactive
// accent color when one is set (AccentColorInactive, which has no Settings
// page), else black, as the accent-border mod does.
static COLORREF ReadInactiveColor() {
  DWORD value = 0;
  DWORD size = sizeof(value);
  if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColorInactive",
                   RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) {
    return RGB(0x00, 0x00, 0x00);
  }
  return value & 0x00FFFFFF;
}

// A color in Oklab, where equal steps look equally far apart.
struct Oklab {
  double l, a, b;
};

static Oklab ToOklab(COLORREF color) {
  auto linear = [](BYTE channel) {
    const double c = channel / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  const double r = linear(GetRValue(color)), g = linear(GetGValue(color)), b = linear(GetBValue(color));
  const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
          1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
          0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

// `color`'s linear sRGB channels, each outside 0-1 when sRGB can't show it.
static std::array<double, 3> ToLinearRgb(const Oklab& color) {
  const double l0 = color.l + 0.3963377774 * color.a + 0.2158037573 * color.b;
  const double m0 = color.l - 0.1055613458 * color.a - 0.0638541728 * color.b;
  const double s0 = color.l - 0.0894841775 * color.a - 1.2914855480 * color.b;
  const double l = l0 * l0 * l0, m = m0 * m0 * m0, s = s0 * s0 * s0;
  return {4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
          -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
          -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s};
}

// True for a dark yellow-green, a color people widely dislike, by Material
// Design's rule (DislikeAnalyzer): hue 90-111 and chroma over 16 in its HCT
// space, tone (CIELAB L*) under 65. In Oklab the hues are 85-115 degrees,
// which hold Material's own test colors for the rule (and the mustard a red
// accent turns to) but not its skin tones; chroma 0.04 stands for its 16. A
// tone is 116 * lightness - 16, exact for greys and within a fraction of a
// point for these colors.
static bool IsDislikedColor(double lightness, double chroma, double hueDegrees) {
  return hueDegrees >= 85 && hueDegrees <= 115 && chroma > 0.04 && lightness < 81.0 / 116;
}

// The pinned windows' color when the user chose none: `focused` with its hue
// turned 60 degrees, keeping its lightness and chroma. Material Design derives
// its second accent (tertiary) from one seed color this way, so the two look
// related yet differ. Turned in Oklab, which keeps lightness as people see it
// (an HSL turn makes yellow far brighter than blue). As in Material, a dark
// yellow-green is lightened to tone 70 (IsDislikedColor). A grey has no hue to
// turn, so amber stands in, at a lightness it can show. The chroma is lowered
// until sRGB can show the color.
static COLORREF DerivePinnedColor(COLORREF focused) {
  constexpr double kPi = 3.14159265358979323846;
  constexpr double kGreyChroma = 0.03;  // Below this, a color reads as grey.
  constexpr double kTurn = 60.0 * kPi / 180.0;
  constexpr double kAmberHue = 70.0 * kPi / 180.0;
  constexpr double kAmberChroma = 0.13;
  const Oklab lab = ToOklab(focused);
  const double chroma = std::hypot(lab.a, lab.b);
  const bool grey = chroma < kGreyChroma;
  double lightness = grey ? std::clamp(lab.l, 0.55, 0.8) : lab.l;
  const double hue = grey ? kAmberHue : std::atan2(lab.b, lab.a) + kTurn;
  double fits = grey ? kAmberChroma : chroma;
  const double hueDegrees = std::fmod(hue * 180 / kPi + 360, 360);
  if (IsDislikedColor(lightness, fits, hueDegrees)) lightness = 86.0 / 116;
  auto at = [&](double c) { return Oklab{lightness, c * std::cos(hue), c * std::sin(hue)}; };
  auto shown = [&](double c) {
    return std::ranges::all_of(ToLinearRgb(at(c)), [](double v) { return v >= -1e-9 && v <= 1 + 1e-9; });
  };
  if (!shown(fits)) {
    double low = 0, high = fits;
    for (int i = 0; i < 24; ++i) {
      const double middle = (low + high) / 2;
      (shown(middle) ? low : high) = middle;
    }
    fits = low;
  }
  auto channel = [](double linear) {
    linear = std::clamp(linear, 0.0, 1.0);
    const double c = linear <= 0.0031308 ? 12.92 * linear : 1.055 * std::pow(linear, 1 / 2.4) - 0.055;
    return static_cast<BYTE>(std::lround(std::clamp(c, 0.0, 1.0) * 255));
  };
  const std::array<double, 3> rgb = ToLinearRgb(at(fits));
  return RGB(channel(rgb[0]), channel(rgb[1]), channel(rgb[2]));
}

// The color a window's border gets: the pinned color on a pinned window,
// focused or not, so a pin stays recognizable; the focused color on the
// focused window; else the unfocused color.
static COLORREF ChooseColor(bool pinned, bool focused, COLORREF focusedColor, COLORREF pinnedColor,
                            COLORREF unfocusedColor) {
  if (pinned) return pinnedColor;
  if (focused) return focusedColor;
  return unfocusedColor;
}

// True for a top-level window whose border MultiWM colors: one with a caption,
// a sizing frame, or no popup style, as the accent-border mod picks them with
// "Target special windows" on. Tool windows count (Flow Launcher's is one), and
// so do hidden ones, which then have their color when they show.
static bool HasColorableBorder(HWND hwnd) {
  const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
  if (style & WS_CHILD) return false;
  return (style & WS_CAPTION) == WS_CAPTION || (style & WS_THICKFRAME) || !(style & WS_POPUP);
}

// Asked of visible windows only: each ask is a call into Explorer, and a
// hidden window is recolored when it shows (RefreshAfterSettledPass).
static bool IsPinned(HWND hwnd) {
  if (!IsWindowVisible(hwnd)) return false;
  GUID desktop{};
  return Platform::VirtualDesktop::GetWindowDesktopIdSafe(hwnd, &desktop) &&
         Platform::VirtualDesktop::IsPinnedDesktopId(desktop);
}

static bool SetBorderColor(HWND hwnd, COLORREF color) {
  return SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &color, sizeof(color)));
}

// Gives `hwnd` the border it should have now. Written even when it should have
// it already, so a color an app or another mod wrote over is put right. A
// window MultiWM colored that no longer should be (colors off, or its style
// changed) gets Windows' border back.
static void Refresh(HWND hwnd) {
  if (!hwnd) return;
  std::unordered_set<HWND>& colored = g_wm.borders.colored;
  if (g_settings.borderColorsEnabled && IsWindow(hwnd) && HasColorableBorder(hwnd)) {
    const COLORREF color = ChooseColor(IsPinned(hwnd), hwnd == g_wm.borders.focused, g_wm.borders.focusedColor,
                                       g_wm.borders.pinnedColor, g_wm.borders.unfocusedColor);
    if (SetBorderColor(hwnd, color)) colored.insert(hwnd);
  } else if (colored.contains(hwnd)) {
    SetBorderColor(hwnd, DWMWA_COLOR_DEFAULT);
    colored.erase(hwnd);
  }
}

// Recolors every window: at startup and after a settings change (which may
// have turned colors off, giving the windows MultiWM colored Windows' border
// back), when the accent color changes, and after a pin may have changed.
static void RefreshAll() {
  g_wm.borders.pinsChanged = false;
  g_wm.borders.focused = GetForegroundWindow();
  g_wm.borders.focusedColor = g_settings.focusedBorderColor.value_or(ReadAccentColor());
  g_wm.borders.pinnedColor = g_settings.pinnedBorderColor.value_or(DerivePinnedColor(g_wm.borders.focusedColor));
  g_wm.borders.unfocusedColor = ReadInactiveColor();
  std::unordered_set<HWND> windows(g_wm.borders.colored.begin(), g_wm.borders.colored.end());
  if (g_settings.borderColorsEnabled) {
    EnumWindows(
        [](HWND hwnd, LPARAM parameter) WINAPI -> BOOL {
          reinterpret_cast<std::unordered_set<HWND>*>(parameter)->insert(hwnd);
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&windows));
  }
  for (HWND hwnd : windows) Refresh(hwnd);
}

// --- Writing again once the app has handled its focus change -----------------
//
// Each window gets a WM_NULL through SendMessageCallback (as
// Placement::WatchForAnswer does). The answers cover work the app does while
// handling its activation messages, however long that takes. Posted work
// (Electron's border write, for example) can run after both asks. The last
// answer schedules a final write on a shared 50 ms timer, as in GlazeWM.
// The companion, when installed, blocks apps' own writes while colors are on.
// Refresh uses current focus, so late answers are harmless. The callback can
// run inside any message retrieval, so it only posts WM_APP_BORDER_ANSWERED;
// Refresh, which asks Explorer about pins, runs from the WM thread's own loop.

// How many times, after a focus change, a window is asked to answer and its
// color is written again.
constexpr ULONG_PTR kAnswerRewrites = 2;
constexpr UINT kLateRewriteDelayMs = 50;

static VOID CALLBACK OnBorderAnswer(HWND hwnd, UINT, ULONG_PTR asksLeft, LRESULT) {
  PostThreadMessageW(GetCurrentThreadId(), WM_APP_BORDER_ANSWERED, asksLeft, reinterpret_cast<LPARAM>(hwnd));
}

// Asks `hwnd` to answer, `asks` times in turn; each answer writes its color again.
static void RewriteAfterAnswer(HWND hwnd, ULONG_PTR asks) {
  if (hwnd && asks) SendMessageCallbackW(hwnd, WM_NULL, 0, 0, OnBorderAnswer, asks - 1);
}

// WM_APP_BORDER_ANSWERED: writes the color and either asks again or queues the
// final rewrite. Answers received while the timer is armed share its wakeup.
static void RewriteAnswered(HWND hwnd, ULONG_PTR asksLeft) {
  Refresh(hwnd);
  if (asksLeft) {
    RewriteAfterAnswer(hwnd, asksLeft);
  } else if (IsWindow(hwnd)) {
    if (!g_wm.timers.borders) g_wm.timers.borders = SetTimer(nullptr, 0, kLateRewriteDelayMs, nullptr);
    if (g_wm.timers.borders) g_wm.borders.pendingRewrites.insert(hwnd);
  }
}

// The window in front: GetForegroundWindow in production. Tests choose it, as
// theirs is whatever window is in front on the machine running them.
static HWND (*g_foregroundWindow)() = [] { return GetForegroundWindow(); };

// The window that has focus, told that `hwnd` came to the front: the window in
// front now (a ghost's hung window for a ghost), or `hwnd` while Windows
// reports none, as it does for a moment during a switch. Nothing while
// MultiWM's own window is in front: those never take the focus color.
static std::optional<HWND> WindowInFront(HWND hwnd) {
  const HWND now = g_foregroundWindow();
  if (!now || now == hwnd) return hwnd;
  const HWND hung = Platform::Windows::HungWindowOfGhost(now);
  if (hung == hwnd) return hwnd;
  if (Platform::WindowEvents::IsOwnWindow(now)) return std::nullopt;
  return hung ? hung : now;
}

// Moves the focused color from the window that had focus to `hwnd`, and writes
// both again once each app has handled the change. A foreground event can come
// after a later change: Alt+Tab's switcher, closing, sends one after the
// window it switched to has come to the front, and none follows for that
// window (traced). So the window in front now is followed, not the event's.
static void FollowFocus(HWND hwnd) {
  if (!g_settings.borderColorsEnabled) return;
  const std::optional<HWND> inFront = WindowInFront(hwnd);
  if (!inFront) return;
  hwnd = *inFront;
  const HWND previous = std::exchange(g_wm.borders.focused, hwnd);
  if (previous != hwnd) {
    Refresh(previous);
    RewriteAfterAnswer(previous, kAnswerRewrites);
  }
  Refresh(hwnd);
  RewriteAfterAnswer(hwnd, kAnswerRewrites);
}

// The final rewrite. Also a safety net: a foreground event handled while
// Windows reported no window in front was taken as it came (WindowInFront),
// so focus moves now if another window turned out to be in front.
static void ProcessBorderRewriteTimer() {
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.borders);
  const auto pending = std::exchange(g_wm.borders.pendingRewrites, {});
  const HWND focused = g_wm.borders.focused;
  if (const std::optional<HWND> inFront = WindowInFront(focused); inFront && *inFront != focused) {
    FollowFocus(focused);
  }
  for (HWND hwnd : pending) Refresh(hwnd);
}

// After a settled pass: every window when a pin may have changed, else the
// windows the pass looked at, so one that opens pinned (a new window of a
// pinned app) gets its color.
static void RefreshAfterSettledPass(const std::vector<HWND>& dirtyWindows) {
  if (!g_settings.borderColorsEnabled) return;
  if (g_wm.borders.pinsChanged) {
    RefreshAll();
    return;
  }
  for (HWND hwnd : dirtyWindows) Refresh(hwnd);
}

// Gives every window MultiWM colored Windows' own border back. On unload,
// once the WM thread has stopped.
static void RestoreAll() {
  for (HWND hwnd : g_wm.borders.colored) SetBorderColor(hwnd, DWMWA_COLOR_DEFAULT);
  g_wm.borders.colored.clear();
}

}  // namespace WindowBorders
