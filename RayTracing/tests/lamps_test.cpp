// Offline check of stage 5's lamps on the CPU (src/lamps.cpp, src/game_passes.cpp's MatchesLocalLight; docs/plan.md,
// stage 5, "Lamps", checks 3 and 5), on the light draws of Kalm's capture 8775 and the market's 7739
// (tools/rdc_lights.py: each light draw's DeferredLightUniforms bytes, its shaders, RenderDoc's reading in
// expected.txt):
//   - the draws: the radial light pixel shaders (8775's 3996, the market's 3990 and 80778) are taken, with their
//     uniforms at b2; the translucency volume's (110112, 80791, the shadowed light's 4010) and the sun's (110180,
//     80853; its volume's 110164, 80826) are not; every draw's bytes parse to what RenderDoc reads (exactly); the
//     radial draws make Kalm's 7 lamps and the market's 18, the sun's none;
//   - the kept list's rules on Kalm's view and lamps: drawn lamps kept; one in view not drawn in two updates running
//     dropped (one miss forgiven); one out of view kept, then dropped 30 s after its last draw or beyond the reach; one
//     lamp drawn twice kept once; past 64 the farthest left out;
//   - lamps build 4's marks: a lamp new to the list marked for mark_updates updates, then not; a lamp gone given on
//     that long with no colour, marked, then not at all; one gone and drawn again given once, with its colour, marked;
//     a change of colour past 2% marks a kept lamp again, one within it does not;
//   - lamps build 5, past the cap: 100 lamps drawn every update leave none gone and their marks run out; a kept lamp
//     pushed past the cap by a nearer one is given as gone for mark_updates updates while drawn past it, then not (the
//     cap set to 64 for these, the default before the grid);
//     (the checks above with the rules before build 47: no fades, 30 s out of view, no margin at the cap)
//   - build 47, the lamps fading in and out (fade_seconds 1 s, keep_seconds 300, keep_margin 10 m; 40 updates a
//     second): a new lamp's colour 0 at its first update and the game's after a second, never down between; a lamp
//     dropped in view given with its colour falling to 0 over a second, then gone for mark_updates updates, then out;
//     one drawn again half-way out back from its half, given once; out of view kept 299 s, fading from 300 s; past the
//     cap a kept lamp kept against a new one 5 m nearer, pushed out by one 20 m nearer and fading on while drawn past
//     the cap; a run past a row of 1,200 lamps at 10 m a second, a third of them drawn for 2 s: no lamp's light
//     changes by more than the smoothstep's steepest step (1.5 x dt / fade_seconds of its colour) in an update, each
//     given once at most, the given list within kMaxGiven;
//     (the checks of build 47 with its own rules, sure_share 0: every lamp fading in, in view by our whole sphere)
//   - the lamps that come with the view (2026-12-09, Settings::sure_share, the default rules): a first view's lamps
//     whole at once; one the game brings on within the view in over a second, and one going drawn again there back
//     from its half; a turn of the view, 3 degrees an update, brings every lamp whole at once and drops none at the
//     picture's edge, also where the game draws a lamp by a bound 0.6 of ours (by build 47's rules that turn drops
//     lamps and gives them part-lit); one going that the view turns back to is whole at once; a camera cut (NewView)
//     brings its lamps whole at once and ends the fades under way; the run past the row of lamps again: no lamp's
//     light steps after the first view;
//   - the lamps' world grid (lamps::BuildGrid; docs/plan.md, stage 6, "Every lamp, through a grid", check 1): on the
//     lamps of Kalm's, the market's and capture 9367's folders (every draw's uniforms that make a lamp, once), at
//     points through every lamp's sphere and round it, a point's cell lists every lamp that lights it (its window and
//     spot above 0), and the grid keeps within its caps; build 45: each cell's live lamps first and counted, with
//     9367's lamps and as many gone beside them, and 9367's lamps four times over, twice as large, a grid coarsened to
//     fit (no longer none).
// lamps_test <dxcompiler folder> <captures folder>. Exit code 0 when all of it holds.
// SPDX-License-Identifier: MIT

#include "lamps.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "game_passes.hpp"
#include "view_layout.h"

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what.c_str());
    ++g_failures;
  }
}

std::vector<char> Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::vector<char>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// A view's TranslatedWorldToClip turned by `degrees` about the vertical through `camera` (translated world): the
// matrix of (p turned back) x M.
void Turned(const float clip[16], const float camera[3], float degrees, float out[16]) {
  const double a = degrees * 3.14159265358979 / 180, c = std::cos(a), s = std::sin(a);
  // Turning the view by +a turns the world by -a before the old matrix: p' = R(-a) (p - camera) + camera.
  double r[4][4] = {{c, -s, 0, 0}, {s, c, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
  for (int j = 0; j < 2; ++j) r[3][j] = camera[j] - (camera[0] * r[0][j] + camera[1] * r[1][j]);
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) {
      double v = 0;
      for (int k = 0; k < 4; ++k) v += r[i][k] * clip[k * 4 + j];
      out[i * 4 + j] = static_cast<float>(v);
    }
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 3) {
    std::fprintf(stderr, "usage: lamps_test <dxcompiler folder> <captures folder>\n");
    return 2;
  }
  const std::filesystem::path dirs[] = {argv[1]};
  ff7r::Dxc reflection;
  std::string error;
  if (!reflection.Initialize(dirs, 1, &error)) {
    std::fprintf(stderr, "reflection: %s\n", error.c_str());
    return 2;
  }
  const std::filesystem::path captures = argv[2];
  const std::set<std::string> radial = {"shader3996", "shader3990", "shader80778"};
  std::vector<ff7rt::lamps::Lamp> kalm_lamps;
  for (const char* frame : {"lights_f8775", "lights_f7739"}) {
    const std::filesystem::path folder = captures / frame;
    std::ifstream expected(folder / "expected.txt");
    std::string line;
    uint32_t draws = 0, taken = 0, parsed = 0, sun_lamps = 0;
    std::vector<ff7rt::lamps::Lamp> lamps;
    std::set<std::string> taken_shaders, refused_shaders;
    while (std::getline(expected, line)) {
      std::istringstream in(line);
      uint32_t eid = 0;
      std::string vs, ps;
      float v[13] = {};  // position, inverse radius, colour, direction, spot angles x y, source radius
      in >> eid >> vs >> ps;
      for (float& x : v) in >> x;
      if (!in) continue;
      ++draws;
      // The bytes as bound, parsed, against RenderDoc's reading.
      const std::vector<char> bytes = Read(folder / ("uniforms_e" + std::to_string(eid) + ".bin"));
      ff7rt::lamps::GameUniforms u = {};
      if (bytes.size() == sizeof(u)) memcpy(&u, bytes.data(), sizeof(u));
      const float ours[13] = {u.position[0],    u.position[1],    u.position[2],  u.inv_radius,   u.color[0],
                              u.color[1],       u.color[2],       u.direction[0], u.direction[1], u.direction[2],
                              u.spot_angles[0], u.spot_angles[1], u.source_radius};
      bool same = bytes.size() == sizeof(u);
      for (int i = 0; i < 13; ++i) same = same && (ours[i] == v[i] || (ours[i] == 0 && v[i] == 0));
      parsed += same;
      Check(same, std::string(frame) + " " + std::to_string(eid) + ": the bytes do not parse to RenderDoc's reading");
      // The draw's recognition.
      const std::vector<char> vs_code = Read(folder / ("vs_" + vs + ".bin")),
                              ps_code = Read(folder / ("ps_" + ps + ".bin"));
      ff7r::Binding binding;
      std::string why;
      const bool local = ff7rt::MatchesLocalLight(reflection, vs_code.data(), vs_code.size(), ps_code.data(),
                                                  ps_code.size(), &binding, &why);
      const bool want = radial.count(ps) != 0;
      Check(local == want, std::string(frame) + " " + std::to_string(eid) + " (" + ps +
                               "): " + (local ? "taken" : "refused (" + why + ")") + ", expected " +
                               (want ? "taken" : "refused"));
      (local ? taken_shaders : refused_shaders).insert(ps + (local ? "" : " (" + why + ")"));
      if (!local) {
        ff7rt::lamps::Lamp unused;
        if (u.inv_radius == 0) sun_lamps += ff7rt::lamps::FromUniforms(u, &unused);
        continue;
      }
      ++taken;
      Check(binding.reg == 2 && binding.space == 0, std::string(frame) + ": the uniforms not at b2");
      ff7rt::lamps::Lamp lamp;
      Check(ff7rt::lamps::FromUniforms(u, &lamp), std::string(frame) + " " + std::to_string(eid) + ": no lamp");
      bool known = false;
      for (const auto& l : lamps) known = known || ff7rt::lamps::SameLight(l, lamp);
      if (!known) lamps.push_back(lamp);
    }
    std::printf("%s: %u light draws, their bytes as RenderDoc reads them on %u; taken as local lights %u (", frame,
                draws, parsed, taken);
    for (const auto& s : taken_shaders) std::printf(" %s", s.c_str());
    std::printf(" ), refused:");
    for (const auto& s : refused_shaders) std::printf(" %s;", s.c_str());
    std::printf(" %zu lamps; the sun's draws made %u\n", lamps.size(), sun_lamps);
    Check(draws > 0 && parsed == draws, std::string(frame) + ": not every draw's bytes parse as RenderDoc reads them");
    Check(sun_lamps == 0, std::string(frame) + ": the sun's uniforms made a lamp");
    const size_t want_lamps = std::string(frame) == "lights_f8775" ? 7 : 18;
    Check(lamps.size() == want_lamps,
          std::string(frame) + ": " + std::to_string(lamps.size()) + " lamps, not " + std::to_string(want_lamps));
    if (std::string(frame) == "lights_f8775") kalm_lamps = lamps;
  }

  // The kept list on Kalm's view (its View at the base pass) and lamps.
  const std::vector<char> view = Read(captures / "meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin");
  if (view.size() < FF7RT_VIEW_STATE_FRAME_INDEX || kalm_lamps.size() != 7) {
    std::printf("FAILED: Kalm's View or lamps missing\n");
    return 1;
  }
  float clip[16], pre[3], translated_camera[3], camera[3];
  memcpy(clip, view.data(), sizeof(clip));  // View_TranslatedWorldToClip, +0
  memcpy(pre, view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
  memcpy(translated_camera, view.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
  for (int a = 0; a < 3; ++a) camera[a] = translated_camera[a] - pre[a];
  const auto in_view = [&](const float m[16], const ff7rt::lamps::Lamp& l) {
    float c[3], r = 0;
    ff7rt::lamps::CullSphere(l, c, &r);
    return ff7rt::lamps::SphereInView(m, pre, c, r);
  };
  float behind[16];
  Turned(clip, translated_camera, 180, behind);
  uint32_t seen = 0, seen_behind = 0;
  for (const auto& l : kalm_lamps) {
    seen += in_view(clip, l);
    seen_behind += in_view(behind, l);
  }
  std::printf(
      "Kalm's 7 lamps, all drawn by the game: %u meet its view's frustum by our test (a spot's cone sphere), "
      "%u the view turned 180 degrees\n",
      seen, seen_behind);
  Check(seen == 7, "a lamp the game drew is out of its view by our test");
  ff7rt::lamps::Settings settings;
  settings.max_kept = 64;  // the rules past the cap, as they were written for the cap before the grid
  // The rules before build 47 (its own checks below): no fades, 30 s out of view, no margin at the cap; in view by
  // our whole sphere (sure_share's own checks further below).
  settings.sure_share = 0;
  settings.fade_seconds = 0;
  settings.keep_seconds = 30;
  settings.keep_margin = 0;
  ff7rt::lamps::KeptList list;
  // Drawn: all kept, a lamp drawn twice once.
  std::vector<ff7rt::lamps::Lamp> drawn = kalm_lamps;
  drawn.push_back(kalm_lamps[0]);
  list.Update(drawn, clip, pre, camera, 0.0, settings);
  Check(list.lamps().size() == 7 && list.stats().drawn == 7, "the drawn lamps are not kept once each");
  // One in view no longer drawn: kept after the first update (forgiven), dropped after the second.
  drawn.assign(kalm_lamps.begin() + 1, kalm_lamps.end());
  list.Update(drawn, clip, pre, camera, 0.1, settings);
  const size_t after_one = list.lamps().size();
  list.Update(drawn, clip, pre, camera, 0.2, settings);
  std::printf("a lamp in view no longer drawn: kept %zu after one update, %zu after two (dropped in view %u)\n",
              after_one, list.lamps().size(), list.stats().dropped_in_view);
  Check(after_one == 7 && list.lamps().size() == 6 && list.stats().dropped_in_view == 1,
        "a lamp in view the game no longer draws is not dropped after two updates");
  // The view turned away: nothing drawn; those out of the turned view kept, those still in it dropped after two.
  list.Clear();
  list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  std::vector<ff7rt::lamps::Lamp> none;
  list.Update(none, behind, pre, camera, 1.0, settings);
  list.Update(none, behind, pre, camera, 2.0, settings);
  const size_t kept_turned = list.lamps().size();
  std::printf("the view turned 180 degrees, nothing drawn: %zu kept (%u of the 7 still meet the turned view)\n",
              kept_turned, seen_behind);
  Check(kept_turned == 7 - seen_behind, "the lamps out of the turned view are not kept, or those in it not dropped");
  // 30 s after the last draw: dropped.
  list.Update(none, behind, pre, camera, 29.0, settings);
  const size_t at_29 = list.lamps().size();
  list.Update(none, behind, pre, camera, 30.5, settings);
  std::printf("out of view: %zu kept 29 s after their last draw, %zu after 30.5 s (dropped as old %u)\n", at_29,
              list.lamps().size(), list.stats().dropped_old);
  Check(at_29 == kept_turned && list.lamps().empty(), "lamps out of view are not dropped 30 s after their last draw");
  // Beyond the reach: the camera moved 300 m away, the view turned so none is in it.
  list.Clear();
  list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  const float far_camera[3] = {camera[0] + 30000, camera[1], camera[2]};
  float far_pre[3] = {pre[0] - 30000, pre[1], pre[2]};  // translated = world + pre: the far camera at the same spot
  list.Update(none, behind, far_pre, far_camera, 1.0, settings);
  std::printf("the camera 300 m away: %zu kept (dropped beyond the reach %u, in view %u)\n", list.lamps().size(),
              list.stats().dropped_far, list.stats().dropped_in_view);
  Check(list.lamps().empty() && list.stats().dropped_far + list.stats().dropped_in_view == 7,
        "lamps beyond the coarsest cascade's reach are kept");
  // Past 64: the nearest 64 kept.
  std::vector<ff7rt::lamps::Lamp> many;
  for (int i = 0; i < 70; ++i) {
    ff7rt::lamps::Lamp l = kalm_lamps[0];
    l.position[0] = camera[0] + 100.0f * (i + 1);
    l.position[1] = camera[1];
    l.position[2] = camera[2];
    many.push_back(l);
  }
  list.Clear();
  list.Update(many, clip, pre, camera, 0.0, settings);
  const bool nearest = list.lamps().size() == 64 &&
                       std::fabs(list.lamps().front().position[0] - (camera[0] + 100)) < 1 &&
                       std::fabs(list.lamps().back().position[0] - (camera[0] + 6400)) < 1;
  std::printf("70 lamps drawn: %zu kept (left out %u), the nearest first: %s\n", list.lamps().size(), list.stats().over,
              nearest ? "yes" : "NO");
  Check(nearest && list.stats().over == 6, "past 64 lamps the nearest are not the ones kept");

  // Lamps build 4's marks.
  const auto marked_count = [](const std::vector<ff7rt::lamps::Lamp>& v) {
    uint32_t n = 0;
    for (const auto& l : v) n += l.marked != 0;
    return n;
  };
  const auto coloured = [](const ff7rt::lamps::Lamp& l) { return l.color[0] > 0 || l.color[1] > 0 || l.color[2] > 0; };
  list.Clear();
  list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  const uint32_t new_marked = marked_count(list.lamps());
  for (uint32_t i = 1; i < settings.mark_updates; ++i) list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  const uint32_t last_marked = marked_count(list.lamps());
  list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  const uint32_t after_marks = marked_count(list.lamps());
  std::printf("new lamps: %u of 7 marked, %u still on their %u-th update, %u after it\n", new_marked, last_marked,
              settings.mark_updates, after_marks);
  Check(new_marked == 7 && last_marked == 7 && after_marks == 0,
        "a new lamp is not marked for mark_updates updates, then unmarked");
  // One gone (in view, no longer drawn): given on with no colour, marked, mark_updates updates, then not at all.
  drawn.assign(kalm_lamps.begin() + 1, kalm_lamps.end());
  list.Update(drawn, clip, pre, camera, 0.0, settings);
  list.Update(drawn, clip, pre, camera, 0.0, settings);  // dropped on the second miss
  const std::vector<ff7rt::lamps::Lamp> given_gone = list.given();
  const bool gone_given = given_gone.size() == 7 && list.lamps().size() == 6 && !coloured(given_gone.back()) &&
                          given_gone.back().marked != 0 && ff7rt::lamps::SameLight(given_gone.back(), kalm_lamps[0]);
  for (uint32_t i = 1; i < settings.mark_updates; ++i) list.Update(drawn, clip, pre, camera, 0.0, settings);
  const size_t given_last = list.given().size();
  list.Update(drawn, clip, pre, camera, 0.0, settings);
  const size_t given_after = list.given().size();
  std::printf("a lamp gone: given %s; %zu given on the %u-th update since, %zu after it (%u gone)\n",
              gone_given ? "with no colour, marked" : "WRONG", given_last, settings.mark_updates, given_after,
              list.stats().gone);
  Check(gone_given && given_last == 7 && given_after == 6 && list.stats().gone == 0,
        "a lamp gone is not given with no colour and marked for mark_updates updates, then left out");
  // Gone and drawn again: given once, with its colour, marked.
  list.Update(drawn, clip, pre, camera, 0.0, settings);
  list.Update(drawn, clip, pre, camera, 0.0, settings);
  list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  uint32_t copies = 0;
  bool back_marked = false, back_coloured = false;
  for (const auto& l : list.given())
    if (ff7rt::lamps::SameLight(l, kalm_lamps[0])) {
      ++copies;
      back_marked = l.marked != 0;
      back_coloured = coloured(l);
    }
  std::printf("a lamp gone and drawn again: given %u time(s), %s, %s\n", copies,
              back_coloured ? "coloured" : "NO COLOUR", back_marked ? "marked" : "NOT MARKED");
  Check(copies == 1 && back_coloured && back_marked, "a lamp gone and drawn again is not given once, coloured, marked");
  // A change of colour: past 2% marks it again, within it not.
  for (uint32_t i = 0; i <= settings.mark_updates; ++i) list.Update(kalm_lamps, clip, pre, camera, 0.0, settings);
  std::vector<ff7rt::lamps::Lamp> dimmer = kalm_lamps;
  for (float& c : dimmer[1].color) c *= 0.99f;
  list.Update(dimmer, clip, pre, camera, 0.0, settings);
  const uint32_t small_change = marked_count(list.lamps());
  for (float& c : dimmer[1].color) c *= 0.95f;
  list.Update(dimmer, clip, pre, camera, 0.0, settings);
  const uint32_t large_change = marked_count(list.lamps());
  std::printf("a lamp's colour 1%% dimmer: %u marked; 5%% dimmer again: %u marked\n", small_change, large_change);
  Check(small_change == 0 && large_change == 1, "a change of a lamp's colour does not mark it past 2% alone");

  // Lamps build 5: past the cap (session 44's bar, 237 lamps drawn): a lamp new and past it never lit the probes and
  // is not gone; a kept lamp pushed past it by a nearer one is gone, and stays gone while it is drawn past the cap,
  // its mark running out as any gone lamp's.
  std::vector<ff7rt::lamps::Lamp> bar;
  for (int i = 0; i < 100; ++i) {
    ff7rt::lamps::Lamp l = kalm_lamps[0];
    l.position[0] = camera[0] + 100.0f * (i + 1);
    l.position[1] = camera[1];
    l.position[2] = camera[2];
    bar.push_back(l);
  }
  list.Clear();
  uint32_t most_gone = 0;
  size_t most_given = 0;
  for (uint32_t i = 0; i <= settings.mark_updates; ++i) {
    list.Update(bar, clip, pre, camera, 0.0, settings);
    most_gone = std::max(most_gone, list.stats().gone);
    most_given = std::max(most_given, list.given().size());
  }
  std::printf("100 lamps drawn every update, %u updates: at most %u gone and %zu given; then %u left out, %u marked\n",
              settings.mark_updates + 1, most_gone, most_given, list.stats().over, marked_count(list.given()));
  Check(most_gone == 0 && most_given == 64 && list.stats().over == 36 && marked_count(list.given()) == 0,
        "lamps new and past the cap count as gone, or the kept ones' marks do not run out");
  std::vector<ff7rt::lamps::Lamp> bar_nearer = bar;
  ff7rt::lamps::Lamp nearer = kalm_lamps[0];
  nearer.position[0] = camera[0] + 50.0f;
  nearer.position[1] = camera[1];
  nearer.position[2] = camera[2];
  bar_nearer.push_back(nearer);
  const ff7rt::lamps::Lamp pushed = bar[63];
  list.Update(bar_nearer, clip, pre, camera, 0.0, settings);
  const auto given_as = [&](const ff7rt::lamps::Lamp& want, bool* is_coloured, bool* is_marked) {
    uint32_t n = 0;
    for (const auto& l : list.given())
      if (ff7rt::lamps::SameLight(l, want)) {
        ++n;
        *is_coloured = coloured(l);
        *is_marked = l.marked != 0;
      }
    return n;
  };
  bool pushed_coloured = true, pushed_marked = false;
  const uint32_t pushed_copies = given_as(pushed, &pushed_coloured, &pushed_marked);
  const bool pushed_gone =
      pushed_copies == 1 && !pushed_coloured && pushed_marked && list.given().size() == 65 && list.stats().gone == 1;
  for (uint32_t i = 1; i < settings.mark_updates; ++i) list.Update(bar_nearer, clip, pre, camera, 0.0, settings);
  const size_t pushed_last = list.given().size();
  list.Update(bar_nearer, clip, pre, camera, 0.0, settings);
  const size_t pushed_after = list.given().size();
  std::printf(
      "a kept lamp pushed past the cap by a nearer one: given %s; drawn on past the cap, %zu given on the %u-th "
      "update since, %zu after it (%u gone)\n",
      pushed_gone ? "with no colour, marked" : "WRONG", pushed_last, settings.mark_updates, pushed_after,
      list.stats().gone);
  Check(pushed_gone && pushed_last == 65 && pushed_after == 64 && list.stats().gone == 0,
        "a kept lamp pushed past the cap is not gone for mark_updates updates, then left out");

  // Build 47: the lamps fade in and out (docs/plan.md, "Build 47"), on the default settings (fade_seconds 1 s,
  // keep_seconds 300, keep_margin 10 m), 40 updates a second.
  // (Build 47's own rules: every lamp fading in whatever the view, in view by our whole sphere. The lamps that come
  // with the view have their checks after these.)
  ff7rt::lamps::Settings fading;
  fading.sure_share = 0;
  const double tick = 0.025;
  const float most_change = static_cast<float>(1.5 * tick / fading.fade_seconds) + 1e-4f;  // the smoothstep's steepest
  // A lamp's share of its colour in what the list gives (0: given with no colour, or not given), how often it is given
  // and whether marked.
  const auto share_of = [&](const ff7rt::lamps::Lamp& want, uint32_t* given_copies, bool* given_marked) {
    float share = 0;
    uint32_t n = 0;
    for (const auto& l : list.given())
      if (ff7rt::lamps::SameLight(l, want)) {
        ++n;
        for (int c = 0; c < 3; ++c)
          if (want.color[c] > 0) share = std::max(share, l.color[c] / want.color[c]);
        if (given_marked) *given_marked = l.marked != 0;
      }
    if (given_copies) *given_copies = n;
    return share;
  };
  // A new lamp: no colour at its first update, the game's after fade_seconds, never down between.
  double now = 0;
  list.Clear();
  list.Update(kalm_lamps, clip, pre, camera, now, fading);
  const float first_share = share_of(kalm_lamps[0], nullptr, nullptr);
  const uint32_t first_fading_in = list.stats().fading_in;
  float previous = first_share;
  bool rose_only = true, rose_gently = true;
  for (int i = 0; i < 40; ++i) {
    list.Update(kalm_lamps, clip, pre, camera, now += tick, fading);
    const float s = share_of(kalm_lamps[0], nullptr, nullptr);
    rose_only = rose_only && s + 1e-6f >= previous;
    rose_gently = rose_gently && s - previous <= most_change;
    previous = s;
  }
  const float at_fade = previous;
  list.Update(kalm_lamps, clip, pre, camera, now += tick, fading);
  const float past_fade = share_of(kalm_lamps[0], nullptr, nullptr);
  std::printf(
      "build 47, a new lamp: %.3f of its colour at its first update (%u of 7 fading in), %.4f after %.0f s, "
      "%.4f an update later; never down: %s, no step past %.4f: %s\n",
      first_share, first_fading_in, at_fade, fading.fade_seconds, past_fade, rose_only ? "yes" : "NO", most_change,
      rose_gently ? "yes" : "NO");
  Check(first_share == 0 && first_fading_in == 7 && std::fabs(at_fade - 1) < 1e-3f && past_fade == 1 &&
            list.stats().fading_in == 0 && rose_only && rose_gently,
        "a new lamp's light does not come in from nothing to the game's over fade_seconds");
  // One dropped in view: given with its colour falling to 0 over fade_seconds, then gone (no colour, marked) for
  // mark_updates updates, then out.
  drawn.assign(kalm_lamps.begin() + 1, kalm_lamps.end());
  list.Update(drawn, clip, pre, camera, now += tick, fading);  // one miss: kept
  const float after_miss = share_of(kalm_lamps[0], nullptr, nullptr);
  uint32_t phase = 0, coloured_updates = 0, gone_updates = 0, drop_dropped = 0, drop_fading_out = 0;
  bool in_order = true, fell_only = true, fell_gently = true, marked_all = true, once = true;
  float first_out = 0;
  previous = after_miss;
  for (uint32_t i = 0; i < 45 + fading.mark_updates; ++i) {
    list.Update(drawn, clip, pre, camera, now += tick, fading);
    if (i == 0) {
      drop_dropped = list.stats().dropped_in_view;
      drop_fading_out = list.stats().fading_out;
    }
    uint32_t n = 0;
    bool m = false;
    const float s = share_of(kalm_lamps[0], &n, &m);
    if (i == 0) first_out = s;
    fell_only = fell_only && s <= previous + 1e-6f;
    fell_gently = fell_gently && previous - s <= most_change;
    previous = s;
    once = once && n <= 1;
    const uint32_t now_phase = n == 0 ? 2 : s > 0 ? 0 : 1;
    in_order = in_order && now_phase >= phase;
    phase = now_phase;
    if (n == 1) marked_all = marked_all && m;
    coloured_updates += now_phase == 0;
    gone_updates += now_phase == 1;
  }
  std::printf(
      "a lamp dropped in view: %.3f of its colour after one miss, %.4f on the drop (dropped in view %u, %u "
      "fading out); given coloured %u updates, falling only: %s, no step past %.4f: %s; then gone %u updates "
      "(%u asked), in that order: %s, marked: %s\n",
      after_miss, first_out, drop_dropped, drop_fading_out, coloured_updates, fell_only ? "yes" : "NO", most_change,
      fell_gently ? "yes" : "NO", gone_updates, fading.mark_updates, in_order ? "yes" : "NO",
      marked_all ? "yes" : "NO");
  Check(after_miss == 1 && first_out < 1 && first_out > 0.99f && drop_dropped == 1 && drop_fading_out == 1 &&
            coloured_updates >= 39 && coloured_updates <= 40 && gone_updates == fading.mark_updates && phase == 2 &&
            in_order && fell_only && fell_gently && marked_all && once,
        "a lamp dropped in view does not fade out over fade_seconds, then go as gone for mark_updates updates");
  // One drawn again half-way out: back from its half, given once, marked, rising to the game's.
  list.Clear();
  now = 0;
  list.Update(kalm_lamps, clip, pre, camera, now, fading);
  for (int i = 0; i < 41; ++i) list.Update(kalm_lamps, clip, pre, camera, now += tick, fading);
  for (int i = 0; i < 21; ++i) list.Update(drawn, clip, pre, camera, now += tick, fading);  // a miss, then 20 fading
  const float half_out = share_of(kalm_lamps[0], nullptr, nullptr);
  list.Update(kalm_lamps, clip, pre, camera, now += tick, fading);
  uint32_t back_copies = 0;
  bool back_is_marked = false;
  const float back_share = share_of(kalm_lamps[0], &back_copies, &back_is_marked);
  const size_t back_kept = list.lamps().size();
  previous = back_share;
  rose_only = true;
  for (int i = 0; i < 25; ++i) {
    list.Update(kalm_lamps, clip, pre, camera, now += tick, fading);
    const float s = share_of(kalm_lamps[0], &back_copies, nullptr);
    rose_only = rose_only && s + 1e-6f >= previous && s - previous <= most_change && back_copies == 1;
    previous = s;
  }
  std::printf(
      "a lamp drawn again half-way out: %.3f of its colour before, %.3f back (given %u time(s), %s, %zu kept), "
      "%.4f 25 updates on, rising only: %s\n",
      half_out, back_share, back_copies, back_is_marked ? "marked" : "NOT MARKED", back_kept, previous,
      rose_only ? "yes" : "NO");
  Check(half_out > 0.45f && half_out < 0.55f && back_share > half_out && back_share - half_out <= most_change &&
            back_copies == 1 && back_is_marked && back_kept == 7 && previous == 1 && rose_only,
        "a lamp drawn again half-way out does not come back from its half");
  // Out of view: kept 299 s after its last draw, fading out from 300 s.
  list.Clear();
  now = 0;
  list.Update(kalm_lamps, clip, pre, camera, now, fading);
  for (int i = 0; i < 41; ++i) list.Update(kalm_lamps, clip, pre, camera, now += tick, fading);
  const double last_draw = now;
  list.Update(none, behind, pre, camera, now += tick, fading);
  list.Update(none, behind, pre, camera, now += tick, fading);
  list.Update(none, behind, pre, camera, last_draw + 299, fading);
  const size_t kept_299 = list.lamps().size();
  list.Update(none, behind, pre, camera, last_draw + 299.975, fading);
  const size_t kept_300 = list.lamps().size();
  list.Update(none, behind, pre, camera, last_draw + 300.025, fading);
  uint32_t going_old = 0, full_old = 0;
  for (const auto& l : kalm_lamps)
    if (!in_view(behind, l)) {
      bool m = false;
      const float s = share_of(l, nullptr, &m);
      going_old += s > 0 && s < 1 && m;
      full_old += s == 1;
    }
  const size_t kept_after = list.lamps().size();
  const uint32_t old_dropped = list.stats().dropped_old, old_fading = list.stats().fading_out;
  for (int i = 0; i < 44; ++i) list.Update(none, behind, pre, camera, last_draw + 300.025 + (i + 1) * tick, fading);
  uint32_t still_lit = 0;
  for (const auto& l : kalm_lamps) still_lit += share_of(l, nullptr, nullptr) > 0;
  std::printf(
      "out of view (%zu of 7): %zu kept 299 s after their last draw, %zu at 299.975 s; at 300.025 s %zu kept, "
      "%u dropped as old, %u fading out (%u given part-lit and marked); %u still lit 1.1 s later\n",
      7 - static_cast<size_t>(seen_behind), kept_299, kept_300, kept_after, old_dropped, old_fading, going_old,
      still_lit);
  Check(kept_299 == 7 - seen_behind && kept_300 == kept_299 && kept_after == 0 && old_dropped == kept_299 &&
            old_fading == kept_299 && going_old == kept_299 && full_old == 0 && still_lit == 0,
        "lamps out of view are not kept 300 s, then faded out");
  // Past the cap (64 here): a kept lamp kept against a new one 5 m nearer; pushed out by one 20 m nearer, fading on
  // while the game draws it past the cap (never stuck half-way).
  ff7rt::lamps::Settings capped = fading;
  capped.max_kept = 64;
  const std::vector<ff7rt::lamps::Lamp> bar64(bar.begin(), bar.begin() + 64);
  const ff7rt::lamps::Lamp edge = bar64.back();
  const auto with_one_at = [&](float cm) {
    std::vector<ff7rt::lamps::Lamp> v = bar64;
    ff7rt::lamps::Lamp l = kalm_lamps[0];
    l.position[0] = camera[0] + cm;
    l.position[1] = camera[1] + 50;  // beside the bar's lamps, not one of them (5,900 and 4,400 cm are bar lamps)
    l.position[2] = camera[2];
    v.push_back(l);
    return v;
  };
  list.Clear();
  now = 0;
  list.Update(bar64, clip, pre, camera, now, capped);
  for (int i = 0; i < 41; ++i) list.Update(bar64, clip, pre, camera, now += tick, capped);
  const std::vector<ff7rt::lamps::Lamp> bar_5m = with_one_at(6400 - 500);
  uint32_t near5_given = 0;
  bool edge_full = true;
  for (int i = 0; i < 41; ++i) {
    list.Update(bar_5m, clip, pre, camera, now += tick, capped);
    uint32_t n = 0;
    share_of(bar_5m.back(), &n, nullptr);
    near5_given += n;
    edge_full = edge_full && share_of(edge, nullptr, nullptr) == 1 && list.stats().over == 1;
  }
  const std::vector<ff7rt::lamps::Lamp> bar_20m = with_one_at(6400 - 2000);
  list.Update(bar_20m, clip, pre, camera, now += tick, capped);
  bool edge_marked = false;
  uint32_t edge_copies = 0;
  const float edge_first = share_of(edge, &edge_copies, &edge_marked);
  bool edge_kept = false;
  for (const auto& l : list.lamps()) edge_kept = edge_kept || ff7rt::lamps::SameLight(l, edge);
  const uint32_t edge_fading = list.stats().fading_out;
  const float near20_first = share_of(bar_20m.back(), nullptr, nullptr);
  previous = edge_first;
  fell_only = true;
  uint32_t edge_lit = 1;
  for (int i = 0; i < 45; ++i) {
    list.Update(bar_20m, clip, pre, camera, now += tick, capped);
    const float s = share_of(edge, nullptr, nullptr);
    fell_only = fell_only && s <= previous + 1e-6f && previous - s <= most_change;
    edge_lit += s > 0;
    previous = s;
  }
  const float near20_after = share_of(bar_20m.back(), nullptr, nullptr);
  std::printf(
      "past the cap: a new lamp 5 m nearer than the farthest kept given %u times in 41 updates, the kept one "
      "full throughout: %s; one 20 m nearer: the farthest %s, given %.4f of its colour (%s, %u fading out), the "
      "new one %.4f; drawn on past the cap, the farthest lit %u updates, falling only: %s, then %.3f; the new one "
      "%.3f\n",
      near5_given, edge_full ? "yes" : "NO", edge_kept ? "STILL KEPT" : "left out", edge_first,
      edge_marked ? "marked" : "NOT MARKED", edge_fading, near20_first, edge_lit, fell_only ? "yes" : "NO", previous,
      near20_after);
  Check(near5_given == 0 && edge_full, "a kept lamp at the cap yields to a new one less than keep_margin nearer");
  Check(!edge_kept && edge_copies == 1 && edge_first < 1 && edge_first > 0.99f && edge_marked && edge_fading == 1 &&
            near20_first > 0 && near20_first < 0.01f && edge_lit >= 39 && edge_lit <= 41 && fell_only &&
            previous == 0 && near20_after == 1,
        "a kept lamp pushed past the cap by one keep_margin nearer does not fade out, or sticks half-way");
  // The lamps that come with the view (Settings::sure_share, the default rules from here on; 2026-12-09: the first
  // look down the ship's hall brought 214 lamps, and the hall's light with them, in over a second).
  const ff7rt::lamps::Settings coming;
  // Whether a lamp's sphere shrunk to `share` of its radius meets a view.
  const auto in_view_by = [&](const float m[16], const ff7rt::lamps::Lamp& l, float share) {
    float c[3], r = 0;
    ff7rt::lamps::CullSphere(l, c, &r);
    return ff7rt::lamps::SphereInView(m, pre, c, share * r);
  };
  std::vector<size_t> sure;  // Kalm's lamps surely in its view
  for (size_t i = 0; i < kalm_lamps.size(); ++i)
    if (in_view_by(clip, kalm_lamps[i], coming.sure_share)) sure.push_back(i);
  std::printf("Kalm's 7 lamps: %zu surely in its view (a sphere %.1f of ours meets it)\n", sure.size(),
              coming.sure_share);
  if (sure.size() < 3) {
    std::printf("FAILED: fewer than 3 of Kalm's lamps surely in its view (the checks below need 3)\n");
    return 1;
  }
  const ff7rt::lamps::Lamp& lamp_a = kalm_lamps[sure[0]];
  const ff7rt::lamps::Lamp& lamp_b = kalm_lamps[sure[1]];
  const ff7rt::lamps::Lamp& lamp_c = kalm_lamps[sure[2]];
  // Kalm's lamps but those named.
  const auto all_but = [&](std::initializer_list<const ff7rt::lamps::Lamp*> out) {
    std::vector<ff7rt::lamps::Lamp> v;
    for (const auto& l : kalm_lamps)
      if (std::none_of(out.begin(), out.end(), [&](const ff7rt::lamps::Lamp* o) { return o == &l; })) v.push_back(l);
    return v;
  };
  // A first view's lamps: whole at once.
  list.Clear();
  now = 0;
  list.Update(kalm_lamps, clip, pre, camera, now, coming);
  uint32_t first_whole = 0;
  for (const auto& l : kalm_lamps) first_whole += share_of(l, nullptr, nullptr) == 1;
  const uint32_t first_view_fading = list.stats().fading_in;
  std::printf("a first view: %u of 7 lamps whole at its first update, %u fading in\n", first_whole, first_view_fading);
  Check(first_whole == 7 && first_view_fading == 0, "a first view's lamps are not there at once");
  // One the game brings on within the view (it was surely in the view before): in over fade_seconds; and one going
  // that the game draws again there: back from where its fade is.
  const std::vector<ff7rt::lamps::Lamp> without_a = all_but({&lamp_a});
  list.Clear();
  now = 0;
  list.Update(without_a, clip, pre, camera, now, coming);
  list.Update(without_a, clip, pre, camera, now += tick, coming);
  list.Update(kalm_lamps, clip, pre, camera, now += tick, coming);
  const float on_first = share_of(lamp_a, nullptr, nullptr);
  bool others_whole = true;
  for (const auto& l : without_a) others_whole = others_whole && share_of(l, nullptr, nullptr) == 1;
  previous = on_first;
  rose_only = true;
  rose_gently = on_first <= most_change;
  for (int i = 0; i < 40; ++i) {
    list.Update(kalm_lamps, clip, pre, camera, now += tick, coming);
    const float s = share_of(lamp_a, nullptr, nullptr);
    rose_only = rose_only && s + 1e-6f >= previous;
    rose_gently = rose_gently && s - previous <= most_change;
    previous = s;
  }
  const float on_after = previous;
  for (int i = 0; i < 21; ++i) list.Update(without_a, clip, pre, camera, now += tick, coming);  // a miss, 20 fading
  const float sure_half = share_of(lamp_a, nullptr, nullptr);
  list.Update(kalm_lamps, clip, pre, camera, now += tick, coming);
  const float sure_back = share_of(lamp_a, nullptr, nullptr);
  std::printf(
      "a lamp the game brings on within the view: %.4f of its colour at its first update (the others whole: "
      "%s), %.4f a second on, rising only: %s, no step past %.4f: %s; no longer drawn, %.3f after a miss and "
      "20 updates, %.3f when drawn again\n",
      on_first, others_whole ? "yes" : "NO", on_after, rose_only ? "yes" : "NO", most_change,
      rose_gently ? "yes" : "NO", sure_half, sure_back);
  Check(on_first > 0 && on_first < 0.01f && others_whole && on_after == 1 && rose_only && rose_gently,
        "a lamp the game brings on within the view does not come in over fade_seconds");
  Check(sure_half > 0.45f && sure_half < 0.55f && sure_back > sure_half && sure_back - sure_half <= most_change,
        "a lamp going that the game draws again within the view does not come back from where its fade is");
  // A turn of the view, 3 degrees an update, from 180 degrees round to Kalm's and back, the game drawing a lamp while
  // a sphere `bound` of ours meets the view (1: ours; 0.6: a tighter bound of its own): every lamp the turn brings
  // whole at once, none ever given part-lit, none dropped at the picture's edge.
  struct TurnResult {
    uint32_t came = 0, part_lit = 0, dropped = 0, whole_at_kalm = 0;
    size_t drawn_at_kalm = 0;
  };
  const auto turn = [&](float bound, const ff7rt::lamps::Settings& rule) {
    TurnResult r;
    list.Clear();
    double t = 0;
    std::vector<uint8_t> lit(kalm_lamps.size(), 0);
    for (int step = 0; step <= 120; ++step, t += tick) {
      const int degrees = step <= 60 ? 180 - 3 * step : 3 * (step - 60);
      float m[16];
      Turned(clip, translated_camera, static_cast<float>(degrees), m);
      std::vector<ff7rt::lamps::Lamp> d;
      for (const auto& l : kalm_lamps)
        if (in_view_by(m, l, bound)) d.push_back(l);
      list.Update(d, m, pre, camera, t, rule);
      r.dropped += list.stats().dropped_in_view;
      for (size_t i = 0; i < kalm_lamps.size(); ++i) {
        const float s = share_of(kalm_lamps[i], nullptr, nullptr);
        r.part_lit += s > 0 && s < 1;
        r.came += step > 0 && s > 0 && !lit[i];
        lit[i] = lit[i] || s > 0;
      }
      if (step == 60) {
        r.drawn_at_kalm = d.size();
        for (const auto& l : d) r.whole_at_kalm += share_of(l, nullptr, nullptr) == 1;
      }
    }
    return r;
  };
  const TurnResult turn_ours = turn(1.0f, coming), turn_tight = turn(0.6f, coming), turn_47 = turn(0.6f, fading);
  std::printf(
      "a turn of the view to Kalm's and back, the game's bound ours: %u lamps came, %u times one was given "
      "part-lit, %u dropped in view, %u of the %zu drawn at Kalm's view whole; its bound 0.6 of ours: %u came, "
      "%u part-lit, %u dropped, %u of %zu whole; that by build 47's rules: %u part-lit, %u dropped\n",
      turn_ours.came, turn_ours.part_lit, turn_ours.dropped, turn_ours.whole_at_kalm, turn_ours.drawn_at_kalm,
      turn_tight.came, turn_tight.part_lit, turn_tight.dropped, turn_tight.whole_at_kalm, turn_tight.drawn_at_kalm,
      turn_47.part_lit, turn_47.dropped);
  Check(turn_ours.came >= 3 && turn_ours.part_lit == 0 && turn_ours.dropped == 0 && turn_ours.drawn_at_kalm == 7 &&
            turn_ours.whole_at_kalm == 7,
        "a turn of the view does not bring its lamps whole at once");
  Check(turn_tight.came >= 3 && turn_tight.part_lit == 0 && turn_tight.dropped == 0 &&
            turn_tight.whole_at_kalm == turn_tight.drawn_at_kalm && turn_tight.drawn_at_kalm >= 3,
        "with the game's bound of a lamp tighter than ours a turn fades a lamp in, or drops one at the picture's edge");
  Check(turn_47.part_lit > 0 && turn_47.dropped > 0,
        "the turn does not tell the rules of build 47 from the default ones (the two checks above prove nothing)");
  // One going (300 s out of view) that the view turns back to: whole at once.
  std::vector<ff7rt::lamps::Lamp> behind_drawn;
  for (const auto& l : kalm_lamps)
    if (in_view(behind, l)) behind_drawn.push_back(l);
  list.Clear();
  list.Update(kalm_lamps, clip, pre, camera, 0.0, coming);
  list.Update(behind_drawn, behind, pre, camera, tick, coming);
  list.Update(behind_drawn, behind, pre, camera, 299.0, coming);
  list.Update(behind_drawn, behind, pre, camera, 299.975, coming);
  now = 300.025;
  for (int i = 0; i < 19; ++i, now += tick) list.Update(behind_drawn, behind, pre, camera, now, coming);
  uint32_t turned_from = 0, going_half = 0, back_whole = 0;
  for (const auto& l : kalm_lamps)
    if (!in_view(behind, l)) {
      ++turned_from;
      const float s = share_of(l, nullptr, nullptr);
      going_half += s > 0.45f && s < 0.55f;
    }
  list.Update(kalm_lamps, clip, pre, camera, now, coming);
  for (const auto& l : kalm_lamps)
    if (!in_view(behind, l)) back_whole += share_of(l, nullptr, nullptr) == 1;
  std::printf(
      "lamps going, 300 s out of view (%u of 7): %u half out half a second on; the view turned back to them, "
      "%u whole at once\n",
      turned_from, going_half, back_whole);
  Check(turned_from >= 3 && going_half == turned_from && back_whole == turned_from,
        "a lamp going that the view turns back to is not whole at once");
  // A camera cut (NewView): the lamps it brings whole at once, one surely in the view before too; the fades under way
  // end in it: a lamp coming in is whole, one going is gone (given without colour, marked). Without the cut: none of
  // the three.
  struct CutResult {
    float a = 0, b_before = 0, b = 0, c_before = 0, c = 0;
    uint32_t c_copies = 0;
    bool c_marked = false;
    uint32_t fading_in = 0, fading_out = 0;
  };
  const auto at_cut = [&](bool cut) {
    CutResult r;
    list.Clear();
    double t = 0;
    const std::vector<ff7rt::lamps::Lamp> with_c = all_but({&lamp_a, &lamp_b}), with_bc = all_but({&lamp_a}),
                                          with_b = all_but({&lamp_a, &lamp_c}), with_ab = all_but({&lamp_c});
    for (int i = 0; i < 2; ++i, t += tick) list.Update(with_c, clip, pre, camera, t, coming);
    for (int i = 0; i < 2; ++i, t += tick) list.Update(with_bc, clip, pre, camera, t, coming);  // B comes on
    for (int i = 0; i < 8; ++i, t += tick) list.Update(with_b, clip, pre, camera, t, coming);   // C goes
    r.b_before = share_of(lamp_b, nullptr, nullptr);
    r.c_before = share_of(lamp_c, nullptr, nullptr);
    if (cut) list.NewView();
    list.Update(with_ab, clip, pre, camera, t, coming);  // the next shot: A on, B on, C off
    r.a = share_of(lamp_a, nullptr, nullptr);
    r.b = share_of(lamp_b, nullptr, nullptr);
    r.c = share_of(lamp_c, &r.c_copies, &r.c_marked);
    r.fading_in = list.stats().fading_in;
    r.fading_out = list.stats().fading_out;
    return r;
  };
  const CutResult cut = at_cut(true), no_cut = at_cut(false);
  std::printf(
      "a camera cut: a lamp new in it %.3f of its colour (no cut: %.4f); one coming in, %.3f before, %.3f in "
      "it (no cut: %.3f); one going, %.3f before, %.3f in it, given %u time(s), %s (no cut: %.3f); %u fading "
      "in and %u out after it (no cut: %u and %u)\n",
      cut.a, no_cut.a, cut.b_before, cut.b, no_cut.b, cut.c_before, cut.c, cut.c_copies,
      cut.c_marked ? "marked" : "NOT MARKED", no_cut.c, cut.fading_in, cut.fading_out, no_cut.fading_in,
      no_cut.fading_out);
  Check(cut.a == 1 && cut.b_before > 0 && cut.b_before < 1 && cut.b == 1 && cut.c_before > 0 && cut.c_before < 1 &&
            cut.c == 0 && cut.c_copies == 1 && cut.c_marked && cut.fading_in == 0 && cut.fading_out == 0,
        "a camera cut does not bring its lamps at once and end the fades under way");
  Check(no_cut.a < 0.01f && no_cut.b < 1 && no_cut.c > 0 && no_cut.fading_in == 2 && no_cut.fading_out == 1,
        "without a cut a lamp that comes on in view, one coming in and one going do not keep their fades");

  // A run past a row of 1,200 lamps 50 cm apart along the view, 10 m a second, 40 updates a second: the game draws the
  // lamps in view within 150 m, and from 30 s to 32 s a third of them (session 81: 438 dropped in view at once). No
  // lamp's light changes by more than the smoothstep's steepest step in an update; each given at most once; the given
  // list within kMaxGiven. Twice: by build 47's rules, and by the default ones: the row's lamps come on within the
  // view, so they fade in as before, but for the few the game draws again at 32 s when the camera has half passed
  // them (not surely in the view before: whole at once, as the game lights them again).
  float forward[3] = {clip[3], clip[7], 0};  // the view's depth grows along this (clip w), level
  const float forward_length = std::sqrt(forward[0] * forward[0] + forward[1] * forward[1]);
  forward[0] /= forward_length;
  forward[1] /= forward_length;
  constexpr int kRow = 1200;
  std::vector<ff7rt::lamps::Lamp> row(kRow);
  for (int k = 0; k < kRow; ++k) {
    row[k] = kalm_lamps[0];
    row[k].marked = 0;
    for (int a = 0; a < 3; ++a) row[k].position[a] = camera[a] + forward[a] * (15000.0f + 50.0f * k);
  }
  for (int pass = 0; pass < 2; ++pass) {
    const ff7rt::lamps::Settings& rule = pass == 0 ? fading : coming;
    std::vector<float> last_share(kRow, 0.0f), share(kRow, 0.0f);
    uint32_t jumps = 0, twice = 0, most_kept = 0, most_fading_out = 0, run_dropped_view = 0, run_dropped_far = 0,
             run_over = 0, worst_update = 0, at_edge = 0;
    size_t run_most_given = 0, most_drawn = 0;
    float worst = 0, last_pre[3] = {pre[0], pre[1], pre[2]};
    list.Clear();
    const int run_updates = 90 * 40;
    for (int u = 0; u <= run_updates; ++u) {
      const double t = u * tick;
      float cam[3], cam_pre[3];
      for (int a = 0; a < 3; ++a) {
        cam[a] = camera[a] + forward[a] * static_cast<float>(1000.0 * t);
        cam_pre[a] = pre[a] - (cam[a] - camera[a]);
      }
      const bool drop_third = t >= 30.0 && t < 32.0;
      std::vector<ff7rt::lamps::Lamp> run_drawn;
      for (int k = 0; k < kRow; ++k) {
        if (drop_third && k % 3 != 0) continue;
        float c[3], r = 0;
        ff7rt::lamps::CullSphere(row[k], c, &r);
        const float d[3] = {row[k].position[0] - cam[0], row[k].position[1] - cam[1], row[k].position[2] - cam[2]};
        if (d[0] * d[0] + d[1] * d[1] + d[2] * d[2] <= 15000.0f * 15000.0f &&
            ff7rt::lamps::SphereInView(clip, cam_pre, c, r))
          run_drawn.push_back(row[k]);
      }
      most_drawn = std::max(most_drawn, run_drawn.size());
      list.Update(run_drawn, clip, cam_pre, cam, t, rule);
      const ff7rt::lamps::Stats& s = list.stats();
      most_kept = std::max(most_kept, s.kept);
      most_fading_out = std::max(most_fading_out, s.fading_out);
      run_dropped_view += s.dropped_in_view;
      run_dropped_far += s.dropped_far;
      run_over += s.over;
      run_most_given = std::max(run_most_given, list.given().size());
      std::fill(share.begin(), share.end(), 0.0f);
      std::vector<uint8_t> seen_k(kRow, 0);
      for (const auto& l : list.given()) {
        const float along = (l.position[0] - camera[0]) * forward[0] + (l.position[1] - camera[1]) * forward[1];
        const int k = static_cast<int>(std::lround((along - 15000.0f) / 50.0f));
        if (k < 0 || k >= kRow) continue;
        twice += seen_k[k]++ != 0;
        for (int c = 0; c < 3; ++c)
          if (row[k].color[c] > 0) share[k] = std::max(share[k], l.color[c] / row[k].color[c]);
      }
      for (int k = 0; k < kRow; ++k) {
        if (pass == 1 && last_share[k] == 0 && share[k] == 1) {  // whole at once: only one not surely in the last view
          float c[3], r = 0;
          ff7rt::lamps::CullSphere(row[k], c, &r);
          if (!ff7rt::lamps::SphereInView(clip, last_pre, c, coming.sure_share * r)) {
            ++at_edge;
            continue;
          }
        }
        const float change = std::fabs(share[k] - last_share[k]);
        if (change > worst) {
          worst = change;
          worst_update = static_cast<uint32_t>(u);
        }
        jumps += change > most_change;
      }
      last_share.swap(share);
      memcpy(last_pre, cam_pre, sizeof(last_pre));
    }
    std::printf(
        "a run past %d lamps (%s), %d updates: at most %zu drawn, %u kept, %u fading out and %zu given (of "
        "%u); dropped in view %u, beyond the reach %u, left out past the cap %u; the largest change of a lamp's "
        "light in an update %.4f of its colour (update %u; at most %.4f), %u past it; given twice %u",
        kRow, pass == 0 ? "build 47's rules" : "the default rules", run_updates + 1, most_drawn, most_kept,
        most_fading_out, run_most_given, ff7rt::lamps::kMaxGiven, run_dropped_view, run_dropped_far, run_over, worst,
        worst_update, most_change, jumps, twice);
    if (pass == 1) std::printf("; besides, %u not surely in the view before came whole at once", at_edge);
    std::printf("\n");
    Check(most_kept == std::min<uint32_t>(rule.max_kept, ff7rt::lamps::kMaxLamps) && run_over > 0 &&
              run_dropped_view > 0 && run_dropped_far > 0 && run_most_given <= ff7rt::lamps::kMaxGiven && jumps == 0 &&
              twice == 0,
          pass == 0 ? "on a run past a row of lamps a lamp's light switches, or the given list passes kMaxGiven"
                    : "by the default rules a lamp's light switches on a run past a row of lamps");
    if (pass == 1)
      Check(at_edge >= 1 && at_edge <= 10,
            "on the run no lamp half behind the camera comes whole at once, or more than a handful do");
  }

  // The lamps' world grid, check 1: every lamp that lights a point in the point's cell's list. Build 45: each cell's
  // live lamps (a colour) first and counted in its count's high 16 bits; a grid past kGridMaxEntries coarsened, not
  // dropped. `coarse`: the grid must have been coarsened (and kept).
  const auto check_grid = [&](const std::string& name, const std::vector<ff7rt::lamps::Lamp>& lamps, bool coarse) {
    std::vector<uint8_t> grid;
    ff7rt::lamps::GridStats stats;
    ff7rt::lamps::BuildGrid(lamps.data(), static_cast<uint32_t>(lamps.size()), &grid, &stats);
    float origin[3], inv_cell;
    uint32_t dims[3], entries_at;
    memcpy(origin, grid.data(), 12);
    memcpy(&inv_cell, grid.data() + 12, 4);
    memcpy(dims, grid.data() + 16, 12);
    memcpy(&entries_at, grid.data() + 28, 4);
    const uint32_t cells = dims[0] * dims[1] * dims[2];
    const size_t entries = cells == 0 ? 0 : (grid.size() - entries_at) / 4;
    const auto live = [&](uint32_t i) {
      return lamps[i].color[0] > 0 || lamps[i].color[1] > 0 || lamps[i].color[2] > 0;
    };
    // Every cell: its live lamps first, as many as its high bits say, then the gone ones; the counts sum to the
    // entries.
    uint32_t bad_order = 0, most = 0, most_live = 0;
    size_t summed = 0;
    for (uint32_t k = 0; k < cells; ++k) {
      uint32_t first = 0, packed = 0;
      memcpy(&first, grid.data() + 32 + size_t{k} * 8, 4);
      memcpy(&packed, grid.data() + 32 + size_t{k} * 8 + 4, 4);
      const uint32_t count = packed & 0xFFFF, lit = packed >> 16;
      summed += count;
      most = std::max(most, count);
      most_live = std::max(most_live, lit);
      for (uint32_t k2 = 0; k2 < count; ++k2) {
        uint32_t idx = 0;
        memcpy(&idx, grid.data() + entries_at + (size_t{first} + k2) * 4, 4);
        bad_order += idx >= lamps.size() || live(idx) != (k2 < lit);
      }
    }
    // Whether a lamp lights world point p (lamps.hlsli's tests before the shadow ray: its window, the source sphere, a
    // spot's cone; whatever the surface's facing).
    const auto lights = [&](const ff7rt::lamps::Lamp& l, const float p[3]) {
      float to[3], d2 = 0;
      for (int a = 0; a < 3; ++a) {
        to[a] = l.position[a] - p[a];
        d2 += to[a] * to[a];
      }
      const float x = d2 * l.inv_radius * l.inv_radius;
      if (!(x < 1) || d2 < l.source_radius * l.source_radius || !(d2 > 1e-4f)) return false;
      if (!(l.spot_cos > -2)) return true;
      const float r = 1 / std::sqrt(d2);
      const float c = (to[0] * l.direction[0] + to[1] * l.direction[1] + to[2] * l.direction[2]) * r;
      return (c - l.spot_cos) * l.spot_scale > 0;
    };
    uint32_t points = 0, lit_pairs = 0, missing = 0, outside_lit = 0;
    size_t listed = 0;
    uint32_t seed = 12345;
    const auto random = [&]() {
      seed = seed * 1664525u + 1013904223u;
      return (seed >> 8) * (1.0f / 16777216.0f);
    };
    for (const auto& l : lamps) {
      const float r = 1 / l.inv_radius;
      for (int k = 0; k < 400; ++k) {  // points through the lamp's sphere and a little past it
        float p[3];
        for (int a = 0; a < 3; ++a) p[a] = l.position[a] + (random() * 2 - 1) * r * 1.2f;
        ++points;
        bool in_grid = cells != 0;
        uint32_t first = 0, count = static_cast<uint32_t>(lamps.size());
        if (cells != 0) {
          int cell[3];
          for (int a = 0; a < 3; ++a) {
            cell[a] = static_cast<int>(std::floor((p[a] - origin[a]) * inv_cell));
            in_grid = in_grid && cell[a] >= 0 && cell[a] < static_cast<int>(dims[a]);
          }
          if (in_grid) {
            const size_t at =
                32 + ((size_t{static_cast<uint32_t>(cell[2])} * dims[1] + cell[1]) * dims[0] + cell[0]) * 8;
            memcpy(&first, grid.data() + at, 4);
            memcpy(&count, grid.data() + at + 4, 4);
            count &= 0xFFFF;
          }
        }
        for (uint32_t i = 0; i < lamps.size(); ++i) {
          if (!lights(lamps[i], p)) continue;
          ++lit_pairs;
          if (cells != 0 && !in_grid) {
            ++outside_lit;
            continue;
          }
          bool found = cells == 0;
          for (uint32_t k2 = 0; k2 < count && !found; ++k2) {
            uint32_t idx = 0;
            memcpy(&idx, grid.data() + entries_at + (size_t{first} + k2) * 4, 4);
            found = idx == i;
          }
          missing += !found;
        }
        listed += in_grid ? count : 0;
      }
    }
    const size_t live_lamps = static_cast<size_t>(std::count_if(
        lamps.begin(), lamps.end(), [](const auto& l) { return l.color[0] > 0 || l.color[1] > 0 || l.color[2] > 0; }));
    std::printf(
        "%s's grid: %zu lamps (%zu live), %u x %u x %u cells of %.0f cm (coarsened %u times), %zu entries (%zu "
        "bytes), at most %u lamps in a cell (%u live); at %u points through the lamps' spheres a cell lists "
        "%.2f lamps on average; %u lamp-point pairs lit, %u not in the point's cell's list, %u outside the "
        "grid; %u entries out of their order\n",
        name.c_str(), lamps.size(), live_lamps, dims[0], dims[1], dims[2], cells != 0 ? 1 / inv_cell : 0.0f,
        stats.coarsened, entries, grid.size(), most, most_live, points,
        points != 0 ? static_cast<double>(listed) / points : 0.0, lit_pairs, missing, outside_lit, bad_order);
    Check(cells != 0 && cells <= ff7rt::lamps::kGridMaxCells && entries <= ff7rt::lamps::kGridMaxEntries &&
              grid.size() <= ff7rt::lamps::kGridMaxBytes,
          name + ": the grid is not made or past its caps");
    Check(missing == 0 && outside_lit == 0, name + ": a lamp that lights a point is not in its cell");
    Check(bad_order == 0 && summed == entries, name + ": a cell's live lamps not first or not counted");
    Check(stats.entries == entries && stats.most == most && stats.most_live == most_live && stats.dims[0] == dims[0] &&
              stats.dims[1] == dims[1] && stats.dims[2] == dims[2],
          name + ": the grid's stats are not what it holds");
    Check(coarse == (stats.coarsened != 0), name + (coarse ? ": not coarsened" : ": coarsened"));
  };
  std::vector<ff7rt::lamps::Lamp> lamps_9367;
  for (const char* frame : {"lights_f8775", "lights_f7739", "lights_f9367"}) {
    std::vector<ff7rt::lamps::Lamp> lamps;
    for (const auto& entry : std::filesystem::directory_iterator(captures / frame)) {
      if (entry.path().filename().string().rfind("uniforms_e", 0) != 0) continue;
      const std::vector<char> bytes = Read(entry.path());
      ff7rt::lamps::GameUniforms u = {};
      ff7rt::lamps::Lamp lamp;
      if (bytes.size() != sizeof(u)) continue;
      memcpy(&u, bytes.data(), sizeof(u));
      if (!ff7rt::lamps::FromUniforms(u, &lamp)) continue;
      if (std::none_of(lamps.begin(), lamps.end(), [&](const auto& l) { return ff7rt::lamps::SameLight(l, lamp); }))
        lamps.push_back(lamp);
    }
    check_grid(frame, lamps, false);
    if (std::string(frame) == "lights_f9367") lamps_9367 = lamps;
  }
  // Session 79's short walk at The Hold's bar, in kind: 9367's lamps given with as many gone (no colour, marked) beside
  // them, then the crowd past the entries: 9367's lamps four times over (520, past what the add-on gives at once only
  // in their sizes), each twice as large.
  {
    std::vector<ff7rt::lamps::Lamp> lamps = lamps_9367;
    for (const auto& l : lamps_9367) {
      ff7rt::lamps::Lamp gone = l;
      for (float& c : gone.color) c = 0;
      gone.marked = 1;
      gone.position[0] += 300;
      lamps.push_back(gone);
    }
    check_grid("lights_f9367 and as many gone", lamps, false);
    std::vector<ff7rt::lamps::Lamp> crowd;
    for (int copy = 0; copy < 4; ++copy)
      for (const auto& l : lamps_9367) {
        ff7rt::lamps::Lamp big = l;
        big.inv_radius *= 0.5f;
        big.position[1] += 100.0f * copy;
        if (copy == 3) {
          for (float& c : big.color) c = 0;
          big.marked = 1;
        }
        crowd.push_back(big);
      }
    check_grid("lights_f9367 four times over, twice as large", crowd, true);
  }
  if (g_failures == 0) std::printf("PASS\n");
  return g_failures == 0 ? 0 : 1;
}
