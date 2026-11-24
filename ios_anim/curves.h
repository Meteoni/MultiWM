#pragma once

#include "common.h"

// Motion curves. iOS drives app launch and dismissal with damped springs, not
// with fixed bezier timing: the motion starts at rest, moves most of the way in
// the first third, and settles softly.

static double Clamp01(double v) {
  return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

static double SmoothStep(double t) {
  t = Clamp01(t);
  return t * t * (3.0 - 2.0 * t);
}

static double Lerp(double a, double b, double e) {
  return a + (b - a) * e;
}

// Raw step response of a damped spring released at rest, with the stiffness
// chosen so that it is within 0.2% of its target at t = 1.
static double SpringRaw(double t, double zeta) {
  if (zeta >= 0.999) {
    const double w = 8.4;
    const double wt = w * t;
    return 1.0 - std::exp(-wt) * (1.0 + wt);
  }
  const double root = std::sqrt(1.0 - zeta * zeta);
  const double w = (6.2146 - std::log(root)) / zeta;
  const double wd = w * root;
  return 1.0 - std::exp(-zeta * w * t) *
                   (std::cos(wd * t) + (zeta * w / wd) * std::sin(wd * t));
}

// A spring curve over a fixed duration: 0 at t = 0 and exactly 1 at t = 1, so
// the last frame lands on the window's real rectangle without a jump.
struct Spring {
  double zeta = 1.0;
  double norm = 1.0;

  void Init(int bouncePercent) {
    zeta = 1.0 - 0.55 * (double)bouncePercent / 100.0;
    norm = SpringRaw(1.0, zeta);
    if (norm < 0.5) norm = 1.0;
  }

  double operator()(double t) const {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    return SpringRaw(t, zeta) / norm;
  }
};
