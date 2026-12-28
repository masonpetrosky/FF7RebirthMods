// SPDX-License-Identifier: MIT

#include "lamp_lift.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "lamps.hpp"

namespace ff7rt::lamps {
namespace {

// A lamp as a room has them: it shines all round, is no larger than a fixture and burns as a flame or a bulb does, warm
// to white. (What is blue in this game is Mako, a screen or a sign, and as strong as it was meant to be.)
bool Fixture(const Lamp& l, const LiftSettings& s) {
  constexpr float kSlack = 1.05f;
  return !(l.spot_cos > -2) && l.source_radius <= s.widest && l.inv_radius * s.far_enough > 1 && l.color[0] > 0 &&
         l.color[1] <= kSlack * l.color[0] && l.color[2] <= kSlack * l.color[1];
}

// Whether two of them are of one kind, whatever each one's flame does.
bool Kin(const Lamp& a, const Lamp& b, float within) {
  float d2 = 0;
  for (int i = 0; i < 3; ++i) d2 += (a.position[i] - b.position[i]) * (a.position[i] - b.position[i]);
  const auto near = [](float x, float y) { return std::fabs(x - y) <= 0.05f; };
  return d2 <= within * within && near(a.inv_radius / b.inv_radius, 1) &&
         near(a.color[1] / a.color[0], b.color[1] / b.color[0]) &&
         near(a.color[2] / a.color[0], b.color[2] / b.color[0]);
}

// What a lamp is given, one of a kind that has `together` cd round it, itself with them.
Lift LiftFor(const Lamp& l, float together, float white, const LiftSettings& s) {
  if (!(together > 0)) return {};
  const float own = 1 / l.inv_radius, fire = 1 + (s.fire - 1) * Fire(l);
  const float cut = std::clamp((s.far_enough - own) / std::max(s.far_enough - s.cut_short, 1.0f), 0.0f, 1.0f);
  const float times = 1 + (s.times * fire - 1) * cut * cut * (3 - 2 * cut);
  // What they have together with it:
  const float all = std::min({times * together, s.most * fire, s.a_nit * fire * white});
  if (!(all > together)) return {};
  const float cd = Candela(l) * all / together;
  const float reach = 100 * std::sqrt(cd / (3.14159265f * std::max(s.seen * white, 1e-6f)));
  return {all / together - 1, std::clamp(reach, own, std::max(own, s.reach))};
}

}  // namespace

float Candela(const Lamp& l) {
  return (0.2126f * l.color[0] + 0.7152f * l.color[1] + 0.0722f * l.color[2]) * 1e-4f;
}

float Fire(const Lamp& l) {
  // (Green over red: 0.25 for 1,800 K, 0.31 for 2,000, 0.39 the ship's lamps. Red alone is an alarm's.)
  const float red = std::max(l.color[0], 1e-20f), green = l.color[1] / red, blue = l.color[2] / red;
  const auto from_to = [](float x, float none, float all) { return std::clamp((x - none) / (all - none), 0.0f, 1.0f); };
  return from_to(green, 0.38f, 0.33f) * from_to(green, 0.05f, 0.1f) * from_to(blue, 0.04f, 0.01f) *
         from_to(1 / l.inv_radius, 60, 75) * from_to(l.source_radius, 2, 3);
}

void LiftsFor(const std::vector<Lamp>& lamps, float white, const LiftSettings& settings, std::vector<Lift>* lifts) {
  lifts->assign(lamps.size(), Lift{});
  if (!(settings.times > 1) || !(white > 0)) return;
  std::vector<uint32_t> order;
  for (uint32_t i = 0; i < lamps.size(); ++i)
    if (Fixture(lamps[i], settings)) order.push_back(i);
  // (Neighbours along x first.)
  std::sort(order.begin(), order.end(),
            [&](uint32_t a, uint32_t b) { return lamps[a].position[0] < lamps[b].position[0]; });
  std::vector<float> together(order.size());
  for (size_t i = 0; i < order.size(); ++i) together[i] = Candela(lamps[order[i]]);
  for (size_t i = 0; i < order.size(); ++i) {
    const Lamp& a = lamps[order[i]];
    for (size_t j = i + 1; j < order.size() && lamps[order[j]].position[0] - a.position[0] <= settings.alike; ++j) {
      const Lamp& b = lamps[order[j]];
      if (!Kin(a, b, settings.alike)) continue;
      together[i] += Candela(b);
      together[j] += Candela(a);
    }
  }
  for (size_t i = 0; i < order.size(); ++i) (*lifts)[order[i]] = LiftFor(lamps[order[i]], together[i], white, settings);
}

void GiveLift(const Lift& lift, const LiftSettings& settings, Lamp* lamp) {
  if (!(lift.times > 0) || lamp->spot_cos > -2) return;
  const float soft = settings.soft + (settings.fire_soft - settings.soft) * Fire(*lamp);
  lamp->direction[0] = lamp->inv_radius;
  lamp->direction[1] = soft * soft;
  lamp->direction[2] = 0;
  lamp->spot_scale = lift.times;
  lamp->inv_radius = std::min(lamp->inv_radius, 1 / lift.reach);
}

}  // namespace ff7rt::lamps
