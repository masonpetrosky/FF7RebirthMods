// The light the game's lamps are given beside their own (src/lamps/lamp_lift.hpp): which lamps and how much, and how
// the kept list brings it in, lets it go and marks it. SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "lamps/lamps.hpp"

namespace ff7rt::test {

// `check(bool, what)`
template <typename Check>
void CheckLampLift(Check&& check) {
  using namespace lamps;
  constexpr float kInn = 128, kMine = 16;  // two places' whites (nits)
  const LiftSettings rule;
  const float all_of_it = rule.times - 1;  // what a lamp the rule's other bounds leave alone gets beside its own light
  // A lamp of that strength and reach as the game's uniforms have it, warm as the inn's wall lamps.
  const auto lamp = [](float x, float cd, float reach, float source = 5, float blue = 0.09f, float green = 0.45f) {
    GameUniforms u = {};
    u.position[0] = x;
    u.inv_radius = 1 / reach;
    const float hue[3] = {1, green, blue}, lum = 0.2126f + 0.7152f * green + 0.0722f * blue;
    for (int c = 0; c < 3; ++c) u.color[c] = hue[c] * cd * 1e4f / lum;
    u.direction[0] = 0.6f, u.direction[2] = 0.8f;  // (of no meaning in a point light)
    u.spot_angles[0] = -2, u.spot_angles[1] = 3;
    u.source_radius = source;
    Lamp l = {};
    if (!FromUniforms(u, &l)) l.key = ~0u;
    return l;
  };
  const auto lifts = [&](const std::vector<Lamp>& lamps, float white) {
    std::vector<Lift> out;
    LiftsFor(lamps, white, rule, &out);
    return out;
  };
  const auto about = [](float a, float b) { return std::fabs(a - b) <= 0.01f * std::fabs(b) + 1e-4f; };

  const Lamp wall = lamp(0, 46.9f, 150);
  check(wall.key != ~0u && about(Candela(wall), 46.9f) && wall.direction[0] == 0 && wall.direction[2] == 0 &&
            wall.spot_scale == 0,
        "a point light as the game has it holds a light beside its own");
  Lamp spot = wall, blue = lamp(0, 46.9f, 150, 5, 2.0f), hall = lamp(0, 46.9f, 600), studio = lamp(0, 46.9f, 150, 40);
  spot.spot_cos = 0.5f;
  Lift l = lifts({wall}, kInn)[0];
  std::printf("a wall lamp of 47 cd in the inn: %.1f times its light beside it, %.0f cm far\n", l.times, l.reach);
  check(about(l.times, all_of_it) && l.reach == rule.reach, "the inn's wall lamp is not lifted by the rule");
  const auto none = lifts({spot, blue, hall, studio}, kInn);
  check(std::all_of(none.begin(), none.end(), [](const Lift& n) { return n.times == 0; }),
        "a spot, a blue light, one that lights a hall or a studio's is lifted");
  check(about(lifts({lamp(0, 10, 400)}, kInn)[0].times, 0.5f * all_of_it),
        "a lamp half-way between the two kinds is not lifted half");
  // The inn's hearth, 1,800 K, and a torch in the dark, 2,000. A light between those and a lamp is a fire by half, and
  // a lamp of the ship's deck, a red alarm, a candle and a lit plate of the temple's are none.
  const Lamp hearth = lamp(0, 38.9f, 80, 5, 0, 0.25f), torch = lamp(0, 31.8f, 100, 10, 0, 0.31f);
  const Lamp warm = lamp(0, 8, 200, 5, 0.01f, 0.355f), alarm = lamp(0, 8, 200, 5, 0.02f, 0.02f);
  const Lamp candle = lamp(0, 0.32f, 50, 3, 0, 0.31f), deck = lamp(0, 39, 75, 7, 0.05f, 0.39f);
  const Lamp plate = lamp(0, 4, 200, 1, 0, 0.31f);
  const Lift fire = lifts({hearth}, kInn)[0];
  std::printf("its hearth of 39 cd: %.1f times its light beside it, %.0f cm far\n", fire.times, fire.reach);
  check(
      about(1 + fire.times, rule.fire * rule.times) && fire.reach == rule.reach && Fire(hearth) == 1 && Fire(wall) == 0,
      "the inn's hearth does not get a fire's light, or its wall lamp does");
  check(about(1 + lifts({torch}, kMine)[0].times, rule.fire * rule.a_nit * kMine / 31.8f),
        "a torch in the dark is not held to its picture's white");
  check(about(Fire(warm), 0.5f) && about(1 + lifts({warm}, kInn)[0].times, 0.5f * (1 + rule.fire) * rule.times),
        "a light between the two is not a fire by half");
  bool lamps_all = true;
  for (const Lamp& none_of_it : {alarm, deck, plate})
    lamps_all = lamps_all && about(1 + lifts({none_of_it}, kInn)[0].times, rule.times);
  check(lamps_all, "a red alarm, a lamp of the ship's or a lit plate is a fire");
  // Candles: each held to a candle's light, however many stand together; and that of a small source.
  std::vector<Lamp> stand;
  for (int i = 0; i < 8; ++i) stand.push_back(lamp(12.0f * i, 1.87f, 50, 2, 0, 0.31f));
  bool as_candles = Fire(candle) == 0 && Candle(candle) == 1 && Candle(torch) == 0 && Candle(deck) == 0;
  for (const Lift& one : lifts(stand, kInn))
    as_candles = as_candles && about(1.87f * (1 + one.times), rule.candle * rule.a_nit * kInn);
  Lamp lit = stand[0];
  GiveLift(lifts(stand, kInn)[0], rule, &lit);
  std::printf("a candle of 1.87 cd in the inn: %.1f cd, %.0f cm far\n", Candela(lit) * (1 + lit.spot_scale),
              1 / lit.inv_radius);
  check(as_candles && about(lit.direction[1], rule.candle_soft * rule.candle_soft) && lifts(stand, kMine)[0].times < 1,
        "a stand of candles gives more than candles do");
  // Bounds: by the picture's white, and what those of a kind have together.
  check(about(1 + lifts({wall}, kMine)[0].times, rule.a_nit * kMine / 46.9f) &&
            about(1 + lifts({lamp(0, 2.4f, 250)}, kMine)[0].times, rule.times),
        "in the dark mine a lamp is not held to its picture's white");
  check(lifts({wall}, 0)[0].times == 0 && lifts({wall}, 32768)[0].reach == 150,
        "a lamp is lifted by no white, or farther by day than it is seen");
  std::vector<Lamp> string;
  for (int i = 0; i < 5; ++i) string.push_back(lamp(60.0f * i, i % 2 ? 50.0f : 30.0f, 200));
  const float all = std::min(rule.most, rule.a_nit * kInn);
  bool shared = true;
  float sum = 0;
  const auto string_lifts = lifts(string, kInn);
  for (size_t i = 0; i < string.size(); ++i) {
    sum += Candela(string[i]) * (1 + string_lifts[i].times);
    shared = shared && about(string_lifts[i].times, string_lifts[0].times);
  }
  check(shared && about(sum, all), "five bulbs of a string do not share one lamp's light");
  // Its record: what lamp_light.hlsli reads.
  Lamp given = wall;
  GiveLift(l, rule, &given);
  check(given.inv_radius == 1 / l.reach && given.direction[0] == wall.inv_radius &&
            given.direction[1] == rule.soft * rule.soft && given.spot_scale == l.times &&
            given.color[0] == wall.color[0],
        "a lifted lamp's record");
  given = hearth;
  GiveLift(fire, rule, &given);
  check(given.direction[1] == rule.fire_soft * rule.fire_soft && given.spot_scale == fire.times,
        "a fire is no larger than a lamp");

  // The kept list, looking down +z on 2 m of wall.
  const float clip[16] = {0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 1}, zero[3] = {};
  constexpr double kTick = 1.0 / 60;
  const auto lift_of = [](const KeptList& list, const Lamp& want) {
    for (const Lamp& g : list.given())
      if (std::fabs(g.position[0] - want.position[0]) < 1) return g;
    return Lamp{};
  };
  const auto cut_marks = [](const Lamp& g, int shot) {
    return (g.marked & FF7RT_LAMP_CUT) != 0 &&
           (g.marked >> FF7RT_LAMP_SHOT_SHIFT & 255u) == static_cast<uint32_t>(shot);
  };
  // Whether the box of what a cut changed holds a lamp's light of that reach twice over.
  const auto boxed = [](const KeptList& list, const Lamp& at, float reach) {
    return list.stats().cut_low[0] <= at.position[0] - 1.99f * reach &&
           list.stats().cut_high[2] >= at.position[2] + 1.99f * reach;
  };
  Settings in_play;
  in_play.white = kInn;
  in_play.next_shot = 1;
  double now = 1;
  KeptList list;
  const auto update = [&](const std::vector<Lamp>& drawn) {
    list.Update(drawn, clip, zero, zero, now += kTick, in_play);
  };
  // There with the first view; one switched on later comes in over a second. (Another kind of lamp, by its reach, or
  // the two would share one lamp's light.)
  const Lamp later = lamp(60, 20, 130);
  update({wall});
  check(about(lift_of(list, wall).spot_scale, all_of_it) && list.stats().lifted == 1 && list.stats().white == kInn,
        "a lamp in the first view is not lifted at once");
  float before = 0;
  bool rises = true;
  int updates = 0;
  for (; updates < 200; ++updates) {
    update({wall, later});
    const Lamp g = lift_of(list, later);
    rises = rises && g.spot_scale >= before && g.spot_scale - before < 1;
    before = g.spot_scale;
    if (about(before, all_of_it)) break;
  }
  for (int i = 0; i < 10; ++i) update({wall, later});
  std::printf("a lamp switched on: its light beside it whole after %d updates\n", updates);
  check(rises && updates >= 55 && updates <= 65 && list.stats().came == 0,
        "a lamp switched on does not bring the light beside its own over a second");
  // Not drawn, for its own light ends out of view: the light beside it may reach into it.
  const Lamp aside = lamp(170, 46.9f, 75);
  update({wall, later, aside});
  for (int i = 0; i < 90; ++i) update({wall, later});
  const Lamp unseen = lift_of(list, aside);
  check(about(unseen.spot_scale, all_of_it) && (unseen.marked & FF7RT_LAMP_NOT_DRAWN) == 0,
        "a kept lamp out of view does not light the view");
  // A cut that takes one lamp and brings another: both marked with its shot, and boxed by all the light they had.
  const Lamp other = lamp(-60, 46.9f, 180);
  in_play.next_shot = 7;
  list.NewView(7);
  update({wall, other});
  const Lamp gone = lift_of(list, later), brought = lift_of(list, other);
  check(about(brought.spot_scale, all_of_it) && cut_marks(brought, 7) && boxed(list, other, rule.reach),
        "a lamp a cut brings is not lifted at once, or not marked as far as it lights");
  check(gone.color[0] == 0 && cut_marks(gone, 7) && about(1 / gone.inv_radius, lifts({later}, kInn)[0].reach) &&
            boxed(list, later, 1 / gone.inv_radius),
        "a lamp a cut takes is not marked as far as it lit");
  check(!cut_marks(lift_of(list, wall), 7), "a lamp in both shots alike is marked");
  // A cut to a darker picture, its white known at once or two updates late: the same lamp is another light.
  for (const bool late : {false, true}) {
    in_play.white = kInn;
    in_play.next_shot = 20;
    list.NewView(20);
    update({wall});
    for (int i = 0; i < 700; ++i) update({wall});
    in_play.next_shot = 21;
    if (!late) in_play.white = kMine;
    list.NewView(21);
    update({wall});
    in_play.next_shot = 22;
    if (late) {
      check(list.stats().cut == 0, "a cut to a picture of the same white changes a lamp's light");
      update({wall});
      in_play.white = kMine;
      update({wall});
    }
    const Lamp g = lift_of(list, wall);
    check(about(1 + g.spot_scale, rule.a_nit * kMine / 46.9f) && list.stats().cut == 1 &&
              cut_marks(g, late ? 22 : 21) && boxed(list, wall, rule.reach),
          std::string("a cut's own white, known ") + (late ? "late" : "at once") + ", does not make a lamp's light");
  }
  // In play the white is followed.
  for (int i = 0; i < 700; ++i) update({wall});
  in_play.white = kInn;
  update({wall});
  const float first = lift_of(list, wall).spot_scale;
  bool cut = false, marked = false;
  for (int i = 0; i < 240; ++i) {
    update({wall});
    cut = cut || list.stats().cut != 0;
    marked = marked || (lift_of(list, wall).marked & FF7RT_LAMP_MARKED) != 0;
  }
  check(first < 0.2f * all_of_it && about(lift_of(list, wall).spot_scale, all_of_it) && marked && !cut,
        "a change of the white in play is not followed, or is a cut's");
}

}  // namespace ff7rt::test
