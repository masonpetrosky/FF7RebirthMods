// The lamps found in the picture (src/lamps/found_lamps.hpp): when what glows becomes one, where it stands and how
// strong it is, and when it goes; and what the kept list gives it (src/lamps/lamp_lift.hpp). SPDX-License-Identifier:
// MIT

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#include "lamps/found_lamps.hpp"
#include "lamps/lamp_scan.h"

namespace ff7rt::test {

namespace found_checks {
using lamps::Lamp;

// A place with things that glow, seen by a camera 5 m before them.
struct Glows {
  float at[3], cd, area;
  float facing = 0.67f;  // of the way back to the camera
  float down = 0;        // and of the way down
};
struct Place {
  std::vector<Glows> glows;
  std::vector<lamp_scan::Look> looks;
  std::vector<uint32_t> ids;
  double now = 10;
  uint32_t frame = 100;
  float camera[3] = {104400, -61500 - 500, 1500};
  bool away = false;                   // the camera looks elsewhere
  float hidden = 0;                    // how much of it something stands before
  float wide = 1e9f;                   // how far to its sides the camera sees (cm)
  uint32_t asked = 0, all_copies = 0;  // the lamp whose copies it found, and how many there are
  std::vector<lamp_scan::Copy> copies;
  lamp_scan::FoundLamps lamps;
  std::vector<Lamp> given;
};
}  // namespace found_checks

// `check(bool, what)`
template <typename Check>
void CheckFoundLamps(Check&& check) {
  using namespace lamp_scan;
  using found_checks::Glows, found_checks::Place;
  using lamps::Lamp;
  const FoundLamps::Settings rule;
  const auto about = [](float a, float b, float share = 0.02f) { return std::fabs(a - b) <= share * std::fabs(b); };
  constexpr float kHall[3] = {104400, -61500, 1500};  // (far from the world's middle, as the game's places are)
  // What a lamp of that size (m^2) and look (cd, its blue at 0.8 of the rest) gives.
  const auto gives = [&](float cd, float area) { return FoundLamps::Times(area, rule) * cd * (1 - 0.2f * 0.0722f); };

  const auto scan = [&](Place& p, const FoundLamps::Settings& s, bool cut = false) {
    Scan in;
    in.frame = p.frame++;
    in.seconds = p.now += 1.0 / 60;
    std::copy_n(p.camera, 3, in.camera);
    in.least = 14;
    in.farthest = 10000;
    in.cut = cut;
    in.ids = p.ids;
    const auto in_view = [&](const float to[3]) { return !p.away && std::fabs(to[0] - p.camera[0]) < p.wide; };
    for (const Look& l : p.looks)
      in.seen.push_back(in_view(l.place) ? static_cast<uint32_t>(std::lround((1 - p.hidden) * FF7RT_SCAN_POINTS)) : 0u);
    in.asked = p.asked;
    in.named = p.asked != 0;
    in.copies = p.copies;
    in.all_copies = std::max(p.all_copies, static_cast<uint32_t>(p.copies.size()));
    if (p.hidden < 1)
      for (const Glows& g : p.glows) {
        if (!in_view(g.at)) continue;
        Cell c = {};
        const float share = 1 - p.hidden;
        for (int k = 0; k < 3; ++k) c.place[k] = g.at[k], c.cd[k] = g.cd * share * (k == 2 ? 0.8f : 1.0f);
        const float lum = 0.2126f * c.cd[0] + 0.7152f * c.cd[1] + 0.0722f * c.cd[2];
        c.facing[1] = -g.facing * lum;
        c.facing[2] = -g.down * lum;
        c.area = g.area * share;
        in.cells.push_back(c);
      }
    p.lamps.Take(in, s);
    p.lamps.Looks(&p.looks, &p.ids);
    p.given.clear();
    p.lamps.Give(s, &p.given);
  };
  const auto at = [&](float x, float z, float cd, float area = 0.01f) {
    return Glows{{kHall[0] + x, kHall[1], kHall[2] + z}, cd, area};
  };

  // A chandelier, two metres off another one: six bulbs in six cells, a lamp in its middle and one for the other.
  Place hall;
  for (int i = 0; i < 6; ++i) hall.glows.push_back(at(25.0f * static_cast<float>(i) - 62.5f, 0, 5));
  hall.glows.push_back(at(320, 0, 20));
  int scans = 0;
  while (scans < 60 && hall.given.empty()) scan(hall, rule), ++scans;
  check(scans == static_cast<int>(rule.still_scans) && hall.given.size() == 2, "a chandelier is not one lamp");
  if (hall.given.size() == 2) {
    const Lamp& l = hall.given[0].position[0] < hall.given[1].position[0] ? hall.given[0] : hall.given[1];
    std::printf("a chandelier of 6 bulbs, 30 cd as it shows: a lamp of %.0f cd after %d scans, source %.0f cm\n",
                lamps::Candela(l), scans, l.source_radius);
    check(about(lamps::Candela(l), gives(6 * 5, 6 * 0.01f)), "a chandelier's strength");
    check(std::fabs(l.position[0] - kHall[0]) < 1 && std::fabs(l.position[1] - (kHall[1] - rule.before)) < 1 &&
              std::fabs(l.position[2] - kHall[2]) < 1,
          "a chandelier's lamp is not before its middle");
    check(l.FoundKey() != 0 && l.spot_cos == -2 && l.spot_scale == 0 && l.source_radius > 20,
          "a found lamp's record is no lamp of the game's form");
  }
  // It stays when the camera turns away, or somebody stands before it. It goes when it goes out, or is long unseen.
  const std::vector<Lamp> first = hall.given;
  const auto same = [&](const std::vector<Lamp>& now) {
    bool all = now.size() == first.size();
    for (size_t i = 0; all && i < now.size(); ++i) all = lamps::SameLight(now[i], first[i]);
    return all;
  };
  hall.away = true;
  for (int i = 0; i < 60 * 100; ++i) scan(hall, rule);
  check(same(hall.given), "a lamp goes when the camera turns away");
  hall.away = false;
  hall.hidden = 1;
  for (int i = 0; i < 600; ++i) scan(hall, rule);
  check(same(hall.given), "a lamp goes when somebody stands before it");
  hall.hidden = 0.6f;
  for (int i = 0; i < 600; ++i) scan(hall, rule);
  check(same(hall.given) && about(lamps::Candela(hall.given[0]), lamps::Candela(first[0])),
        "a lamp is weaker, or another, half hidden");
  hall.hidden = 0;
  hall.glows.pop_back();
  for (uint32_t i = 0; i + 1 < rule.dark_scans; ++i) scan(hall, rule);
  const bool still = hall.given.size() == 2;
  for (int i = 0; i < 3; ++i) scan(hall, rule);
  check(still && hall.given.size() == 1, "a lamp that is put out stays, or goes at the first dark picture");
  hall.away = true;
  hall.now += rule.keep_seconds;
  scan(hall, rule);
  check(hall.given.empty(), "a lamp stays for ever");

  // What moves is no lamp: 3 cm a frame, a walk's pace. Nor is what only blinks.
  Place walk;
  walk.glows.push_back(at(0, 0, 20));
  bool ever = false;
  for (int i = 0; i < 300; ++i) {
    walk.glows[0].at[0] += 3;
    scan(walk, rule);
    ever = ever || !walk.given.empty();
  }
  check(!ever, "what somebody carries is a lamp of the room");
  Place blink;
  for (int i = 0; i < 300; ++i) {
    blink.glows.assign(i % 8 < 4 ? 1 : 0, at(0, 0, 20));
    scan(blink, rule);
    ever = ever || !blink.given.empty();
  }
  check(!ever, "what blinks is a lamp");
  // After a cut two scans will do.
  Place shot;
  shot.glows.push_back(at(0, 0, 20));
  scan(shot, rule, true);
  const bool at_once = !shot.given.empty();
  scan(shot, rule);
  check(!at_once && shot.given.size() == 1, "a new shot's lamp does not come with its second picture");

  // First seen by a half of it, then whole: no step in its light, and its middle found in the end.
  Place door;
  door.glows = {at(-40, 0, 10)};
  for (int i = 0; i < 30; ++i) scan(door, rule);
  check(door.given.size() == 1 && about(lamps::Candela(door.given[0]), gives(10, 0.01f), 0.03f),
        "half a lamp is not found");
  door.glows.push_back(at(40, 0, 10));
  float before = door.given.empty() ? 1 : lamps::Candela(door.given[0]), steepest = 0, farthest = 0;
  float was = door.given.empty() ? 0 : door.given[0].position[0];
  for (int i = 0; i < 400 && door.given.size() == 1; ++i) {
    scan(door, rule);
    if (door.given.size() != 1) break;
    steepest = std::max(steepest, lamps::Candela(door.given[0]) / before - 1);
    farthest = std::max(farthest, std::fabs(door.given[0].position[0] - was));
    before = lamps::Candela(door.given[0]);
    was = door.given[0].position[0];
  }
  std::printf("a lamp first seen by a half: %.0f cd in the end, at most %.1f%% and %.2f cm from scan to scan\n", before,
              100 * steepest, farthest);
  check(door.given.size() == 1 && about(before, gives(20, 0.02f), 0.06f) && steepest < 0.05f && farthest <= 1 &&
            std::fabs(was - kHall[0]) < 2,
        "a lamp found by a half jumps, or stays a half");

  // A lit sign from the front, then from 60 degrees aside, where it shows half as much: the same lamp. From farther
  // aside nothing is learned.
  Place sign;
  sign.glows = {at(0, 0, 20)};
  sign.glows[0].facing = 0.98f;
  for (int i = 0; i < 60; ++i) scan(sign, rule);
  const float front = sign.given.empty() ? 0 : lamps::Candela(sign.given[0]);
  for (const float cosine : {0.5f, 0.2f}) {
    sign.camera[0] = kHall[0] + 500 * std::sqrt(1 - cosine * cosine);
    sign.camera[1] = kHall[1] - 500 * cosine;
    sign.glows[0].cd = 20 * cosine;
    sign.glows[0].area = 0.01f * cosine;
    for (int i = 0; i < 200; ++i) scan(sign, rule);
    check(sign.given.size() == 1 && about(lamps::Candela(sign.given[0]), front, 0.05f),
          "a sign is weaker from the side");
  }
  // A globe dimmed to a third is followed down.
  Place globe;
  globe.glows = {at(0, 0, 30)};
  for (int i = 0; i < 60; ++i) scan(globe, rule);
  globe.glows[0].cd = 10;
  for (int i = 0; i < 400; ++i) scan(globe, rule);
  check(globe.given.size() == 1 && about(lamps::Candela(globe.given[0]), gives(10, 0.01f), 0.08f),
        "a lamp that is dimmed is not");

  // Small things give many times what they show, a window what it shows, and of two lamps as bright the larger one
  // gives more; none gives anything with the rule at 0.
  check(about(FoundLamps::Times(0.001f, rule), rule.times) &&
            about(FoundLamps::Times(rule.small_area, rule), rule.times) &&
            about(FoundLamps::Times(4 * rule.small_area, rule), rule.times / 2) &&
            about(FoundLamps::Times(rule.flat_area, rule), 1) && about(FoundLamps::Times(50, rule), 1),
        "how many times what it shows a lamp gives");
  for (float area = 0.001f; 1.1f * area < rule.large_area; area *= 1.1f)
    check(area * FoundLamps::Times(area, rule) < 1.1f * area * FoundLamps::Times(1.1f * area, rule),
          "a larger lamp gives less");
  Place sizes;
  sizes.glows = {at(0, 0, 40, rule.small_area), at(500, 0, 40, rule.flat_area)};
  for (int i = 0; i < 20; ++i) scan(sizes, rule);
  check(sizes.given.size() == 2 && about(lamps::Candela(sizes.given[0]) + lamps::Candela(sizes.given[1]),
                                         gives(40, rule.small_area) + gives(40, rule.flat_area)),
        "a bulb and a window are lifted alike");
  FoundLamps::Settings off = rule;
  off.times = 0;
  sizes.given.clear();
  sizes.lamps.Give(off, &sizes.given);
  check(sizes.given.empty(), "lamps are given where none is to be");
  // A town full of them: no more than the rule's most, the nearest ones.
  Place town;
  for (int i = 0; i < 400; ++i)
    town.glows.push_back(at(210.0f * static_cast<float>(i % 20), 210.0f * static_cast<float>(i / 20), 20));
  for (int i = 0; i < 20; ++i) scan(town, rule);
  float farthest_lamp = 0;
  for (const Lamp& l : town.given)
    farthest_lamp = std::max(farthest_lamp, std::hypot(l.position[0] - kHall[0], l.position[2] - kHall[2]));
  check(town.given.size() == rule.most && farthest_lamp < 4000, "a town's lamps are not held to their most");

  // The other instances of a lamp's mesh are lamps too, though the camera never saw them: as strong, each before its
  // own glass. One it sees dark is none, and no copy makes it one again until it is seen lit; one it sees lit goes by
  // itself.
  const auto hangs = [&](float x, float cd) {
    Glows g = at(x, 0, cd, 0.03f);
    g.facing = 0, g.down = 0.5f;
    return g;
  };
  // (`turn`: about the way to the camera.)
  const auto copy = [&](float x, float turn) {
    Copy c;
    c.place[0] = kHall[0] + x, c.place[1] = kHall[1], c.place[2] = kHall[2];
    c.facing[0] = 0.5f * std::sin(turn), c.facing[1] = 0, c.facing[2] = -0.5f * std::cos(turn);
    return c;
  };
  Place hung;
  hung.wide = 600;
  hung.glows = {hangs(0, 20)};
  const std::vector<Copy> none, all_of_it = {copy(885, 0), copy(1770, 1.2f), copy(30, 0)};
  uint32_t asks = 0;
  const auto asked = [&](Place& p, const std::vector<Copy>& copies) {
    p.asked = p.lamps.Asks(rule).id;
    asks += p.asked != 0;
    p.copies = p.asked != 0 ? copies : none;
    scan(p, rule);
  };
  for (int i = 0; i < 60; ++i) asked(hung, all_of_it);
  const auto by = [&](const Place& p, float x) {
    const Lamp* there = nullptr;
    for (const Lamp& l : p.given)
      if (std::fabs(l.position[0] - kHall[0] - x) < 60) there = &l;
    return there;
  };
  check(hung.given.size() == 3 && hung.lamps.copies() == 2 && asks == 1,
        "a lamp's copies are not lamps, or it is asked too often");
  if (hung.given.size() == 3) {
    const Lamp *original = by(hung, 0), *second = by(hung, 885), *turned = by(hung, 1770);
    check(original && second && about(lamps::Candela(*second), lamps::Candela(*original)) &&
              std::fabs(original->position[2] - second->position[2]) < 0.1f && second->key != original->key,
          "a copy is not as strong as its lamp, or not where that would be");
    check(turned && std::fabs(turned->position[0] - kHall[0] - 1770 - rule.before * std::sin(1.2f)) < 0.1f &&
              std::fabs(turned->position[2] - kHall[2] + rule.before * std::cos(1.2f)) < 0.1f,
          "a copy that hangs turned shines from the wrong side");
  }
  FoundLamps::Settings no_copies = rule;
  no_copies.copies = false;
  hung.given.clear();
  hung.lamps.Give(no_copies, &hung.given);
  check(hung.given.size() == 1 && hung.lamps.Asks(no_copies).id == 0, "copies are given where none is to be");
  // The camera turns to them: at the first all is dark, the second burns at half the strength.
  hung.camera[0] = kHall[0] + 1300;
  hung.glows.push_back(hangs(1770, 10));
  for (int i = 0; i < 240; ++i) asked(hung, all_of_it);
  check(hung.given.size() == 2 && !by(hung, 885) && hung.lamps.copies() == 0,
        "a copy that is seen dark is still a lamp, or comes again by its kind");
  if (const Lamp *original = by(hung, 0), *seen = by(hung, 1770); original && seen)
    check(about(lamps::Candela(*seen), 0.5f * lamps::Candela(*original), 0.03f),
          "a copy that is seen goes on by its kind");
  hung.glows.push_back(hangs(885, 20));
  for (int i = 0; i < 30; ++i) asked(hung, all_of_it);
  check(hung.given.size() == 3, "a place once dark never has a lamp again");
  // One of them seen dark, and none seen lit: that mesh is no lamp's (a brick beside the lantern). The unseen ones are
  // out with it, and the lamp, which stays, is not asked for more.
  Place bricks;
  bricks.wide = 600;
  bricks.glows = {hangs(0, 20)};
  const std::vector<Copy> many = {copy(885, 0), copy(2000, 0), copy(3000, 0), copy(4000, 0)};
  for (int i = 0; i < 60; ++i) asked(bricks, many);
  const size_t with_them = bricks.given.size();
  bricks.camera[0] = kHall[0] + 400;  // (both in view)
  for (int i = 0; i < 60; ++i) asked(bricks, many);
  const size_t without = bricks.given.size();
  asks = 0;
  for (int i = 0; i < 400; ++i) asked(bricks, many);
  check(with_them == 5 && without == 1 && bricks.given.size() == 1 && by(bricks, 0) && asks == 0,
        "one copy is seen dark, and those that nobody saw are lamps still");
  // One seen from behind alone tells nothing: a sheet on the other side of its wall.
  Place behind;
  behind.wide = 600;
  behind.glows = {at(0, 0, 20, 0.03f)};
  behind.glows[0].facing = 1;
  std::vector<Copy> turned_away = {copy(885, 0)};
  turned_away[0].facing[1] = 1, turned_away[0].facing[2] = 0;
  for (int i = 0; i < 20; ++i) asked(behind, turned_away);
  behind.camera[0] = kHall[0] + 885;
  for (int i = 0; i < 60; ++i) asked(behind, none);
  check(behind.given.size() == 2 && behind.lamps.copies() == 1, "a lamp seen from behind is out");
  // Each lamp in the picture in its turn, a new one first, one out of it never; more copies than have room: nearer
  // ones.
  Place row;
  for (int i = 0; i < 4; ++i) row.glows.push_back(at(300.0f * static_cast<float>(i), 0, 20, 0.03f));
  std::vector<uint32_t> turns;
  float within = 0;
  for (int i = 0; i < 400; ++i) {
    const Ask ask = row.lamps.Asks(rule);
    if (ask.id != 0) turns.push_back(ask.id), within = ask.within;
    row.asked = ask.id;
    row.all_copies = 1000;
    if (i == 200) row.glows.pop_back();
    scan(row, rule);
  }
  const auto times_of = [&](uint32_t id) { return std::count(turns.begin(), turns.end(), id); };
  check(turns.size() >= 10 && turns.size() <= 12 && std::set<uint32_t>(turns.begin(), turns.begin() + 4).size() == 4 &&
            times_of(turns[3]) < times_of(turns[0]) && within < 0.6f * rule.copies_within,
        "which lamps are asked for their copies, and how far round");

  // What the kept list makes of them: all of their light, but what a lamp of the game's gives in their place.
  const lamps::LiftSettings lift;
  const auto found = [&](float x, float cd, uint32_t key, float blue = 0.5f) {
    Lamp l = {};
    l.position[0] = x;
    const float lum = 0.2126f + 0.7152f * 0.8f + 0.0722f * blue;
    l.color[0] = cd * 1e4f / lum, l.color[1] = 0.8f * l.color[0], l.color[2] = blue * l.color[0];
    l.inv_radius = 0.1f;
    l.spot_cos = -2;
    l.source_radius = 10;
    l.key = key;
    return l;
  };
  const auto lifts = [&](const std::vector<Lamp>& of, float white) {
    std::vector<lamps::Lift> out;
    lamps::LiftsFor(of, white, lift, &out);
    return out;
  };
  constexpr float kShip = 27;
  const auto one = lifts({found(0, 200, 1)}, kShip), strong = lifts({found(0, 2000, 1), found(150, 2000, 2)}, kShip);
  std::printf(
      "a found lamp of 200 cd on the ship: given %.2f times that, %.0f cm far, from %.0f cm; one of 2,000: %.2f times, "
      "%.0f cm, %.0f cm\n",
      one[0].times, one[0].reach, one[0].soft, strong[0].times, strong[0].reach, strong[0].soft);
  // (At the end of its reach a white surface has `seen` of the picture's white by it.)
  const double seen_at = 1e4 * 200 / (3.14159265 * one[0].reach * one[0].reach) / kShip;
  check(one[0].times == 1 && about(static_cast<float>(seen_at), lift.seen) && one[0].soft == lift.soft &&
            strong[0].times == 1 && strong[1].times == 1 && strong[0].reach == lift.farther * lift.reach &&
            strong[0].soft > 2 * lift.soft,
        "a found lamp is not given its light as far as it is seen, or a strong one from no larger source");
  Lamp games = found(0, 20, 0), record = found(0, 2000, 1);
  games.inv_radius = 1.0f / 60;
  lamps::GiveLift(strong[0], lift, &record);
  check(record.direction[1] == strong[0].soft * strong[0].soft && record.inv_radius == 1 / strong[0].reach &&
            record.spot_scale == 1,
        "a found lamp's record");
  const float there = 20 * (1 + lifts({games}, kShip)[0].times);
  const auto beside = lifts({found(100, 200, 1), games, found(-100, 900, 2), found(300, 200, 3)}, kShip);
  check(about(there, lift.a_nit * kShip) && beside[0].times == 0 && about(20 * (1 + beside[1].times), there) &&
            about(900 * beside[2].times, 900 - there) && beside[3].times == 1,
        "a lamp of the game's gets a second one beside it, or one that looks far stronger does not get the rest");
  // A spot of the game's at a lamp's glass is that lamp's light, whatever its colour and size; none elsewhere.
  Lamp spot = found(30, 83, 0);
  spot.spot_cos = 0.7f, spot.source_radius = 45, spot.inv_radius = 1 / 1300.0f;
  std::swap(spot.color[0], spot.color[2]);
  const auto with_spot = lifts({found(0, 60, 1), spot, found(-80, 200, 2), found(300, 60, 3)}, kShip);
  const float spots = lamps::Candela(spot);
  check(with_spot[0].times == 0 && with_spot[1].times == 0 && about(200 * with_spot[2].times, 200 - spots) &&
            with_spot[3].times == 1,
        "a lamp's spot is not that lamp's light");
  check(lifts({found(0, 200, 1, 1.6f)}, kShip)[0].times == 0, "a blue sign is a lamp");

  // In the kept list: a lamp found some updates after a cut is there at once, and marked as the cut's.
  const float clip[16] = {0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 0.01f, 0, 0, 0, 0, 1}, zero[3] = {};
  lamps::Settings kept;
  kept.white = kShip;
  // Cloud's sword in the menu. A surface 6 cm from this glow used to get a point light, while one
  // inside the 4.6 cm source got nothing. A scan can supply soft light only, and this colour fails Fixture.
  {
    Lamp blade = found(0, 1, 1);
    blade.source_radius = 4.62f;
    blade.color[0] = 66e4f, blade.color[1] = 304e4f, blade.color[2] = 192e4f;
    lamps::KeptList list;
    list.Update({blade, found(50, 200, 2)}, clip, zero, zero, 1, kept);
    const auto& given = list.given();
    check(given.size() == 2 && lamps::Candela(given[0]) == 0 && given[0].spot_scale == 0 &&
              (given[0].marked & FF7RT_LAMP_NOT_DRAWN),
          "the sword's glow lights a ring around its source");
    check(given.size() == 2 && about(lamps::Candela(given[1]) * given[1].spot_scale, 200) &&
              (given[1].marked & FF7RT_LAMP_NOT_DRAWN) && about(list.stats().strongest, 200),
          "a found fixture should give only its soft light");
    lamps::GridStats grid;
    std::vector<uint8_t> bytes;
    lamps::BuildGrid(given.data(), static_cast<uint32_t>(given.size()), &bytes, &grid, zero);
    check(grid.most_own == 0 && grid.most_lifted == 1 && grid.near_own == 0,
          "a lamp found in the picture enters a cell's list of game lights");

    lamps::KeptList covered;
    games.key = FF7RT_PATTERN_BIT | 1;
    covered.Update({found(0, 200, 1), games}, clip, zero, zero, 1, kept);
    const auto& pair = covered.given();
    check(pair.size() == 2 && pair[0].key == games.key && !(pair[0].marked & FF7RT_LAMP_NOT_DRAWN) &&
              about(lamps::Candela(pair[0]) * (1 + pair[0].spot_scale), there) && lamps::Candela(pair[1]) == 0,
          "a fixture already lit by the game gives a second light");
  }
  for (const int updates : {4, 30}) {
    lamps::KeptList list;
    double now = 1;
    list.NewView(3);
    kept.next_shot = 4;
    for (int i = 0; i < updates; ++i) list.Update({}, clip, zero, zero, now += 1.0 / 60, kept);
    list.Update({found(0, 200, 1)}, clip, zero, zero, now += 1.0 / 60, kept);
    const bool whole = list.lamps().size() == 1 && about(list.lamps()[0].spot_scale, 1);
    check(whole == (updates == 4) && (list.stats().cut == 1) == (updates == 4),
          updates == 4 ? "a cut's lamp, found late, comes in slowly" : "a lamp found in play comes at once");
  }
}

}  // namespace ff7rt::test
