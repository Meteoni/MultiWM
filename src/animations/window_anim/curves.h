#pragma once

#include "common.h"

// Motion curves, as Hyprland and niri define them: easing curves over a fixed
// duration, and Hyprland's spring, which has no duration of its own.

static double Clamp01(double v) {
  return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static double Lerp(double a, double b, double e) {
  return a + (b - a) * e;
}

struct Bezier {
  double x1, y1, x2, y2;

  static double Axis(double t, double p1, double p2) {
    const double mt = 1.0 - t;
    return 3.0 * mt * mt * t * p1 + 3.0 * mt * t * t * p2 + t * t * t;
  }

  // The eased value at time x: solves the curve's x(t) = x, then returns y(t).
  double operator()(double x) const {
    if (x <= 0.0) return 0.0;
    if (x >= 1.0) return 1.0;
    double t = x;
    for (int i = 0; i < 8; i++) {
      const double err = Axis(t, x1, x2) - x;
      if (std::fabs(err) < 1e-6) break;
      const double mt = 1.0 - t;
      const double slope = 3.0 * mt * mt * x1 + 6.0 * mt * t * (x2 - x1) + 3.0 * t * t * (1.0 - x2);
      if (std::fabs(slope) < 1e-6) break;
      t = Clamp01(t - err / slope);
    }
    // Newton can stall on flat stretches; bisection finishes the job.
    double lo = 0.0, hi = 1.0;
    for (int i = 0; i < 20 && std::fabs(Axis(t, x1, x2) - x) > 1e-5; i++) {
      if (Axis(t, x1, x2) < x) lo = t; else hi = t;
      t = (lo + hi) / 2.0;
    }
    return Axis(t, y1, y2);
  }
};

// Order matches the curve options in the settings. kNiriSpring is niri's
// window-movement spring.
enum Curve { kSpring, kEaseOutQuint, kEaseOutExpo, kEaseOutCubic, kEaseOutQuad, kAlmostLinear, kLinear, kNiriSpring };
static const wchar_t* const kCurveNames[] = {
    L"spring", L"easeOutQuint", L"easeOutExpo", L"easeOutCubic", L"easeOutQuad", L"almostLinear", L"linear",
    L"niriSpring",
};
static_assert(sizeof(kCurveNames) / sizeof(kCurveNames[0]) == kNiriSpring + 1, "every curve has a name");

static int CurveIndex(PCWSTR name, int fallback) {
  for (int i = 0; i <= kNiriSpring; i++) {
    if (wcscmp(name, kCurveNames[i]) == 0) return i;
  }
  return fallback;
}

// Hyprland's curves are beziers; niri's are the functions themselves.
static const Bezier kQuintBezier = {0.23, 1.0, 0.32, 1.0};         // Hyprland's easeOutQuint
static const Bezier kAlmostLinearBezier = {0.5, 0.5, 0.75, 1.0};   // Hyprland's fades

static double Ease(int curve, double x) {
  x = Clamp01(x);
  const double u = 1.0 - x;
  switch (curve) {
    case kEaseOutQuint: return kQuintBezier(x);
    case kEaseOutExpo: return x >= 1.0 ? 1.0 : 1.0 - std::pow(2.0, -10.0 * x);
    case kEaseOutCubic: return 1.0 - u * u * u;
    case kEaseOutQuad: return 1.0 - u * u;
    case kAlmostLinear: return kAlmostLinearBezier(x);
  }
  return x;
}

static bool IsSpring(int curve) {
  return curve == kSpring || curve == kNiriSpring;
}

// Hyprland's default spring ("easy"), and niri's window-movement spring
// (critically damped, stiffness 800), both unit mass. Advanced exactly as
// hyprutils does (advanceSpring): value runs from 0 towards 1, velocity in
// units per second.
static void AdvanceSpring(int curve, double* value, double* velocity, double dtS) {
  if (dtS <= 0.0) return;
  const double x = *value - 1.0;
  const double v = *velocity;
  const double stiffness = curve == kNiriSpring ? 800.0 : 238.1191;
  const double damping = curve == kNiriSpring ? 2.0 * std::sqrt(800.0) : 24.21279333;
  const double w0 = std::sqrt(stiffness);
  const double g = damping / 2.0;
  if (g < w0) {
    const double wd = std::sqrt(w0 * w0 - g * g);
    const double e = std::exp(-g * dtS);
    const double s = std::sin(wd * dtS);
    const double c = std::cos(wd * dtS);
    *value = 1.0 + e * (x * c + (v + g * x) / wd * s);
    *velocity = e * (v * c - (g * v + w0 * w0 * x) / wd * s);
    return;
  }
  if (std::fabs(g - w0) <= (w0 > 1.0 ? w0 : 1.0) * 0.0001) {
    const double e = std::exp(-g * dtS);
    const double b = v + g * x;
    *value = 1.0 + e * (x + b * dtS);
    *velocity = e * (v - g * b * dtS);
    return;
  }
  const double root = std::sqrt(g * g - w0 * w0);
  const double r1 = -g + root;
  const double r2 = -g - root;
  const double a = (v - r2 * x) / (r1 - r2);
  const double b = x - a;
  const double e1 = std::exp(r1 * dtS);
  const double e2 = std::exp(r2 * dtS);
  *value = 1.0 + a * e1 + b * e2;
  *velocity = a * r1 * e1 + b * r2 * e2;
}

// How long the spring takes from rest to within a fraction of a pixel of a
// typical window's end, for what needs a duration: hold budgets and a late
// start's catch-up.
static int SpringSettleMs(int curve) {
  double value = 0.0, velocity = 0.0;
  for (int ms = 1; ms < 3000; ms++) {
    AdvanceSpring(curve, &value, &velocity, 0.001);
    if (std::fabs(1.0 - value) <= 0.002 && std::fabs(velocity) <= 0.2) return ms;
  }
  return 3000;
}
