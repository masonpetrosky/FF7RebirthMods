// Offline check of stage 5's lamps on the CPU (src/lamps.cpp, src/game_passes.cpp's MatchesLocalLight; docs/plan.md,
// stage 5, "Lamps", checks 3 and 5), on the light draws of Kalm's capture 8775 and the market's 7739
// (tools/rdc_lights.py: each light draw's DeferredLightUniforms bytes, its shaders, RenderDoc's reading in
// expected.txt):
//   - the draws: the radial light pixel shaders (8775's 3996, the market's 3990 and 80778) are taken, with their
//     uniforms at b2; the translucency volume's (110112, 80791, the shadowed light's 4010) and the sun's (110180, 80853;
//     its volume's 110164, 80826) are not; every draw's bytes parse to what RenderDoc reads (exactly); the radial draws
//     make Kalm's 7 lamps and the market's 18, the sun's none;
//   - the kept list's rules on Kalm's view and lamps: drawn lamps kept; one in view not drawn in two updates running
//     dropped (one miss forgiven); one out of view kept, then dropped 30 s after its last draw or beyond the reach; one
//     lamp drawn twice kept once; past 64 the farthest left out;
//   - lamps build 4's marks: a lamp new to the list marked for mark_updates updates, then not; a lamp gone given on
//     that long with no colour, marked, then not at all; one gone and drawn again given once, with its colour, marked;
//     a change of colour past 2% marks a kept lamp again, one within it does not;
//   - lamps build 5, past the cap: 100 lamps drawn every update leave none gone and their marks run out; a kept lamp
//     pushed past the cap by a nearer one is given as gone for mark_updates updates while drawn past it, then not (the
//     cap set to 64 for these, the default before the grid);
//   - the lamps' world grid (lamps::BuildGrid; docs/plan.md, stage 6, "Every lamp, through a grid", check 1): on the
//     lamps of Kalm's, the market's and capture 9367's folders (every draw's uniforms that make a lamp, once), at
//     points through every lamp's sphere and round it, a point's cell lists every lamp that lights it (its window and
//     spot above 0), and the grid keeps within its caps; build 45: each cell's live lamps first and counted, with 9367's
//     lamps and as many gone beside them, and 9367's lamps four times over, twice as large, a grid coarsened to fit (no
//     longer none).
// lamps_test <dxcompiler folder> <captures folder>. Exit code 0 when all of it holds.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "game_passes.hpp"
#include "lamps.hpp"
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
  ff7rt::ShaderReflection reflection;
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
      const float ours[13] = {u.position[0],  u.position[1],  u.position[2],    u.inv_radius,     u.color[0],
                              u.color[1],     u.color[2],     u.direction[0],   u.direction[1],   u.direction[2],
                              u.spot_angles[0], u.spot_angles[1], u.source_radius};
      bool same = bytes.size() == sizeof(u);
      for (int i = 0; i < 13; ++i) same = same && (ours[i] == v[i] || (ours[i] == 0 && v[i] == 0));
      parsed += same;
      Check(same, std::string(frame) + " " + std::to_string(eid) + ": the bytes do not parse to RenderDoc's reading");
      // The draw's recognition.
      const std::vector<char> vs_code = Read(folder / ("vs_" + vs + ".bin")), ps_code = Read(folder / ("ps_" + ps + ".bin"));
      ff7rt::Binding binding;
      std::string why;
      const bool local = ff7rt::MatchesLocalLight(reflection, vs_code.data(), vs_code.size(), ps_code.data(),
                                                  ps_code.size(), &binding, &why);
      const bool want = radial.count(ps) != 0;
      Check(local == want, std::string(frame) + " " + std::to_string(eid) + " (" + ps + "): " +
                               (local ? "taken" : "refused (" + why + ")") + ", expected " + (want ? "taken" : "refused"));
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
    Check(lamps.size() == want_lamps, std::string(frame) + ": " + std::to_string(lamps.size()) + " lamps, not " +
                                          std::to_string(want_lamps));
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
  std::printf("Kalm's 7 lamps, all drawn by the game: %u meet its view's frustum by our test (a spot's cone sphere), "
              "%u the view turned 180 degrees\n",
              seen, seen_behind);
  Check(seen == 7, "a lamp the game drew is out of its view by our test");
  ff7rt::lamps::Settings settings;
  settings.max_kept = 64;  // the rules past the cap, as they were written for the cap before the grid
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
  std::printf("a lamp gone and drawn again: given %u time(s), %s, %s\n", copies, back_coloured ? "coloured" : "NO COLOUR",
              back_marked ? "marked" : "NOT MARKED");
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
  const bool pushed_gone = pushed_copies == 1 && !pushed_coloured && pushed_marked && list.given().size() == 65 &&
                           list.stats().gone == 1;
  for (uint32_t i = 1; i < settings.mark_updates; ++i) list.Update(bar_nearer, clip, pre, camera, 0.0, settings);
  const size_t pushed_last = list.given().size();
  list.Update(bar_nearer, clip, pre, camera, 0.0, settings);
  const size_t pushed_after = list.given().size();
  std::printf("a kept lamp pushed past the cap by a nearer one: given %s; drawn on past the cap, %zu given on the %u-th "
              "update since, %zu after it (%u gone)\n",
              pushed_gone ? "with no colour, marked" : "WRONG", pushed_last, settings.mark_updates, pushed_after,
              list.stats().gone);
  Check(pushed_gone && pushed_last == 65 && pushed_after == 64 && list.stats().gone == 0,
        "a kept lamp pushed past the cap is not gone for mark_updates updates, then left out");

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
    // Every cell: its live lamps first, as many as its high bits say, then the gone ones; the counts sum to the entries.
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
    const size_t live_lamps = static_cast<size_t>(std::count_if(lamps.begin(), lamps.end(), [](const auto& l) {
      return l.color[0] > 0 || l.color[1] > 0 || l.color[2] > 0;
    }));
    std::printf("%s's grid: %zu lamps (%zu live), %u x %u x %u cells of %.0f cm (coarsened %u times), %zu entries (%zu "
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
    Check(stats.entries == entries && stats.most == most && stats.most_live == most_live &&
              stats.dims[0] == dims[0] && stats.dims[1] == dims[1] && stats.dims[2] == dims[2],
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
