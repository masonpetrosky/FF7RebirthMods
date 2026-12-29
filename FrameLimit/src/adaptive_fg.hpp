// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <cmath>

namespace framelimit {

// Leave 10% for pacing variation (216 on 240 Hz). A 226 FPS ceiling still crossed 240 over 100 ms at 6x.
constexpr int AdaptiveCeiling(int hz, int limit) {
  if (hz <= 3) return 0;
  const int safe = hz - std::max(3, (hz + 5) / 10);
  return limit > 0 ? std::min(safe, limit) : safe;
}

struct Prediction {
  double rendered, displayed, score;
};

// First-order estimates from the 4K flight. The first interpolation costs more than another one.
// Use the output size, not the resolution DLSS renders at.
inline double GenerationMs(int multiplier, double scale) {
  return multiplier <= 1 ? 0.0 : (2.14 + 1.20 * (multiplier - 2)) * scale;
}

inline Prediction Predict(double base_ms, double scale, int multiplier, int ceiling, int weight) {
  const double rendered =
      std::min(1000.0 / (base_ms + GenerationMs(multiplier, scale)), static_cast<double>(ceiling) / multiplier);
  const double displayed = rendered * multiplier;
  return {rendered, displayed, rendered + (displayed - rendered) * (weight * .01)};
}

struct AdaptiveFg {
  int multiplier = 1;
  int pending = 0, votes = 0;
  double base_ms = 0, learned_scale = 0;
  bool settling = true;

  void CancelVote() { pending = votes = 0; }

  // One observation per quarter second. Skip the window straddling a change. Menus, fades
  // and cuts can temporarily suppress FG, so don't learn costs from a mismatched ratio.
  void Sample(double shown, double rendered, double busy_ms, double scale, int maximum, int ceiling, int weight,
              double ai_ms = 0) {
    maximum = std::clamp(maximum, 1, 6);
    if (multiplier > maximum) {
      multiplier = maximum;
      settling = true;
    }
    if (settling || rendered < 1 || shown < 1 || ceiling <= 0 ||
        std::abs(shown / rendered - multiplier) > .4 * std::sqrt(multiplier)) {
      settling = false;
      CancelVote();
      return;
    }
    // Count presents rather than rounded game frames for higher precision at 4x and above.
    double measured_ms = 1000.0 * multiplier / shown;
    // Calibrate against the driver's interpolation time where available. AI time and
    // the change in frame interval aren't identical, since GPU work can overlap.
    const bool timing = multiplier > 1 && ai_ms > 0 && ai_ms < busy_ms && ai_ms < measured_ms;
    if (timing) {
      const double relative = std::clamp(ai_ms / (2.30 + 1.20 * (multiplier - 2)), .2, 4.);
      learned_scale = learned_scale == 0 ? relative : learned_scale + .15 * (relative - learned_scale);
    }
    if (learned_scale > 0) scale = learned_scale;
    // GPU busy excludes the small submission gap visible even at full load. Include it
    // when removing the limiter's idle time, so hitting the cap doesn't look like a cut.
    if (multiplier > 1 && shown >= .95 * ceiling && busy_ms > 0) measured_ms = std::min(measured_ms, busy_ms + .4);
    const double observed = std::max(1.0, measured_ms - (timing ? ai_ms : GenerationMs(multiplier, scale)));
    base_ms = base_ms == 0 ? observed : base_ms + .65 * (observed - base_ms);
    int best = 1;
    auto predict = [&](int m) { return Predict(base_ms, scale, m, ceiling, weight); };
    double best_score = predict(best).score;
    // Without GPU timings a capped interval gives no upper bound on the game's actual
    // speed. Keep the prediction clear of the cap so we can still see a recovery.
    for (int m = 2; m <= maximum; ++m) {
      const auto candidate = predict(m);
      if (busy_ms <= 0 && candidate.displayed >= .95 * ceiling) continue;
      if (candidate.score > best_score) {
        best = m;
        best_score = candidate.score;
      }
    }
    // Keep the current ratio on small differences. Insist on consecutive wins to avoid
    // switching on a single spike. At the slider endpoints allow an exact preference.
    const auto current = predict(multiplier);
    const bool blind = busy_ms <= 0 && multiplier > 1 && current.displayed >= .95 * ceiling;
    const double advantage = blind ? 0. : best_score / current.score - 1;
    if (best == multiplier || (!blind && weight > 0 && weight < 100 && advantage < .005)) {
      CancelVote();
      return;
    }
    if (pending != best) {
      pending = best;
      votes = 0;
    }
    if (++votes >= (advantage < .025 ? 4 : 2)) {
      multiplier = best;
      CancelVote();
      settling = true;
    }
  }
};

}  // namespace framelimit
