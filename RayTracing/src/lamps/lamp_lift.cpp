// SPDX-License-Identifier: MIT

#include "lamps/lamp_lift.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "lamps/lamps.hpp"

namespace ff7rt::lamps {
namespace {

// Whether we found it in the picture: the game gives no light there (found_lamps.hpp).
bool Found(const Lamp& l) {
  return l.FoundKey() != 0;
}

// A lamp as a room has them: it shines all round, is no larger than a fixture and burns as a flame or a bulb does, warm
// to white. (What is blue in this game is Mako, a screen or a sign, and as strong as it was meant to be. A tube's white
// is a cool one, and only the picture tells of that.)
bool Fixture(const Lamp& l, const LiftSettings& s) {
  const float slack = Found(l) ? 1.15f : 1.05f;
  return !(l.spot_cos > -2) && l.source_radius <= s.widest && l.inv_radius * s.far_enough > 1 && l.color[0] > 0 &&
         l.color[1] <= slack * l.color[0] && l.color[2] <= slack * l.color[1];
}

float Distance2(const Lamp& a, const Lamp& b) {
  float d2 = 0;
  for (int i = 0; i < 3; ++i) d2 += (a.position[i] - b.position[i]) * (a.position[i] - b.position[i]);
  return d2;
}

// Whether two of the game's are of one kind, whatever each one's flame does.
bool Kin(const Lamp& a, const Lamp& b, float within) {
  if (Found(a) || Found(b)) return false;
  const auto near = [](float x, float y) { return std::fabs(x - y) <= 0.05f; };
  return Distance2(a, b) <= within * within && near(a.inv_radius / b.inv_radius, 1) &&
         near(a.color[1] / a.color[0], b.color[1] / b.color[0]) &&
         near(a.color[2] / a.color[0], b.color[2] / b.color[0]);
}

// How far the light of so many cd is seen (cm), where the lamp's own ends after `own`; no farther than `most`.
float ReachOf(float cd, float white, float own, float most, const LiftSettings& s) {
  const float reach = 100 * std::sqrt(cd / (3.14159265f * std::max(s.seen * white, 1e-6f)));
  return std::clamp(reach, own, std::max(own, most));
}

// A found lamp supplies only the light left after the game's lamps in its place give `there` cd.
Lift LiftForFound(const Lamp& l, float there, float white, const LiftSettings& s) {
  const float cd = Candela(l), left = cd - there;
  if (!(left > 0.05f * cd)) return {};
  return {left / cd, ReachOf(left, white, 1 / l.inv_radius, s.farther * s.reach, s),
          std::max(s.soft, 100 * std::sqrt(left / (s.glare * white)))};
}

float FromTo(float x, float none, float all) {
  return std::clamp((x - none) / (all - none), 0.0f, 1.0f);
}

// How far a light is of a flame's colour. (Green over red: 0.25 for 1,800 K, 0.31 for 2,000, 0.39 the ship's lamps. Red
// alone is an alarm's.)
float Flame(const Lamp& l) {
  const float red = std::max(l.color[0], 1e-20f), green = l.color[1] / red, blue = l.color[2] / red;
  return FromTo(green, 0.38f, 0.33f) * FromTo(green, 0.05f, 0.1f) * FromTo(blue, 0.04f, 0.01f);
}

// What a lamp of the game's is given, one of a kind that has `together` cd round it, itself with them.
Lift LiftFor(const Lamp& l, float together, float white, const LiftSettings& s) {
  const float candle = Candle(l);
  together += (Candela(l) - together) * candle;
  if (!(together > 0) || !(s.times > 1)) return {};
  const float own = 1 / l.inv_radius, fire = 1 + (s.fire - 1) * Fire(l);
  const float cut = std::clamp((s.far_enough - own) / std::max(s.far_enough - s.cut_short, 1.0f), 0.0f, 1.0f);
  const float times = 1 + (s.times * fire - 1) * cut * cut * (3 - 2 * cut);
  // What they have together with it:
  const float share = fire * std::pow(s.candle, candle);
  const float all = std::min({times * together, s.most * share, s.a_nit * share * white});
  if (!(all > together)) return {};
  return {all / together - 1, ReachOf(Candela(l) * all / together, white, own, s.reach, s)};
}

}  // namespace

float Candela(const Lamp& l) {
  return (0.2126f * l.color[0] + 0.7152f * l.color[1] + 0.0722f * l.color[2]) * 1e-4f;
}

float Fire(const Lamp& l) {
  return Flame(l) * FromTo(1 / l.inv_radius, 60, 75) * FromTo(l.source_radius, 2, 3);
}

float Candle(const Lamp& l) {
  return Flame(l) * FromTo(1 / l.inv_radius, 75, 60);
}

void LiftsFor(const std::vector<Lamp>& lamps, float white, const LiftSettings& settings, std::vector<Lift>* lifts) {
  lifts->assign(lamps.size(), Lift{});
  if (!(white > 0)) return;
  std::vector<uint32_t> order(lamps.size());
  for (uint32_t i = 0; i < order.size(); ++i) order[i] = i;
  // (Neighbours along x first.)
  std::sort(order.begin(), order.end(),
            [&](uint32_t a, uint32_t b) { return lamps[a].position[0] < lamps[b].position[0]; });
  const auto pairs_within = [&](float within, auto take) {
    for (size_t i = 0; i < order.size(); ++i)
      for (size_t j = i + 1; j < order.size() && lamps[order[j]].position[0] - lamps[order[i]].position[0] <= within;
           ++j)
        take(i, j, lamps[order[i]], lamps[order[j]]);
  };
  std::vector<uint8_t> fixture(order.size());
  std::vector<float> together(order.size());
  for (size_t i = 0; i < order.size(); ++i) {
    fixture[i] = Fixture(lamps[order[i]], settings);
    together[i] = Candela(lamps[order[i]]);
  }
  pairs_within(settings.alike, [&](size_t i, size_t j, const Lamp& a, const Lamp& b) {
    if (!fixture[i] || !fixture[j] || !Kin(a, b, settings.alike)) return;
    together[i] += Candela(b);
    together[j] += Candela(a);
  });
  for (size_t i = 0; i < order.size(); ++i)
    if (const Lamp& l = lamps[order[i]]; fixture[i] && !Found(l))
      (*lifts)[order[i]] = LiftFor(l, together[i], white, settings);
  // (Then what those lack that we found. Any light of the game's right at a lamp's glass is that lamp's, a spot too:
  // the lantern of the Mythril Mine's gate has one.)
  std::vector<float> there(order.size());
  pairs_within(settings.beside, [&](size_t i, size_t j, const Lamp& a, const Lamp& b) {
    if (Found(a) == Found(b) || Distance2(a, b) > settings.beside * settings.beside) return;
    const size_t found = Found(a) ? i : j, game = Found(a) ? j : i;
    there[found] += Candela(lamps[order[game]]) * (1 + (*lifts)[order[game]].times);
  });
  for (size_t i = 0; i < order.size(); ++i)
    if (const Lamp& l = lamps[order[i]]; fixture[i] && Found(l))
      (*lifts)[order[i]] = LiftForFound(l, there[i], white, settings);
}

void GiveLift(const Lift& lift, const LiftSettings& settings, Lamp* lamp) {
  // A scan measures a glow. Its colour sets the scale of the soft light only. With no lift even a
  // surface inside the scan's bounds must get nothing (e.g. Cloud's trousers beside his sword).
  const bool found = Found(*lamp);
  if (!(lift.times > 0) || lamp->spot_cos > -2) {
    if (found)
      for (float& c : lamp->color) c = 0;
    return;
  }
  const float soft = lift.soft > 0 ? lift.soft
                                   : settings.soft + (settings.fire_soft - settings.soft) * Fire(*lamp) +
                                         (settings.candle_soft - settings.soft) * Candle(*lamp);
  lamp->direction[0] = found ? 0 : lamp->inv_radius;
  lamp->direction[1] = soft * soft;
  lamp->direction[2] = settings.gleam;
  lamp->spot_scale = lift.times;
  lamp->inv_radius = std::min(lamp->inv_radius, 1 / lift.reach);
}

}  // namespace ff7rt::lamps
