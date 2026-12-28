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
//     spot above 0), and the grid keeps within its caps; build 45: each cell's lists in their order and counted, with
//     9367's lamps and as many gone beside them, and 9367's lamps four times over, twice as large, a grid coarsened to
//     fit (no longer none); the same with the light that lamps are given beside their own (lamp_lift.hpp): listed
//     wherever it reaches, no lamp among those of a cell's own light that does not light it by that, and drawn about as
//     often as it lights a point (the spread of one lamp drawn so, against one drawn as often as any other);
//   - stage 7 item 6, the glowing props' kept list (glow::KeptSettings: following, two reads to come, a settled prop
//     kept whatever the view), on props at points surely in Kalm's view: one found once never given, one found in two
//     reads given whole (a first view); its glow and reach moving keep it; a coarser mesh 10 cm off with another
//     section followed; in a row of the same bulbs one leaving and another coming 30 cm off trade nothing; a settled
//     prop in view and not found kept 30 s; one come within a second dropped after 8 such updates, kept out of view;
//     a lamp of the game's and a glow light at one place not the same light; glow::Lights: a prop's pieces given
//     after two reads, a prop cut anew into more pieces given its new ones alone, a prop not found given its last
//     ones, one going faded; the given lights' room (200 props of 8 pieces and a bright one far off): whole props,
//     the most important first within kMaxGiven less kRoomForGoing; on a walk past them none switches or goes cut,
//     and a camera cut ends the room's fades; glow::Shows on a sphere, a slab and a one-sided sheet against their
//     projected areas; the glow lights' tree (glow::BuildTree, TreeChecks).
// The draws and the grid on a whole capture's lamps need its dump; without one they are named as not checked, and the
// rest runs on Kalm's numbers (KalmLamps). lamps_test <dxcompiler folder> <captures folder>. Exit code 0 when all of
// what was checked holds.
// SPDX-License-Identifier: MIT

#include "lamps.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "game_passes.hpp"
#include "glow.hpp"
#include "lamp_lift.hpp"
#include "lamp_marks.h"
#include "survey.hpp"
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

// Kalm's square at noon (capture 8775) as RenderDoc read it: the seven lamps the game drew and its view. The list's
// rules and the grid are checked on these numbers wherever the captures themselves are (their dumps were lost on
// 2026-12-14, and every check below them went unrun until the 24th).
constexpr float kKalmLamps[7][13] = {
    // position, inverse radius; colour; direction; spot angles x y; source radius
    {65241.5039f, -109397.672f, 13431.6299f, 0.00124999997f, 1279478.38f, 892753.875f, 498935.031f, -0.707107186f,
     0.707106411f, 0, -2, 1, 25},
    {63864.5391f, -106971.109f, 12133.9385f, 0.00124999997f, 1469566.62f, 848190.438f, 328207.875f, -1, 0, 0, -2, 1,
     10},
    {62502.5391f, -106680.109f, 12199.9385f, 0.00166666671f, 2939133.25f, 1696380.88f, 656415.75f, -1, 0, 0, -2, 1, 10},
    {62348.8086f, -104978.219f, 12142.1553f, 0.00166666671f, 1469566.62f, 848190.438f, 328207.875f, -1, 0, 0, -2, 1,
     10},
    {63632.5469f, -105127.539f, 11036.1611f, 0.00166666671f, 692880.312f, 434198.344f, 198432.656f, -0.719593167f,
     -0.6943959f, 0, -2, 1, 10},
    {63200.2734f, -105754.117f, 12399.8721f, 0.00111111114f, 8736822, 6096103.5f, 3406940.5f, 0.00259895995f,
     0.129549012f, 0.991569698f, 0.707106769f, 3.86370325f, 25},
    {63284.5195f, -104712.148f, 11843.6045f, 0.00100000005f, 8713437, 3888239.75f, 799657.812f, -0.568518937f,
     -0.391079396f, -0.723770022f, 0.499999851f, 3.75876927f, 25},
};
constexpr float kKalmClip[16] = {1.72448f,      -0.0503284f, 0, -0.0917986f, -0.161762f, -0.537386f, 0,  -0.980187f,
                                 -4.57071e-05f, 3.03153f,    0, -0.175515f,  0,          0,          10, 0};
constexpr float kKalmCamera[3] = {62971.4f, -104469, 12004};

std::vector<ff7rt::lamps::Lamp> KalmLamps() {
  std::vector<ff7rt::lamps::Lamp> lamps;
  for (const auto& v : kKalmLamps) {
    ff7rt::lamps::GameUniforms u = {};
    memcpy(u.position, v, 12);
    u.inv_radius = v[3];
    memcpy(u.color, v + 4, 12);
    memcpy(u.direction, v + 7, 12);
    u.spot_angles[0] = v[10];
    u.spot_angles[1] = v[11];
    u.source_radius = v[12];
    ff7rt::lamps::Lamp lamp = {};
    if (ff7rt::lamps::FromUniforms(u, &lamp)) lamps.push_back(lamp);
  }
  return lamps;
}

// Stage 7 item 6: the glowing props' kept list and glow::Lights (the header's list).
void GlowChecks(const float clip[16], const float pre[3], const float camera[3], const float translated_camera[3]) {
  namespace lamps = ff7rt::lamps;
  namespace glow = ff7rt::glow;
  // Points 4 m from the camera surely in its view (a 40 cm sphere inside the frustum), and the view turned away.
  std::vector<std::array<float, 3>> points;
  for (int i = 0; i < 400 && points.size() < 12; ++i) {
    const double z = 1 - (i + 0.5) * 2 / 400, s = std::sqrt(std::max(0.0, 1 - z * z)), phi = i * 2.39996322972865332;
    const std::array<float, 3> p = {camera[0] + static_cast<float>(400 * s * std::cos(phi)),
                                    camera[1] + static_cast<float>(400 * s * std::sin(phi)),
                                    camera[2] + static_cast<float>(400 * z)};
    if (lamps::SphereInView(clip, pre, p.data(), 40)) points.push_back(p);
  }
  std::printf("glow: %zu points 4 m off surely in Kalm's view\n", points.size());
  Check(points.size() >= 10, "glow: too few points in Kalm's view for the glow checks");
  if (points.size() < 10) return;
  float behind[16];
  Turned(clip, translated_camera, 180, behind);
  const lamps::Settings settings = glow::KeptSettings();
  const auto prop = [&](size_t i, uint32_t slot) {
    lamps::Lamp l{};
    memcpy(l.position, points[i].data(), 12);
    l.inv_radius = 1 / 800.0f;
    for (float& c : l.color) c = 200;
    l.source_radius = 20;
    l.spot_cos = -2;
    l.key = slot + 1;
    return l;
  };
  const auto colour_of = [](const lamps::KeptList& list, const lamps::Lamp& l) {
    float c = -1;
    for (const lamps::Lamp& g : list.given())
      if (lamps::SameLight(g, l)) c = g.color[0];
    return c;
  };
  // Five props of one section (a row of bulbs) at points 0-4.
  std::vector<lamps::Lamp> row;
  for (size_t i = 0; i < 5; ++i) row.push_back(prop(i, 21));
  lamps::KeptList list;
  double now = 0;
  list.Update(row, clip, pre, camera, now, settings);
  const size_t given_first = list.given().size();
  const uint32_t pending_first = list.stats().pending;
  list.Update(row, clip, pre, camera, now += 0.05, settings);
  const bool whole = colour_of(list, row[0]) == 200 && colour_of(list, row[4]) == 200;
  std::printf("glow: after one read %zu given, %u pending; after two %zu given (came %u, at once %u), whole %d\n",
              given_first, pending_first, list.given().size(), list.stats().came, list.stats().came_at_once, whole);
  Check(given_first == 0 && pending_first == 5 && list.given().size() == 5 && list.stats().came == 5 && whole,
        "glow: props found in two reads are not given whole, or one read gives them");
  // One found once, never again: never given.
  std::vector<lamps::Lamp> with_one = row;
  with_one.push_back(prop(5, 30));
  list.Update(with_one, clip, pre, camera, now += 0.05, settings);
  const uint32_t one_pending = list.stats().pending;
  list.Update(row, clip, pre, camera, now += 0.05, settings);
  Check(one_pending == 1 && list.stats().pending == 0 && list.given().size() == 5 && list.stats().came == 0,
        "glow: a prop found in one read alone is given or kept pending");
  // Their glow and reach moving: the same props.
  std::vector<lamps::Lamp> drift = row;
  for (lamps::Lamp& l : drift) {
    for (float& c : l.color) c *= 1.5f;
    l.inv_radius /= 0.8f;
  }
  list.Update(drift, clip, pre, camera, now += 0.05, settings);
  Check(list.given().size() == 5 && list.stats().came == 0 && list.stats().followed == 0 &&
            colour_of(list, row[2]) == 300,
        "glow: a prop whose glow and reach move is not kept as the same prop");
  // A coarser mesh 10 cm off, another section's: followed.
  std::vector<lamps::Lamp> lod = drift;
  lod[1].position[2] += 10;
  lod[1].key = 77;
  list.Update(lod, clip, pre, camera, now += 0.05, settings);
  const bool moved_to = colour_of(list, lod[1]) == 300 && colour_of(list, drift[1]) < 0;
  std::printf("glow: a coarser mesh 10 cm off: followed %u, came %u, pending %u\n", list.stats().followed,
              list.stats().came, list.stats().pending);
  Check(list.given().size() == 5 && list.stats().followed == 1 && list.stats().came == 0 && list.stats().pending == 0 &&
            moved_to,
        "glow: a prop the game draws by another mesh 10 cm off is not followed");
  // The row: bulb 3 not found, one of the same section new 30 cm from it: nothing traded.
  std::vector<lamps::Lamp> traded = lod;
  traded[3].position[0] += 30;
  list.Update(traded, clip, pre, camera, now += 0.05, settings);
  Check(list.stats().followed == 0 && list.stats().pending == 1 && colour_of(list, lod[3]) == 300,
        "glow: a bulb of a row not found takes the light of another 30 cm off");
  list.Update(traded, clip, pre, camera, now += 0.05, settings);
  Check(list.given().size() == 6 && colour_of(list, lod[3]) == 300,
        "glow: a settled bulb not found is not kept beside the new one");
  // Settled props in view not found for 30 s: kept.
  now += 2;
  std::vector<lamps::Lamp> few(lod.begin(), lod.begin() + 2);
  for (int u = 0; u < 600; ++u) list.Update(few, clip, pre, camera, now += 0.05, settings);
  std::printf("glow: settled props in view not found for 30 s: %zu kept\n", list.lamps().size());
  Check(list.lamps().size() == 6 && list.stats().dropped_in_view == 0,
        "glow: a settled prop in view the game does not draw is dropped (the game culls what walls hide)");
  // One come within a second, then not found in view: dropped after 8 updates; out of view: kept.
  lamps::KeptList young;
  std::vector<lamps::Lamp> two = {prop(6, 40), prop(7, 41)};
  young.Update(two, clip, pre, camera, 0.0, settings);
  young.Update(two, clip, pre, camera, 0.05, settings);
  uint32_t kept_7 = 0, kept_8 = 0;
  for (int u = 1; u <= 8; ++u) {
    young.Update({}, clip, pre, camera, 0.05 + 0.05 * u, settings);
    if (u == 7) kept_7 = static_cast<uint32_t>(young.lamps().size());
    if (u == 8) kept_8 = static_cast<uint32_t>(young.lamps().size());
  }
  lamps::KeptList young_out;
  young_out.Update(two, clip, pre, camera, 0.0, settings);
  young_out.Update(two, clip, pre, camera, 0.05, settings);
  for (int u = 1; u <= 12; ++u) young_out.Update({}, behind, pre, camera, 0.05 + 0.05 * u, settings);
  std::printf(
      "glow: props come within a second, not found in view: %u kept after 7 updates, %u after 8; out of "
      "view %zu kept\n",
      kept_7, kept_8, young_out.lamps().size());
  Check(kept_7 == 2 && kept_8 == 0 && young_out.lamps().size() == 2,
        "glow: a prop come within a second is not dropped after 8 updates in view, or is dropped out of view");
  // A lamp of the game's and a glow light at one place.
  lamps::Lamp game = prop(0, 0);
  game.key = 0;
  Check(!lamps::SameLight(game, prop(0, 21)), "glow: a lamp of the game's and a glow light at one place are one");

  // glow::Lights: prop A cut into 3 pieces, prop B one.
  const auto piece = [&](size_t point, float dx, uint32_t slot, uint32_t cell, uint32_t found, float glow_nits) {
    glow::Piece p{};
    memcpy(p.centre, points[point].data(), 12);
    p.centre[0] += dx;
    p.radius = 15;
    for (float& c : p.glow) c = glow_nits;
    p.area = 1000;
    p.axis[2] = 1;
    p.toward = p.against = 300;
    p.across = 200;
    p.key = slot << 6 | cell;
    p.found = found;
    return p;
  };
  const glow::Settings gs;
  std::vector<glow::Piece> pieces = {piece(8, -30, 39, 0, 0, 214), piece(9, 0, 12, 0, 1, 796),
                                     piece(8, 0, 39, 1, 0, 214), piece(8, 30, 39, 2, 0, 214)};
  glow::Lights lights;
  lights.Update(pieces, gs, clip, pre, camera, 0.0);
  const size_t lights_first = lights.given().size();
  const uint32_t arrived = lights.arrival().props;
  lights.Update(pieces, gs, clip, pre, camera, 0.05);
  const size_t lights_second = lights.given().size();
  const uint32_t arrived_again = lights.arrival().props;
  // Prop A cut anew into 5 (the same centre).
  std::vector<glow::Piece> recut = {piece(9, 0, 12, 0, 0, 796)};
  for (int k = -2; k <= 2; ++k) recut.push_back(piece(8, 15.0f * k, 39, k + 2, 1, 214));
  lights.Update(recut, gs, clip, pre, camera, 0.1);
  uint32_t a_pieces = 0;
  for (const lamps::Lamp& l : lights.given()) a_pieces += (l.key - 1) >> 6 == 39;
  std::printf(
      "glow::Lights: %zu given after a new view's first read, %zu after two; prop A cut into 5: %u of its pieces given "
      "(%zu in all, %zu props)\n",
      lights_first, lights_second, a_pieces, lights.given().size(), lights.props().size());
  Check(
      lights_first == 4 && lights_second == 4 && a_pieces == 5 && lights.given().size() == 6 &&
          lights.props().size() == 2,
      "glow::Lights: a prop's pieces not given at a new view's first read, or a prop cut anew given old pieces beside "
      "new");
  Check(arrived == 2 && arrived_again == 0, "glow::Lights: the props that a new view brought are not told once");
  // A third prop in play: found in two reads; at a cut a fourth at the first.
  {
    std::vector<glow::Piece> more = recut;
    more.push_back(piece(7, 0, 55, 0, 2, 300));
    size_t given[4];
    for (int k = 0; k < 2; ++k) {
      lights.Update(more, gs, clip, pre, camera, 0.15 + 0.05 * k);
      given[k] = lights.props().size();
    }
    more.push_back(piece(6, 0, 56, 0, 3, 300));
    lights.NewView();
    lights.Update(more, gs, clip, pre, camera, 0.25);
    given[2] = lights.props().size();
    const auto& came = lights.arrival();
    std::printf(
        "glow::Lights: a prop more in play: %zu props after one read, %zu after two; another at a cut: %zu after "
        "one (%u told, %.0f cm wide)\n",
        given[0], given[1], given[2], came.props, came.high[0] - came.low[0]);
    Check(given[0] == 2 && given[1] == 3 && given[2] == 4 && came.props == 1 && came.high[0] > came.low[0],
          "glow::Lights: a prop is not given at its second read, or at a cut's first");
    // (Gone again: not found within a second of their coming.)
    for (int u = 0; u < 12; ++u) lights.Update(recut, gs, clip, pre, camera, 0.3 + 0.05 * u);
    Check(lights.props().size() == 2, "glow::Lights: props found for a moment are kept");
  }
  // Prop B not found (settled): its last pieces given; then its light going, faded.
  for (int u = 0; u < 40; ++u) lights.Update({recut.begin() + 1, recut.end()}, gs, clip, pre, camera, 2.0 + 0.05 * u);
  float b_colour = -1;
  for (const lamps::Lamp& l : lights.given())
    if ((l.key - 1) >> 6 == 12) b_colour = l.color[0];
  Check(b_colour == 796, "glow::Lights: a settled prop not found is not given its last pieces whole");
  // Props come within a second, then not found in view for 8 updates: going, their pieces given fading out.
  lights.Clear();
  lights.Update(pieces, gs, clip, pre, camera, 10.0);
  lights.Update(pieces, gs, clip, pre, camera, 10.05);
  for (int u = 1; u <= 8; ++u) lights.Update({}, gs, clip, pre, camera, 10.05 + 0.05 * u);
  float a_fading = -1;
  for (const lamps::Lamp& l : lights.given())
    if ((l.key - 1) >> 6 == 39) a_fading = l.color[0];
  std::printf("glow::Lights: props going: %zu pieces given, prop A's at %.1f of 214 nits\n", lights.given().size(),
              a_fading);
  Check(lights.given().size() == 4 && a_fading > 0 && a_fading < 214 && lights.props().empty(),
        "glow::Lights: a prop going is not given its pieces fading");
  // Many props (200 of 8 pieces, one section's at 214 nits, and one 9x as bright 20 m off, near the brightest a
  // section's glow can be: survey::kEmissiveMaxSample): whole props given, the most important first (light over
  // distance squared: the bright far one, then the nearest) while their pieces fit in kMaxGiven less kRoomForGoing.
  std::vector<glow::Piece> many;
  for (uint32_t f = 0; f < 200; ++f)
    for (uint32_t c = 0; c < 8; ++c) {
      glow::Piece p = piece(f % points.size(), 100.0f * (f / points.size()) + 10.0f * c, 39, c, f, 214);
      p.centre[1] += 3.0f * f;
      many.push_back(p);
    }
  for (uint32_t c = 0; c < 8; ++c) many.push_back(piece(0, 2000.0f + 10.0f * c, 39, c, 200, 214 * 9));
  const uint32_t many_props = 201;
  // Each prop's share of its light given (-1: a prop part given, or its pieces at more than one share), by its
  // pieces' centres (each piece's own).
  std::map<std::array<float, 3>, uint32_t> piece_at;
  for (size_t i = 0; i < many.size(); ++i)
    piece_at[{many[i].centre[0], many[i].centre[1], many[i].centre[2]}] = static_cast<uint32_t>(i);
  const auto shares_of = [&](const glow::Lights& l) {
    std::vector<float> share(many_props, 0.0f);
    std::vector<int> count(many_props, 0);
    for (const lamps::Lamp& g : l.given()) {
      const auto it = piece_at.find({g.position[0], g.position[1], g.position[2]});
      if (it == piece_at.end()) continue;
      const glow::Piece& p = many[it->second];
      const float s = g.color[0] / p.glow[0];
      if (count[p.found]++ != 0 && std::fabs(s - share[p.found]) > 1e-5f) share[p.found] = -1;
      if (count[p.found] == 1) share[p.found] = s;
    }
    for (uint32_t f = 0; f < many_props; ++f)
      if (count[f] != 0 && count[f] != 8) share[f] = -1;
    return share;
  };
  const auto distance_of = [&](uint32_t f, const float from[3]) {
    double c[3] = {};
    for (const glow::Piece& p : many)
      if (p.found == f)
        for (int a = 0; a < 3; ++a) c[a] += p.centre[a] / 8.0;
    return std::sqrt((c[0] - from[0]) * (c[0] - from[0]) + (c[1] - from[1]) * (c[1] - from[1]) +
                     (c[2] - from[2]) * (c[2] - from[2]));
  };
  lights.Clear();
  lights.Update(many, gs, clip, pre, camera, 20.0);
  lights.Update(many, gs, clip, pre, camera, 20.05);
  std::vector<float> share = shares_of(lights);
  bool props_whole = true;
  uint32_t given_props = 0;
  double farthest_given = 0, nearest_not = 1e30;
  for (uint32_t f = 0; f < 200; ++f) {
    props_whole = props_whole && (share[f] == 0 || share[f] == 1);
    given_props += share[f] == 1;
    if (share[f] == 1) farthest_given = std::max(farthest_given, distance_of(f, camera));
    else nearest_not = std::min(nearest_not, distance_of(f, camera));
  }
  const glow::Lights::RoomStats first_room = lights.room_stats();
  std::printf(
      "glow::Lights: 200 props of 8 pieces and a bright one 20 m off: %zu lights given (kMaxGiven %u less %u), the "
      "bright one's share %.2f, %u of the 200 whole (the farthest %.0f cm off, the nearest left out %.0f); past the "
      "room %u, going %u, cut %u\n",
      lights.given().size(), glow::kMaxGiven, glow::kRoomForGoing, share[200], given_props, farthest_given, nearest_not,
      first_room.past, first_room.going, first_room.cut);
  Check(lights.given().size() == glow::kMaxGiven - glow::kRoomForGoing && share[200] == 1 && props_whole &&
            given_props == (glow::kMaxGiven - glow::kRoomForGoing) / 8 - 1 && farthest_given <= nearest_not &&
            first_room.past == many_props - given_props - 1 && first_room.going == 0 && first_room.cut == 0,
        "glow::Lights: not whole props, the most important first, within kMaxGiven less kRoomForGoing");
  {
    // A glow past the brightest a section's can be (a sample's most, survey::kEmissiveMaxSample, which a running mean
    // never passes) is no glow of the game's: refused; one just under it given (2026-12-11: a section's mean that ran
    // away to 10^20 was the glow lights' light).
    const float most = ff7rt::survey::kEmissiveMaxSample;
    size_t given[2] = {};
    for (int past = 0; past < 2; ++past) {
      glow::Lights bound;
      const std::vector<glow::Piece> one = {piece(8, 0, 39, 0, 0, most * (past != 0 ? 1.01f : 0.99f))};
      bound.Update(one, gs, clip, pre, camera, 30.0);
      bound.Update(one, gs, clip, pre, camera, 30.05);
      given[past] = bound.given().size();
    }
    std::printf(
        "glow::Lights: a piece at %.0f nits given %zu light, one at %.0f %zu (the most a section's glow can "
        "be %.0f)\n",
        most * 0.99f, given[0], most * 1.01f, given[1], most);
    Check(given[0] == 1 && given[1] == 0,
          "glow::Lights: a glow past the brightest a section's can be given, or one under it not");
  }
  // A walk past them, 2 m/s along x for 10 s (an update each find, every glow::kFindFrames-th frame at the ship's
  // hall's 50 frames a second: 80 ms): props trade their room as the camera moves, and none switches (its share moves
  // at most a fade step's worth an update: the smoothstep's slope 1.5 times the update's 80 ms over the quarter
  // second), none goes cut, the list within kMaxGiven.
  const double step_s = glow::kFindFrames / 50.0;
  float at[3] = {camera[0], camera[1], camera[2]};
  double t = 30.0;
  lights.Clear();
  lights.Update(many, gs, clip, pre, at, t);
  lights.Update(many, gs, clip, pre, at, t += step_s);
  share = shares_of(lights);
  float worst_step = 0;
  uint32_t began_going = 0, began_coming = 0, cut = 0, most_going = 0;
  size_t most_given = 0;
  bool walk_whole = true;
  for (int u = 0; u < static_cast<int>(10.0 / step_s); ++u) {
    at[0] += static_cast<float>(200.0 * step_s);
    lights.Update(many, gs, clip, pre, at, t += step_s);
    const std::vector<float> now_share = shares_of(lights);
    for (uint32_t f = 0; f < many_props; ++f) {
      walk_whole = walk_whole && now_share[f] >= 0;
      worst_step = std::max(worst_step, std::fabs(now_share[f] - share[f]));
      began_going += share[f] == 1 && now_share[f] < 1;
      began_coming += share[f] == 0 && now_share[f] > 0;
    }
    share = now_share;
    cut += lights.room_stats().cut;
    most_going = std::max(most_going, lights.room_stats().going);
    most_given = std::max(most_given, lights.given().size());
  }
  std::printf(
      "glow::Lights: a walk past them, 20 m in 10 s: %u props began to go and %u to come for their room (at most %u "
      "going at once), %u cut at once; a prop's share moved at most %.3f an update; at most %zu lights given\n",
      began_going, began_coming, most_going, cut, worst_step, most_given);
  Check(walk_whole && began_going > 0 && cut == 0 && worst_step <= static_cast<float>(1.5 * step_s / 0.25) + 1e-3f &&
            most_given <= glow::kMaxGiven,
        "glow::Lights: on a walk a prop's light switches at the room's edge, goes cut, or passes kMaxGiven");
  // A camera cut (NewView) 15 m on (every prop within its reach still): each prop's share at once, none part faded.
  lights.NewView();
  at[0] += 1500.0f;
  lights.Update(many, gs, clip, pre, at, t += 0.05);
  share = shares_of(lights);
  bool at_once = true;
  for (uint32_t f = 0; f < many_props; ++f) at_once = at_once && (share[f] == 0 || share[f] == 1);
  Check(at_once, "glow::Lights: a camera cut leaves props' room fading");
  // glow::Shows: a sphere of radius r (pi r^2 every way), a slab (A |c| two-sided), a one-sided sheet (A max(c, 0)).
  const auto shows = [](float toward, float against, float across, float c) {
    lamps::Lamp l{};
    l.direction[2] = toward + against + across;
    l.spot_scale = toward;
    l.extra = against;
    const float s = std::sqrt(std::max(0.0f, 1 - c * c));
    const float dir[3] = {s, 0, c};
    return glow::Shows(l, dir);
  };
  const float pi = 3.14159265f, r = 10, a = 1000;
  float worst = 0;
  for (float c = -1; c <= 1.0001f; c += 0.125f) {
    worst = std::max(worst, std::fabs(shows(pi * r * r, pi * r * r, pi * r * r, c) - pi * r * r) / (pi * r * r));
    worst = std::max(worst, std::fabs(shows(a, a, 0, c) - a * std::fabs(c)) / a);
    worst = std::max(worst, std::fabs(shows(a, 0, 0, c) - a * std::max(c, 0.0f)) / a);
  }
  Check(worst < 1e-4f, "glow::Shows: a sphere, a slab or a one-sided sheet not shown as its projected area");
}

// Stage 7 item 6, the glow lights' tree (glow::BuildTree, glow_shared.h's nodes), and its walk as
// glow_lights.hlsli's GlowImportance has it.
struct TreeNode {
  float centre[3];
  float radius;
  float light;
  uint32_t axis;
  float cone;
  uint32_t child;
};

void AxisDecode(uint32_t v, float d[3]) {
  for (int a = 0; a < 3; ++a) d[a] = static_cast<float>((v >> (10 * a)) & 0x3FFu) / 511.5f - 1;
}

// The axis made unit (for angles: acos of a dot 0.3% short of 1 is 77 mrad).
void UnitAxis(uint32_t v, float d[3]) {
  AxisDecode(v, d);
  const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  for (int a = 0; a < 3; ++a) d[a] /= length;
}

// A cone's half angle from its term (glow::BuildTree's ConeTerm, less the axis's 3e-3 margin).
float TermSpread(float cone) {
  const float t = cone - 3e-3f;
  return t <= 1 ? std::asin(std::max(t, 0.0f)) : 1.57079633f * t;
}

float Importance(const TreeNode& node, const float p[3], const float n[3]) {
  const float to[3] = {node.centre[0] - p[0], node.centre[1] - p[1], node.centre[2] - p[2]};
  const float d2 = to[0] * to[0] + to[1] * to[1] + to[2] * to[2], r2 = node.radius * node.radius;
  if (!(d2 > r2)) return node.light / std::max(r2, 1.0f);
  const float inv_d = 1 / std::sqrt(d2), sin_b = node.radius * inv_d;
  float axis[3];
  AxisDecode(node.axis, axis);
  float cos_w = -(axis[0] * to[0] + axis[1] * to[1] + axis[2] * to[2]) * inv_d;
  if ((node.child & FF7RT_GLOW_TWO_SIDED) != 0) cos_w = std::fabs(cos_w);
  const float near_i = std::clamp((n[0] * to[0] + n[1] * to[1] + n[2] * to[2]) * inv_d + sin_b, 0.0f, 1.0f);
  const float near_o = std::clamp(cos_w + node.cone + sin_b, 0.0f, 1.0f);
  return node.light * near_i * near_o / d2;
}

// The tree over lights of each form (a flat one-sided disc, a flat two-sided sheet, one-sided with sides, every way)
// at random places, sizes and axes: every light one leaf; a node's sphere round its children's, its light their sum,
// its cone round theirs (within the axes' rounding, 1.7 mrad each: the cone's term carries a margin for it); at random
// points and normals, a node whose child has an importance has one too and every light with an importance is walked
// to at a chance above 0 (nothing that may light the point is cut off), and a light that shows any of itself toward a
// point far off along a direction (glow::Shows) is not cut off by its own cone. Reported: the walks' mean chance of
// ending where both children's importance is 0 (no light: a sample spent on nothing).
void TreeChecks() {
  namespace lamps = ff7rt::lamps;
  namespace glow = ff7rt::glow;
  uint32_t seed = 12345;
  const auto random = [&]() {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) * (1.0f / 16777216.0f);
  };
  const auto unit = [&](float d[3]) {
    for (;;) {
      for (int a = 0; a < 3; ++a) d[a] = 2 * random() - 1;
      const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
      if (length > 0.1f && length <= 1) {
        for (int a = 0; a < 3; ++a) d[a] /= length;
        return;
      }
    }
  };
  for (const uint32_t count : {1u, 2u, 3u, 300u, glow::kMaxGiven}) {
    std::vector<lamps::Lamp> lights(count);
    for (uint32_t i = 0; i < count; ++i) {
      lamps::Lamp& l = lights[i];
      for (int a = 0; a < 3; ++a) l.position[a] = 4000 * random() - 2000;
      l.source_radius = 2 + 100 * random();
      for (int a = 0; a < 3; ++a) l.color[a] = 5 + 1000 * random();
      float axis[3];
      unit(axis);
      const float area = 3.14159265f * l.source_radius * l.source_radius;
      const int form = static_cast<int>(i % 4);
      const float toward = area, against = form == 1 || form == 3 ? area * (0.2f + random()) : 0.0f,
                  across = form >= 2 ? area * (0.05f + random()) : 0.0f;
      for (int a = 0; a < 3; ++a) l.direction[a] = axis[a] * (toward + against + across);
      l.spot_scale = toward;
      l.extra = against;
      l.spot_cos = -2;
      l.key = i + 1;
      for (int s = 0; s < 3; ++s) l.marked |= static_cast<uint32_t>(1023 * random()) << (10 * s);
    }
    std::vector<uint8_t> bytes;
    glow::TreeStats stats;
    glow::BuildTree(lights.data(), count, &bytes, &stats);
    const size_t nodes = bytes.size() / sizeof(TreeNode);
    std::vector<TreeNode> tree(nodes);
    if (nodes != 0) memcpy(tree.data(), bytes.data(), nodes * sizeof(TreeNode));
    Check(nodes == size_t{2} * count - 1 && stats.nodes == nodes && stats.lights == count,
          "glow::BuildTree: not 2 n - 1 nodes for " + std::to_string(count) + " lights");
    if (nodes != size_t{2} * count - 1) continue;
    // Each light one leaf, each node reached once; the bounds round their children's.
    std::vector<int> leaf_of(count, 0), reached(nodes, 0);
    std::vector<uint32_t> stack = {0};
    float worst_sphere = 0, worst_light = 0, worst_cone = 0;
    bool sides = true;
    while (!stack.empty()) {
      const uint32_t k = stack.back();
      stack.pop_back();
      if (k >= nodes || reached[k]++ != 0) continue;
      const TreeNode& node = tree[k];
      if ((node.child & FF7RT_GLOW_LEAF) != 0) {
        const uint32_t i = node.child & FF7RT_GLOW_INDEX;
        if (i < count) ++leaf_of[i];
        continue;
      }
      const uint32_t c = node.child & FF7RT_GLOW_INDEX;
      if (c + 1 >= nodes) {
        Check(false, "glow::BuildTree: a child past the nodes");
        continue;
      }
      stack.push_back(c);
      stack.push_back(c + 1);
      float axis[3];
      UnitAxis(node.axis, axis);
      const float spread = TermSpread(node.cone);
      for (const uint32_t ck : {c, c + 1}) {
        const TreeNode& ch = tree[ck];
        float d2 = 0;
        for (int a = 0; a < 3; ++a) d2 += (ch.centre[a] - node.centre[a]) * (ch.centre[a] - node.centre[a]);
        worst_sphere = std::max(worst_sphere, std::sqrt(d2) + ch.radius - node.radius);
        if ((ch.child & FF7RT_GLOW_TWO_SIDED) != 0 && (node.child & FF7RT_GLOW_TWO_SIDED) == 0) sides = false;
        if (spread < 3.13f) {
          float ch_axis[3];
          UnitAxis(ch.axis, ch_axis);
          const float cosine =
              std::clamp(axis[0] * ch_axis[0] + axis[1] * ch_axis[1] + axis[2] * ch_axis[2], -1.0f, 1.0f);
          const float ch_spread = TermSpread(ch.cone);
          worst_cone = std::max(worst_cone, std::acos(cosine) + ch_spread - spread);
        }
      }
      worst_light = std::max(worst_light, std::fabs(tree[c].light + tree[c + 1].light - node.light) / node.light);
    }
    bool once = std::all_of(reached.begin(), reached.end(), [](int r) { return r == 1; });
    for (uint32_t i = 0; i < count; ++i) once = once && leaf_of[i] == 1;
    std::printf(
        "glow::BuildTree: %u lights, %zu nodes, %u steps deep; children's spheres past their node's at most "
        "%.4f cm, cones %.5f rad, light sums off %.2e\n",
        count, nodes, stats.depth, worst_sphere, worst_cone, worst_light);
    Check(once, "glow::BuildTree: a light not one leaf, or a node not reached once");
    Check(worst_sphere <= 0.01f && worst_cone <= 4e-3f && worst_light <= 1e-5f && sides,
          "glow::BuildTree: a node's bounds not round its children's");
    // At random points: no child with an importance under a node with none; every light with one walked to.
    int cut_off = 0, unwalked = 0, lit = 0;
    double dead_sum = 0, dead_most = 0;
    for (int trial = 0; trial < 2000; ++trial) {
      float p[3], n[3];
      for (int a = 0; a < 3; ++a) p[a] = 6000 * random() - 3000;
      if (trial % 4 == 0 && count > 0) {  // (near a light: within twice its radius)
        const lamps::Lamp& l = lights[static_cast<uint32_t>(random() * count) % count];
        float d[3];
        unit(d);
        for (int a = 0; a < 3; ++a) p[a] = l.position[a] + d[a] * l.source_radius * 2 * random();
      }
      unit(n);
      for (size_t k = 0; k < nodes; ++k) {
        if ((tree[k].child & FF7RT_GLOW_LEAF) != 0) continue;
        const uint32_t c = tree[k].child & FF7RT_GLOW_INDEX;
        if ((Importance(tree[c], p, n) > 0 || Importance(tree[c + 1], p, n) > 0) && !(Importance(tree[k], p, n) > 0))
          ++cut_off;
      }
      if (!(Importance(tree[0], p, n) > 0)) continue;
      ++lit;
      double dead = 0;
      std::vector<double> chance_of(nodes, 0.0);
      std::vector<std::pair<uint32_t, double>> walk = {{0u, 1.0}};
      while (!walk.empty()) {
        const auto [k, chance] = walk.back();
        walk.pop_back();
        chance_of[k] = chance;
        if ((tree[k].child & FF7RT_GLOW_LEAF) != 0) continue;
        const uint32_t c = tree[k].child & FF7RT_GLOW_INDEX;
        const double ia = Importance(tree[c], p, n), ib = Importance(tree[c + 1], p, n);
        if (!(ia + ib > 0)) {
          dead += chance;
          continue;
        }
        if (ia > 0) walk.push_back({c, chance * ia / (ia + ib)});
        if (ib > 0) walk.push_back({c + 1, chance * ib / (ia + ib)});
      }
      for (size_t k = 0; k < nodes; ++k)
        if ((tree[k].child & FF7RT_GLOW_LEAF) != 0 && Importance(tree[k], p, n) > 0 && !(chance_of[k] > 0)) ++unwalked;
      dead_sum += dead;
      dead_most = std::max(dead_most, dead);
    }
    // A light toward a point far off along a direction it shows: not cut off by its leaf's cone.
    int shown_cut = 0;
    for (size_t k = 0; k < nodes; ++k) {
      if ((tree[k].child & FF7RT_GLOW_LEAF) == 0) continue;
      const lamps::Lamp& l = lights[tree[k].child & FF7RT_GLOW_INDEX];
      const float most = std::max(
          l.spot_scale, std::max(l.extra, std::sqrt(l.direction[0] * l.direction[0] + l.direction[1] * l.direction[1] +
                                                    l.direction[2] * l.direction[2]) -
                                              l.spot_scale - l.extra));
      for (int j = 0; j < 64; ++j) {
        float dir[3];
        unit(dir);
        if (!(glow::Shows(l, dir) > 1e-3f * most)) continue;
        const float p[3] = {l.position[0] + dir[0] * 1e5f, l.position[1] + dir[1] * 1e5f,
                            l.position[2] + dir[2] * 1e5f};
        const float n[3] = {-dir[0], -dir[1], -dir[2]};
        if (!(Importance(tree[k], p, n) > 0)) ++shown_cut;
      }
    }
    std::printf(
        "glow::BuildTree: at 2000 points (%d lit), %d nodes cut off over a child with an importance, %d "
        "lights with an importance not walked to; %d directions a light shows cut off by its cone; a walk ends "
        "on no light at a chance of %.3f on average, %.3f at most\n",
        lit, cut_off, unwalked, shown_cut, lit > 0 ? dead_sum / lit : 0.0, dead_most);
    Check(cut_off == 0 && unwalked == 0 && shown_cut == 0,
          "glow::BuildTree: the walk cuts off a light that may light a point");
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
  {
    ff7rt::lamps::PatternSlots slots;
    ff7rt::lamps::Lamp l{};
    l.inv_radius = 1.0f / 200.0f;
    const auto first = slots.Take(l, 1);
    Check((first & FF7RT_PATTERN_BIT) != 0, "missing pattern key");
    auto stamped = l;
    stamped.key = first;
    Check(ff7rt::lamps::SameLight(stamped, l), "giving a pattern to a light changed its identity");
    float centre[3]{}, radius = 0;
    ff7rt::lamps::ViewSphere(stamped, centre, &radius);
    Check(radius == 200, "patterned lamp uses glow prop bound");
    for (uint32_t i = 1; i < FF7RT_PATTERN_SLOTS; ++i) {
      l.position[0] += 2;
      const auto next = slots.Take(l, 1);
      Check((next & (FF7RT_PATTERN_SLOTS - 1)) == i, "pattern has no distinct slot");
    }
    l.position[0] += 2;
    Check(slots.Take(l, 1) == 0, "replaced a pattern in the same frame");
    Check(slots.Take(stamped, 2) == first, "slot changed on the next frame");
    const auto next = slots.Take(l, 2);
    Check((next & (FF7RT_PATTERN_SLOTS - 1)) == 1 && next != (first | 1), "stale lamp can read the new occupant");
  }
  // The nearest of twenty lamps, drawn far to near, four at a time (NearestPick): in a frame that knows no other the
  // first drawn and all within 20 m, the nearest from the next on. So after frames without a lamp, after a lamp of a
  // frame gone by and after one of no known frame; anew after a cut and after a long while.
  {
    ff7rt::lamps::NearestPick pick;
    const auto taken = [&](uint32_t frame, bool cut) {
      std::string lamps;
      for (int i = 19; i >= 0; --i)
        if (pick.Take(frame, cut, 300.0f * static_cast<float>(i), 0.01f, 4, 8)) lamps += static_cast<char>('a' + i);
      return lamps;
    };
    // (Where no bound is known: two more than the count of the far ones, a to g within 20 m.)
    const std::string first = "tsrqpogfedcba", nearest = "dcba";
    Check(taken(5000, false) == first, "the pick's first frame does not take the first lamps drawn");
    Check(taken(5001, false) == nearest && taken(5002, false) == nearest, "the pick does not take the nearest lamps");
    Check(taken(5005, false) == nearest, "the pick starts anew after two frames without a lamp");
    pick.Take(5004, false, 1e6f, 0.01f, 4, 8);
    pick.Take(0xFFFFFFFFu, false, 1e6f, 0.01f, 4, 8);
    Check(taken(5006, false) == nearest, "a lamp of another frame ends this one's pick");
    Check(taken(5007, true) == first && taken(5008, false) == nearest, "the pick at a camera cut");
    Check(taken(5020, false) == first, "the pick after a long while");
  }
  // The same by the budget, each lamp as large as the screen and the budget four of them: at a cut five of the far
  // ones, then the near ones to four times the budget, no more than that however many there are.
  {
    ff7rt::lamps::NearestPick pick;
    const auto taken = [&](uint32_t frame, bool cut, int near_lamps) {
      std::pair<int, int> counts;
      for (int i = 0; i < 20; ++i)
        counts.first += pick.Take(frame, cut, 5000.0f + static_cast<float>(i), 1.0f, 32, 4) ? 1 : 0;
      for (int i = 0; i < near_lamps; ++i)
        counts.second += pick.Take(frame, cut, 10.0f * static_cast<float>(i), 1.0f, 32, 4) ? 1 : 0;
      return counts;
    };
    Check(taken(100, true, 3) == std::pair(5, 3), "near lamps are left out at a cut for far ones drawn before them");
    Check(taken(101, false, 3) == std::pair(1, 3), "the four nearest are not taken the frame after a cut");
    Check(taken(102, true, 40) == std::pair(5, 11), "near lamps have no limit at a cut");
    Check(taken(103, false, 40) == std::pair(0, 4), "the budget is not kept a frame after a cut");
  }
  // The two spot types in the cabin use the same cone and differ in the game's shadow bit.
  {
    ff7rt::lamps::GameUniforms u{};
    u.inv_radius = 1.0f / 600.0f;
    u.direction[2] = u.color[0] = 1;
    u.spot_angles[0] = 0.866f;
    u.source_radius = 40;
    ff7rt::lamps::Lamp lamp{};
    u.context_bits = 0x83100;
    Check(ff7rt::lamps::FromUniforms(u, &lamp) && lamp.extra == 1, "unshadowed spot lost its fill flag");
    u.source_radius = 25;
    Check(ff7rt::lamps::FromUniforms(u, &lamp) && lamp.extra == 0, "small fixture marked for fill");
    u.source_radius = 40;
    u.context_bits = 0xB3100;
    Check(ff7rt::lamps::FromUniforms(u, &lamp) && lamp.extra == -1, "shadowed spot marked for fill");
    u.context_bits = 0x82900;
    u.spot_angles[0] = -2;
    Check(ff7rt::lamps::FromUniforms(u, &lamp) && lamp.extra == 0, "point lamp marked for fill");
  }
  // replay_lamps.py supplies three independent sets of draws from recent captures,
  // classified by the sphere/cone meshes in RenderDoc. Keep the old fixtures as the
  // default so their byte comparisons and numbers remain reproducible.
  struct Frame {
    std::string folder;
    size_t lights;
    std::set<std::string> radial;
  };
  std::vector<Frame> frames{{"lights_f8775", 7, {"shader3996", "shader3990", "shader80778"}},
                            {"lights_f7739", 18, {"shader3996", "shader3990", "shader80778"}},
                            {"lights_f9367", 0, {}}};
  std::filesystem::path view_file = captures / "meshdispatch_f8775_11450/eid_11450/cb_Mesh_View.bin";
  const bool replay = argc == 14 && std::string(argv[3]) == "--replay";
  if (argc != 3 && !replay) return 2;
  if (replay) {
    view_file = argv[4];
    frames.clear();
    for (int i = 5; i < argc; i += 3) {
      Frame f{argv[i], 0, {}};
      std::istringstream count(argv[i + 1]), shaders(argv[i + 2]);
      if (!(count >> f.lights) || f.lights < 7) return 2;
      std::string ps;
      while (std::getline(shaders, ps, ',')) f.radial.insert(ps);
      if (f.radial.empty()) return 2;
      frames.push_back(f);
    }
  }
  std::vector<ff7rt::lamps::Lamp> kalm_lamps;
  // Whether a capture's light draws are on the disk (their bytes: the readings beside them outlived them).
  const auto dumped = [&](const Frame& fixture) {
    std::error_code none;
    for (const auto& entry : std::filesystem::directory_iterator(captures / fixture.folder, none))
      if (entry.path().filename().string().rfind("uniforms_e", 0) == 0) return true;
    return false;
  };
  if (!replay) {
    const auto lost = std::remove_if(frames.begin(), frames.end(), [&](const Frame& f) { return !dumped(f); });
    for (auto it = lost; it != frames.end(); ++it)
      std::printf("not checked: the light draws of %s (its dump is not on this disk)\n", it->folder.c_str());
    frames.erase(lost, frames.end());
  }
  for (const auto& fixture : frames) {
    if (fixture.radial.empty()) continue;
    const auto& radial = fixture.radial;
    const char* frame = fixture.folder.c_str();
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
    const size_t want_lamps = fixture.lights;
    Check(lamps.size() == want_lamps,
          std::string(frame) + ": " + std::to_string(lamps.size()) + " lamps, not " + std::to_string(want_lamps));
    if (&fixture == &frames.front()) kalm_lamps = lamps;
  }

  // The kept list on Kalm's view (its View at the base pass) and lamps.
  // The list tests deliberately exercise a known number of transitions. The grid
  // and shader checks still cover every lamp in each capture.
  if (replay && kalm_lamps.size() >= 7) kalm_lamps.resize(7);
  float clip[16], pre[3], translated_camera[3] = {}, camera[3];
  if (replay) {
    const std::vector<char> view = Read(view_file);
    if (view.size() < FF7RT_VIEW_STATE_FRAME_INDEX || kalm_lamps.size() != 7) {
      std::printf("FAILED: the capture's View or lamps missing\n");
      return 1;
    }
    memcpy(clip, view.data(), sizeof(clip));  // View_TranslatedWorldToClip, +0
    memcpy(pre, view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
    memcpy(translated_camera, view.data() + FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN, 12);
  } else {
    kalm_lamps = KalmLamps();
    memcpy(clip, kKalmClip, sizeof(clip));
    for (int a = 0; a < 3; ++a) pre[a] = -kKalmCamera[a];
  }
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
    for (const auto& l : v) n += (l.marked & FF7RT_LAMP_MARKED) != 0;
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
                          (given_gone.back().marked & FF7RT_LAMP_MARKED) != 0 &&
                          ff7rt::lamps::SameLight(given_gone.back(), kalm_lamps[0]);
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
      back_marked = (l.marked & FF7RT_LAMP_MARKED) != 0;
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
        *is_marked = (l.marked & FF7RT_LAMP_MARKED) != 0;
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
        if (given_marked) *given_marked = (l.marked & FF7RT_LAMP_MARKED) != 0;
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
  // (Nothing but for what the direct light needs to divide by: lamp_marks.h.)
  Check(first_share < 1e-4f && first_fading_in == 7 && std::fabs(at_fade - 1) < 1e-3f && past_fade == 1 &&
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

  // What path tracing's direct light goes by (lamp_marks.h): the lamps the game drew this update at its own brightness,
  // whatever fade their bounced light is in; which of them were there just so the update before; where each was in the
  // last list. 2026-12-24.
  {
    using namespace ff7rt::lamps;
    // Lamps before the camera, across the view, all surely in it.
    const float ahead[3] = {clip[3], clip[7], clip[11]};
    const float far_enough = 1500 / std::sqrt(ahead[0] * ahead[0] + ahead[1] * ahead[1] + ahead[2] * ahead[2]);
    const auto lamp_at = [&](float across, float source) {
      Lamp l = {};
      for (int a = 0; a < 3; ++a) l.position[a] = camera[a] + ahead[a] * far_enough;
      l.position[0] += across * clip[7] * far_enough / 1500;
      l.position[1] -= across * clip[3] * far_enough / 1500;
      l.inv_radius = 1.0f / 300;
      l.color[0] = l.color[1] = l.color[2] = 5000;
      l.source_radius = source;
      l.spot_cos = -2;
      return l;
    };
    const auto find = [&](const Lamp& want) -> const Lamp* {
      for (const auto& l : list.given())
        if (SameLight(l, want)) return &l;
      return nullptr;
    };
    // The game's brightness as the shader takes it back out of the record (DrawnShare).
    const auto direct = [](const Lamp* l) {
      if (l == nullptr || (l->marked & FF7RT_LAMP_NOT_DRAWN) != 0) return 0.0f;
      const uint32_t share = l->marked >> FF7RT_LAMP_SHARE_SHIFT;
      return share == 0 ? l->color[0] : l->color[0] * (static_cast<float>(FF7RT_LAMP_SHARE_WHOLE) / share);
    };
    const auto steady = [](const Lamp* l) { return l != nullptr && (l->marked & FF7RT_LAMP_STEADY) != 0; };
    bool linked = true;
    std::vector<Lamp> last;
    const auto update = [&](const std::vector<Lamp>& now_drawn, double at) {
      last = list.given();
      list.Update(now_drawn, clip, pre, camera, at, coming);
      linked &= list.before().size() == list.given().size() && list.remap().size() == last.size();
      for (size_t i = 0; linked && i < list.before().size(); ++i)
        linked &= list.before()[i] == ~0u || list.remap()[list.before()[i]] == i;
      for (size_t i = 0; linked && i < list.remap().size(); ++i)
        linked &= list.remap()[i] == ~0u || list.before()[list.remap()[i]] == i;
    };
    const Lamp still = lamp_at(-300, 10), switched = lamp_at(300, 10);
    list.Clear();
    update({still}, 0);
    const bool new_whole = direct(find(still)) == 5000 && !steady(find(still));
    update({still}, tick);
    const bool then_steady = direct(find(still)) == 5000 && steady(find(still));
    // Switched on in view: its bounced light comes in over a second, its direct light is the game's from the first.
    float least = 1e9f, most = 0, share_at_first = 0;
    bool first_steady = true, later_steady = true;
    int coming_in = 0;
    for (int i = 0; i < 60; ++i) {
      update({still, switched}, (2 + i) * tick);
      const Lamp* l = find(switched);
      least = std::min(least, direct(l));
      most = std::max(most, direct(l));
      if (i == 0) share_at_first = l != nullptr ? l->color[0] / 5000 : -1.0f, first_steady = steady(l);
      else later_steady &= steady(l);
      coming_in += l != nullptr && l->color[0] < 4999;
    }
    std::printf(
        "the direct light's lamps: one switched on %.1f to %.1f of its 5000 over the %d updates its bounced light "
        "came in (from %.5f)\n",
        least, most, coming_in, share_at_first);
    Check(new_whole && then_steady && least > 4990 && most < 5010 && coming_in >= 30 && share_at_first < 0.01f &&
              !first_steady && later_steady,
          "the lamps drawn this update are not given at the game's brightness, or not known as new and steady");
    // A little dimmer: not steady that once. Off: not drawn from that very update, while its bounced light goes.
    auto dimmed = still;
    for (float& v : dimmed.color) v *= 0.9f;
    update({dimmed, switched}, 70 * tick);
    const bool dim_seen = !steady(find(still)) && std::fabs(direct(find(still)) - 4500) < 1 && steady(find(switched));
    update({dimmed, switched}, 71 * tick);
    const bool dim_steady = steady(find(still));
    bool dark = true, bounced = false;
    for (int i = 0; i < 20; ++i) {
      update({dimmed}, (72 + i) * tick);
      dark &= direct(find(switched)) == 0;
      bounced |= i > 5 && find(switched) != nullptr && find(switched)->color[0] > 500;
    }
    Check(dim_seen && dim_steady && dark && bounced,
          "a dimmer lamp counts as steady, or one switched off still lights directly");
    // Carried along, 40 cm an update past a lamp that stands: the same lamp all the way, whole, never coming in anew.
    list.Clear();
    update({still, switched}, 0);
    update({still, switched}, tick);
    auto carried = switched;
    bool whole = true, one = true;
    uint32_t came = 0, moved_count = 0;
    for (int i = 0; i < 14; ++i) {
      carried.position[0] -= 40 * clip[7] * far_enough / 1500;
      carried.position[1] += 40 * clip[3] * far_enough / 1500;
      update({still, carried}, (2 + i) * tick);
      const Lamp* l = find(carried);
      whole &= l != nullptr && l->color[0] == 5000 && !steady(l) && steady(find(still));
      one &= list.lamps().size() == 2;
      came += list.stats().came;
      moved_count += list.stats().followed;
    }
    std::printf("a lamp carried 14 updates past another: found moved %u times, %u came anew, %s\n", moved_count, came,
                whole ? "its light whole" : "ITS LIGHT NOT WHOLE");
    Check(whole && one && came == 0 && moved_count == 14, "a lamp that moves is not the same lamp");
    // The lamps of a cutscene's shot: the next shot, looking the other way, lets go a studio light and what was lit for
    // the one shot; it keeps the town's own fixtures, those seen longer and those seen in another shot too.
    const Lamp studio = lamp_at(-200, 40), bulb = lamp_at(-100, 10), lantern = lamp_at(0, 10), old = lamp_at(100, 10);
    for (const bool twice : {false, true}) {
      list.Clear();
      const auto look = [&](const float* at_view, const std::vector<Lamp>& now_drawn, double at, bool cut) {
        if (cut) list.NewView();
        list.Update(now_drawn, at_view, pre, camera, at, coming);
      };
      look(clip, {lantern, old}, 0, true);
      look(clip, {old}, 1, true);  // (the lantern goes with that cut: it is in this view, and not drawn)
      look(clip, {lantern, old}, 2, true);
      look(clip, {studio, bulb, lantern, old}, 20, true);
      look(clip, {studio, bulb, lantern, old}, 20 + tick, twice);  // (a cut's second frame called a new view too)
      look(clip, {studio, bulb, lantern, old}, 20 + 2 * tick, false);
      look(behind, {}, 25, true);
      const bool rig_gone = find(studio) == nullptr || find(studio)->color[0] == 0;
      const bool bulb_gone = find(bulb) == nullptr || find(bulb)->color[0] == 0;
      const bool town_kept = find(lantern) != nullptr && find(lantern)->color[0] == 5000 && find(old) != nullptr &&
                             find(old)->color[0] == 5000;
      const uint32_t let_go = list.stats().dropped_shot;
      std::printf(
          "a cut away%s: %u lamps let go with their shot; the studio light %s, the shot's bulb %s, the town's %s\n",
          twice ? ", the shot's second frame a new view too" : "", let_go, rig_gone ? "gone" : "KEPT",
          bulb_gone ? "gone" : "KEPT", town_kept ? "kept" : "GONE");
      Check(rig_gone && bulb_gone && town_kept && let_go == 2,
            "a cut keeps the last shot's lamps, or lets go the town's");
    }
    // What a cut told of (NewView's `shot`) leaves in the marks: its count, on the lamps it brings, takes or dims to
    // less than half; none on those that stay, on a flame that flickers, on one that comes between two cuts, or at a
    // cut that is not told of. And the box round where it changed the light.
    {
      list.Clear();
      constexpr int kNoCut = -2;
      const auto look = [&](const std::vector<Lamp>& now_drawn, double at, int shot) {
        if (shot != kNoCut) list.NewView(shot);
        list.Update(now_drawn, clip, pre, camera, at, coming);
        return list.stats().cut;
      };
      const auto told = [&](const Lamp& lamp) {  // the count its mark has, -1: none
        const Lamp* l = find(lamp);
        return l == nullptr || (l->marked & FF7RT_LAMP_CUT) == 0
                   ? -1
                   : static_cast<int>((l->marked >> FF7RT_LAMP_SHOT_SHIFT) & 255u);
      };
      const bool untold = look({lantern, old}, 0, -1) == 0 && told(lantern) == -1 && told(old) == -1;
      const bool brought =
          look({lantern, old, studio}, 1, 254) == 1 && told(studio) == 254 && told(lantern) == -1 && told(old) == -1;
      const bool between =
          look({lantern, old, studio, bulb}, 1 + tick, kNoCut) == 0 && told(bulb) == -1 && told(studio) == 254;
      auto dimmer = old;
      for (float& v : dimmer.color) v *= 0.4f;
      auto flicker = lantern;
      for (float& v : flicker.color) v *= 0.8f;
      const bool changed = look({flicker, dimmer, bulb}, 20, 0) == 2 && told(studio) == 0 && told(dimmer) == 0 &&
                           told(flicker) == -1 && told(bulb) == -1;
      const auto held = [&](const Lamp& lamp) {  // twice its reach, in the box of the last update
        float centre[3], radius = 0;
        CullSphere(lamp, centre, &radius);
        const Stats& s = list.stats();
        bool in = true;
        for (int a = 0; a < 3; ++a)
          in = in && s.cut_low[a] <= centre[a] - 2 * radius && s.cut_high[a] >= centre[a] + 2 * radius;
        return in;
      };
      const bool where = held(studio) && held(dimmer);
      const Lamp* gone = find(studio);
      const bool marked = gone != nullptr && gone->color[0] == 0 && (gone->marked & FF7RT_LAMP_MARKED) != 0;
      const uint32_t none = look({lantern, dimmer, bulb}, 21, 1);
      const bool nowhere = list.stats().cut_low[0] > list.stats().cut_high[0];
      for (int i = 0; i < 640; ++i) look({lantern, dimmer, bulb}, 21 + (i + 1) * tick, kNoCut);
      const bool over = told(dimmer) == -1 && told(studio) == -1;
      std::printf(
          "a cut's marks: untold %s; a lamp brought %s; one between two cuts %s; one taken and one dimmed, by another "
          "that flickers, %s, their box %s; a cut that changes none, %u lamps; gone with the lamps' marks: %s\n",
          untold ? "none" : "SOME", brought ? "right" : "WRONG", between ? "none" : "ONE",
          changed && marked ? "right" : "WRONG", where && nowhere ? "right" : "WRONG", none, over ? "yes" : "NO");
      Check(untold && brought && between && changed && marked && where && nowhere && none == 0 && over,
            "the marks of a cut");
    }
    Check(linked, "the lamps' places then and now are not each other's inverse");
  }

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
  const float start_distance = replay ? 15025.0f : 15000.0f;
  std::vector<ff7rt::lamps::Lamp> row(kRow);
  for (int k = 0; k < kRow; ++k) {
    row[k] = kalm_lamps[0];
    row[k].marked = 0;
    // A new capture can begin with a tiny light or a spotlight facing away.
    // Fix the synthetic row's extent so several lamps straddle the near plane,
    // and start one update outside the 150 m cutoff. Exactly on the cutoff,
    // rounding of the world position can admit lamp zero before any history.
    if (replay) {
      row[k].inv_radius = 1.0f / 400;
      row[k].spot_cos = -2;
    }
    for (int a = 0; a < 3; ++a) row[k].position[a] = camera[a] + forward[a] * (start_distance + 50.0f * k);
  }
  for (int pass = 0; pass < 2; ++pass) {
    auto rule = pass == 0 ? fading : coming;
    // Exercise the original 512-lamp pressure case even on a larger upload slot.
    rule.max_kept = 512;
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
        const int k = static_cast<int>(std::lround((along - start_distance) / 50.0f));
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

  // The ship draws 529 lights simultaneously. Check a whole slot, duplicate
  // draws straddling the 16 cm lookup boundary and a reversal of their order.
  {
    using namespace ff7rt::lamps;
    KeptList hall;
    std::vector<Lamp> dense;
    for (unsigned i = 0; i < kMaxLamps; ++i) {
      Lamp l = kalm_lamps[0];
      l.position[0] = 16.0f * (static_cast<int>(i % 64) - 32) - 0.25f;
      l.position[1] = 40.0f * (i / 64);
      l.position[2] = 0;
      dense.push_back(l);
      l.position[0] += 0.5f;
      dense.push_back(l);
    }
    hall.Update(dense, clip, pre, camera, 0, coming);
    Check(hall.lamps().size() == kMaxLamps && hall.stats().over == 0 && hall.stats().drawn == kMaxLamps,
          "dense room lost a lamp or counted duplicates");
    const auto kept = hall.given();
    std::reverse(dense.begin(), dense.end());
    hall.Update(dense, clip, pre, camera, tick, coming);
    Check(hall.lamps().size() == kept.size() && !hall.stats().came && !hall.stats().over,
          "a reordered draw changed the retained set");
    for (size_t i = 0; i < kept.size(); ++i) {
      const size_t next = hall.remap()[i];
      Check(next < hall.given().size() && SameLight(kept[i], hall.given()[next]),
            "a reordered light did not keep its identity");
    }
    dense.clear();
    // Replace every lamp. The previously kept lights are still fading in the
    // upload. Exercise the full capacity without cutting the last fade short.
    for (auto lamp : kept) {
      lamp.position[0] += 16384.0f;
      dense.push_back(lamp);
    }
    Settings test = coming;
    test.reach = 1.0f;
    hall.Update(dense, clip, pre, camera, 2 * tick, test);
    Check(hall.given().size() == kMaxGiven && hall.stats().fading_out == kMaxLamps,
          "a complete replacement clipped the outgoing light");
    std::printf("Dense room: %zu retained, %u fading, %zu available\n", hall.lamps().size(), hall.stats().fading_out,
                hall.given().size());
  }

  // The lamps' world grid, check 1: every lamp that lights a point in the point's cell's list, its own light among
  // those that the direct light reads and the light it has beside that among those drawn from. Build 45: each cell's
  // lists in their order and counted (lamp_marks.h); a grid past kGridMaxEntries coarsened, not dropped. `coarse`:
  // whether the grid must have been coarsened (and kept).
  const auto check_grid = [&](const std::string& name, const std::vector<ff7rt::lamps::Lamp>& lamps,
                              std::optional<bool> coarse) {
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
    const auto live = [](const ff7rt::lamps::Lamp& l) { return l.color[0] > 0 || l.color[1] > 0 || l.color[2] > 0; };
    const auto lifted = [](const ff7rt::lamps::Lamp& l) { return !(l.spot_cos > -2) && l.spot_scale > 0; };
    struct Cell {
      uint32_t first = 0, own = 0, plain = 0, lifted = 0, gone = 0;
    };
    const auto cell_at = [&](size_t k) {
      uint32_t w[2] = {};
      memcpy(w, grid.data() + 32 + k * 8, 8);
      return Cell{w[0] & 0xFFFF, w[0] >> FF7RT_LAMP_CELL_OWN_SHIFT, w[1] & FF7RT_LAMP_CELL_MOST,
                  w[1] >> FF7RT_LAMP_CELL_LIFTED_SHIFT & FF7RT_LAMP_CELL_MOST, w[1] >> FF7RT_LAMP_CELL_GONE_SHIFT};
    };
    const auto entry = [&](size_t k) {
      uint32_t e = 0;
      memcpy(&e, grid.data() + entries_at + k * 4, 4);
      return e;
    };
    // Every cell: the lamps with one light, those with another beside it, the gone ones; the chances of the second,
    // summed up, rise to 1; the counts sum to the entries.
    uint32_t bad_order = 0, bad_chance = 0, most = 0, most_own = 0, most_lifted = 0;
    size_t summed = 0;
    for (uint32_t k = 0; k < cells; ++k) {
      const Cell c = cell_at(k);
      const uint32_t all = c.plain + c.lifted + c.gone;
      summed += all;
      most = std::max(most, all);
      most_own = std::max(most_own, c.own);
      most_lifted = std::max(most_lifted, c.lifted);
      bad_order += c.own < c.plain || c.own > c.plain + c.lifted;
      uint32_t before = 0;
      for (uint32_t k2 = 0; k2 < all; ++k2) {
        const uint32_t e = entry(size_t{c.first} + k2), idx = e & 0xFFFF, sum = e >> 16;
        const bool drawn = k2 >= c.plain && k2 < c.plain + c.lifted;
        bad_order += idx >= lamps.size() || live(lamps[idx]) != (k2 < c.plain + c.lifted) ||
                     (live(lamps[idx]) && lifted(lamps[idx]) != drawn);
        // (In the lamps' order within each list, so that nothing moves from one frame to the next.)
        if (k2 != 0 && k2 != c.plain && k2 != c.own && k2 != c.plain + c.lifted)
          bad_order += idx <= (entry(size_t{c.first} + k2 - 1) & 0xFFFF);
        bad_chance += drawn ? sum <= before || (k2 + 1 == c.plain + c.lifted && sum != 65535) : sum != 0;
        if (drawn) before = sum;
      }
    }
    // What a lamp brings world point p, for each unit of its colour (lamps.hlsli's tests before the shadow ray: its
    // window, the source sphere, a spot's cone; whatever the surface's facing): by its own light, and by that beside
    // it.
    const auto lights = [&](const ff7rt::lamps::Lamp& l, const float p[3], float* added) {
      *added = 0;
      float to[3], d2 = 0;
      for (int a = 0; a < 3; ++a) {
        to[a] = l.position[a] - p[a];
        d2 += to[a] * to[a];
      }
      const auto window = [&](float inv_radius) {
        const float x = d2 * inv_radius * inv_radius, w = x < 1 ? 1 - x * x : 0;
        return w * w;
      };
      if (d2 < l.source_radius * l.source_radius || !(d2 > 1e-4f)) return false;
      if (lifted(l)) *added = l.spot_scale * window(l.inv_radius) / (d2 + l.direction[1]);
      if (!(window(lifted(l) ? l.direction[0] : l.inv_radius) > 0)) return false;
      if (!(l.spot_cos > -2)) return true;
      const float r = 1 / std::sqrt(d2);
      const float c = (to[0] * l.direction[0] + to[1] * l.direction[1] + to[2] * l.direction[2]) * r;
      return (c - l.spot_cos) * l.spot_scale > 0;
    };
    uint32_t points = 0, lit_pairs = 0, missing = 0, outside_lit = 0, drawn_points = 0;
    double listed = 0, listed_own = 0, spread = 0, spread_even = 0, spread_most = 0;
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
        Cell c;
        int cell[3] = {};
        for (int a = 0; a < 3 && cells != 0; ++a) {
          cell[a] = static_cast<int>(std::floor((p[a] - origin[a]) * inv_cell));
          in_grid = in_grid && cell[a] >= 0 && cell[a] < static_cast<int>(dims[a]);
        }
        if (in_grid) c = cell_at((size_t{static_cast<uint32_t>(cell[2])} * dims[1] + cell[1]) * dims[0] + cell[0]);
        const auto find = [&](uint32_t i, uint32_t from, uint32_t to) {
          for (uint32_t k2 = from; k2 < to; ++k2)
            if ((entry(size_t{c.first} + k2) & 0xFFFF) == i) return static_cast<int>(k2);
          return -1;
        };
        double sum = 0, by_chance = 0, squares = 0;
        for (uint32_t i = 0; i < lamps.size(); ++i) {
          float added = 0;
          const bool own = lights(lamps[i], p, &added);
          if (!own && !(added > 0)) continue;
          ++lit_pairs;
          if (cells != 0 && !in_grid) {
            ++outside_lit;
            continue;
          }
          if (cells == 0) continue;
          missing += own && find(i, live(lamps[i]) ? 0 : c.plain + c.lifted,
                                 live(lamps[i]) ? c.own : c.plain + c.lifted + c.gone) < 0;
          if (!(added > 0) || !live(lamps[i])) continue;
          const int at = find(i, c.plain, c.plain + c.lifted);
          missing += at < 0;
          if (at < 0) continue;
          const uint32_t before = at > static_cast<int>(c.plain) ? entry(size_t{c.first} + at - 1) >> 16 : 0;
          const double chance = ((entry(size_t{c.first} + at) >> 16) - before) / 65535.0;
          const double light = added * ff7rt::lamps::Candela(lamps[i]);
          sum += light;
          squares += light * light;
          by_chance += light * light / chance;
        }
        if (sum * 1e4 / 3.14159265 >= 1) {  // (a nit at the least: at the ends of their reach a ratio says nothing)
          // One lamp drawn, its light over its chance: the square's mean over the mean's square, 1 for the best there
          // is.
          const double one = by_chance / (sum * sum);
          spread += one;
          spread_even += squares * c.lifted / (sum * sum);
          spread_most = std::max(spread_most, one);
          ++drawn_points;
        }
        listed += in_grid ? c.plain + c.lifted + c.gone : 0;
        listed_own += in_grid ? c.own : 0;
      }
    }
    const size_t live_lamps = static_cast<size_t>(std::count_if(lamps.begin(), lamps.end(), live));
    std::printf(
        "%s's grid: %zu lamps (%zu live), %u x %u x %u cells of %.0f cm (coarsened %u times), %zu entries (%zu "
        "bytes), at most %u lamps in a cell (%u by their own light, %u by the light beside it); at %u points through "
        "the lamps' spheres a cell lists %.2f lamps on average, %.2f of them by their own light; %u lamp-point pairs "
        "lit, %u not in the point's cell's list, %u outside the grid; %u entries out of their order, %u chances "
        "wrong\n",
        name.c_str(), lamps.size(), live_lamps, dims[0], dims[1], dims[2], cells != 0 ? 1 / inv_cell : 0.0f,
        stats.coarsened, entries, grid.size(), most, most_own, most_lifted, points, points != 0 ? listed / points : 0.0,
        points != 0 ? listed_own / points : 0.0, lit_pairs, missing, outside_lit, bad_order, bad_chance);
    Check(cells != 0 && cells <= ff7rt::lamps::kGridMaxCells && entries <= ff7rt::lamps::kGridMaxEntries &&
              grid.size() <= ff7rt::lamps::kGridMaxBytes,
          name + ": the grid is not made or past its caps");
    Check(missing == 0 && outside_lit == 0, name + ": a lamp that lights a point is not in its cell");
    Check(bad_order == 0 && summed == entries, name + ": a cell's lists out of their order or not counted");
    Check(bad_chance == 0, name + ": the chances of a cell's lamps do not sum up to 1");
    Check(stats.entries == entries && stats.most == most && stats.most_own == most_own &&
              stats.most_lifted == most_lifted && stats.dims[0] == dims[0] && stats.dims[1] == dims[1] &&
              stats.dims[2] == dims[2],
          name + ": the grid's stats are not what it holds");
    if (coarse) Check(*coarse == (stats.coarsened != 0), name + (*coarse ? ": not coarsened" : ": coarsened"));
    if (drawn_points == 0) return;
    spread /= drawn_points, spread_even /= drawn_points;
    std::printf(
        "  one of the lamps with a light beside their own drawn at %u points: its square's mean %.2f of the best "
        "there is (at most %.1f), %.2f for one drawn as often as any other\n",
        drawn_points, spread, spread_most, spread_even);
    // (The saved frames' own: 1.5 in Kalm's inn, 2.3 in the ship's hall with its 529 lamps, 2.9 beside as many gone.
    // The cells of a grid coarsened again and again, by more lamps than any level has, are wider than a lamp's light
    // reaches: there it is still to be well better than any lamp as often as another.)
    Check(spread < (stats.coarsened > 1 ? spread_even * 0.8 : 3) && spread <= spread_even * 1.05,
          name + ": the lamps are not drawn as they light a cell");
  };
  // The same lamps with the light that they are given beside their own, in a picture as bright as Kalm's inn.
  const auto lift = [](std::vector<ff7rt::lamps::Lamp> lamps) {
    const ff7rt::lamps::LiftSettings rule;
    std::vector<ff7rt::lamps::Lift> lifts;
    ff7rt::lamps::LiftsFor(lamps, 128, rule, &lifts);
    for (size_t i = 0; i < lamps.size(); ++i) ff7rt::lamps::GiveLift(lifts[i], rule, &lamps[i]);
    return lamps;
  };
  std::vector<ff7rt::lamps::Lamp> lamps_9367;
  for (const auto& fixture : frames) {
    const char* frame = fixture.folder.c_str();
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
    check_grid(std::string(frame) + ", lifted", lift(lamps), {});
    if (&fixture == &frames.back()) lamps_9367 = lamps;
  }
  // (Kalm's lamps where the captures are not here, a third of their reach, as a bar's: in rows, as a replay's few.)
  if (lamps_9367.empty())
    for (auto lamp : kalm_lamps) {
      lamp.inv_radius *= 3;
      lamps_9367.push_back(lamp);
    }
  if (lamps_9367.size() < 127) {
    // Keep the stress count of at least 130 live lamps even on smaller views.
    const size_t n = lamps_9367.size();
    for (size_t i = n; i < 130; ++i) {
      auto lamp = lamps_9367[i % n];
      lamp.position[1] += 300.0f * (i / n);
      lamps_9367.push_back(lamp);
    }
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
    check_grid("lights_f9367 and as many gone, lifted", lift(lamps), {});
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
    check_grid("lights_f9367 four times over, twice as large, lifted", lift(crowd), true);
  }
  GlowChecks(clip, pre, camera, translated_camera);
  TreeChecks();
  if (g_failures == 0) std::printf("PASS\n");
  return g_failures == 0 ? 0 : 1;
}
