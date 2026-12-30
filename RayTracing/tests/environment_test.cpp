// What a scene holds of the environment (src/capture/group_instances.hlsl) against the same worked out here in doubles,
// on a frame's whole view: the control points the game's own size test keeps in this view, in the order of their
// groups, each with its transform, its BLAS, its first mesh record and whether it is forced opaque; nothing else in the
// room left over; and what is read back of it, down to where each group's instances begin.
//   - in a shot's first scene, which has room for every point as far as the table goes, with a least size that leaves
//     out six points in ten;
//   - in the next ones, whose room follows what the first was read back to need;
//   - then with the game's own least size, more points than those have room for: the smallest on screen are left out,
//     and only them, also once the room has followed as far as it goes;
//   - with every size: what comes last in the table has no place.
// environment_test <survey reference> <depth dump folder> <the base pass's View> <draws reference>
//                  [--more <survey reference>]... [--gbv]      (tools/rdc/replay_scene.py, environment)
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "capture/group_instances.h"
#include "gpu/view_layout.h"
#include "group_reference.hpp"
#include "kalm_scene.hpp"

namespace {

using ff7rt::PassKind;
using ff7rt::test::FakeGame;
using ff7rt::test::LoadAt;

// A control point the scene may hold.
struct Point {
  uint64_t group = 0, blas = 0;
  uint32_t record = 0;
  bool opaque = false;
  float transform[12] = {};
  double times = 0;  // the least size it is of, at the game's own least size
};

// 2 log2 of how many times the least size a point is of: its step is one more than the whole of it.
double Halves(const Point& p, double least) {
  return 2 * std::log2(p.times / least);
}

int LastStep(double halves) {
  return halves > 0 ? 1 + static_cast<int>(std::min(halves, FF7RT_STEPS - 2.0)) : 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 5) {
    std::fprintf(stderr, "environment_test <survey> <depth folder> <view> <draws> [--more <survey>]... [--gbv]\n");
    return 2;
  }
  ff7rt::test::KalmScene scene;
  bool gbv = false;
  for (int i = 5; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    else if (std::string(argv[i]) == "--more" && i + 1 < argc) scene.more_surveys.emplace_back(argv[++i]);
  }
  std::string error;
  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.max_instances = 100000;  // Kalm's view has 126,967 control points, the street's 45,232
  if (!scene.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error, "", true, settings)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  scene.CaptureMasks();  // so that some instances are forced opaque and others are not
  scene.Compact();
  ff7rt::test::Gpu& gpu = scene.gpu;
  ff7rt::test::Checks& check = scene.check;
  ff7rt::capture::Manager& manager = scene.manager;
  auto& frames = scene.frames();

  // The view: its projection's scale of x, its camera and the shift to its translated world.
  const auto view = [&](size_t at) { return double{LoadAt<float>(frames.view_bytes, at)}; };
  double scale = 0, camera[3], shift[3];
  for (int k = 0; k < 3; ++k) {
    scale += std::pow(view(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP + 16 * k), 2);
    camera[k] = view(FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN + 4 * k);
    shift[k] = view(FF7RT_VIEW_PRE_VIEW_TRANSLATION + 4 * k) + double{frames.depth_info.origin[k]};
  }
  // Every group in use, by fingerprint, with the least size its culling pass keeps ($Globals +140, where +136 is 1).
  std::map<uint64_t, double> least;
  std::vector<const FakeGame*> games = {&scene.game};
  for (const auto& g : scene.more_games) games.push_back(g.get());
  for (const FakeGame* g : games) {
    float w = 0, one = 0;
    const uint32_t bits[2] = {g->GlobalsWord(PassKind::kCulling, 136), g->GlobalsWord(PassKind::kCulling, 140)};
    std::memcpy(&one, &bits[0], 4);
    std::memcpy(&w, &bits[1], 4);
    check(one == 1 && w > 0, "a culling pass with no least size");
    for (const auto& [e, x] : g->expected[static_cast<int>(PassKind::kCulling)].elements)
      if (manager.Ready(x.fingerprint)) {
        double& known = least[x.fingerprint];
        known = known > 0 ? std::min(known, double{w}) : w;
      }
  }
  // Their control points as our copies hold them.
  const std::vector<uint8_t> copies = gpu.Read(manager.copies(), manager.copies()->GetDesc().Width);
  const std::vector<uint8_t> records = gpu.Read(manager.records(), manager.records()->GetDesc().Width);
  std::vector<Point> points;
  uint32_t all_points = 0;
  for (const auto& [fingerprint, w] : least) {
    ff7rt::capture::Manager::GroupView group;
    uint32_t points_at = 0, point_bytes = 0, prefabs_at = 0, prefab_bytes = 0;
    const uint32_t first_record = manager.RecordsOf(fingerprint);
    if (!manager.GroupOf(fingerprint, &group) || first_record == ~0u ||
        !manager.CopyOf(fingerprint, PassKind::kCulling, 0, &points_at, &point_bytes) ||
        !manager.CopyOf(fingerprint, PassKind::kCulling, 1, &prefabs_at, &prefab_bytes)) {
      check(false, "a group in use without its copies or records");
      continue;
    }
    all_points += point_bytes / 32;
    for (uint32_t at = points_at; at < points_at + point_bytes; at += 32) {
      const uint32_t prefab = LoadAt<uint32_t>(copies, at) & 0x3FFFFFFFu;
      if (prefab >= group.blas.size() || group.blas[prefab] == 0) continue;
      Point p;
      p.group = fingerprint;
      p.blas = group.blas[prefab];
      const auto [first, last] = group.prefabs[prefab];
      p.record = first_record + first;
      p.opaque = last - first < 256;
      for (uint32_t m = first; m <= last && p.opaque; ++m) {
        const uint32_t mask = LoadAt<uint32_t>(records, size_t{first_record + m} * 8 + 4);
        p.opaque = mask >> 30 != 3 && mask != 0x40000001u;
      }
      double q[4], place[3], sphere[4], length = 0, away = 0;
      for (int k = 0; k < 4; ++k) q[k] = double{LoadAt<float>(copies, at + 16 + 4 * k)}, length += q[k] * q[k];
      for (int k = 0; k < 4; ++k)
        sphere[k] = double{LoadAt<float>(copies, prefabs_at + size_t{prefab} * 144 + 96 + 4 * k)};
      for (int k = 0; k < 3; ++k)
        place[k] = double{LoadAt<float>(copies, at + 4 + 4 * k)} + double{group.origin[k]} + shift[k];
      if (!(length >= 0.9 && length <= 1.1)) continue;  // no rigid placement
      const double x = q[0], y = q[1], z = q[2], s = q[3];
      const double rotation[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - s * z), 2 * (x * z + s * y)},
                                     {2 * (x * y + s * z), 1 - 2 * (x * x + z * z), 2 * (y * z - s * x)},
                                     {2 * (x * z - s * y), 2 * (y * z + s * x), 1 - 2 * (x * x + y * y)}};
      for (int r = 0; r < 3; ++r) {
        double centre = place[r];
        for (int c = 0; c < 3; ++c) {
          centre += rotation[r][c] * sphere[c];
          p.transform[4 * r + c] = static_cast<float>(rotation[r][c]);
        }
        p.transform[4 * r + 3] = static_cast<float>(place[r]);
        away += (centre - camera[r]) * (centre - camera[r]);
      }
      constexpr double kOfProjection = 8.0 / 9.0;
      p.times = 4 * sphere[3] * sphere[3] * kOfProjection * kOfProjection * scale / std::max(away, 1.0) / w;
      points.push_back(p);
    }
  }
  std::printf("%zu groups, %u control points, %zu with something to place\n", least.size(), all_points, points.size());

  // The scene of the next frame's sun draw: what it holds, and what is read back of it some frames later.
  struct Seen {
    uint32_t room = 0, serial = 0;
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instances;
  };
  Seen seen;
  uint64_t instances_at = 0;
  frames.sun_scene = true;
  frames.at_sun_draw = [&](ID3D12GraphicsCommandList*, const ff7rt::capture::Manager::SceneView& s) {
    seen.room = s.environment_instances;
    seen.serial = s.serial;
    instances_at = s.instances - manager.instances()->GetGPUVirtualAddress();
  };
  const auto next_scene = [&] {
    frames.Run();
    const std::vector<uint8_t> bytes = gpu.Read(manager.instances(), size_t{seen.room} * 64, instances_at);
    seen.instances.resize(seen.room);
    std::memcpy(seen.instances.data(), bytes.data(), bytes.size());
  };
  // `seen` against the points at `percent` of the game's least size (0: every size). What the size test leaves open by
  // rounding may be in it or not.
  const auto compare = [&](const char* what, double percent) {
    constexpr double kRounding = 1e-3;  // of a step
    std::vector<double> halves(points.size(), FF7RT_STEPS);
    std::array<uint32_t, FF7RT_STEPS + 1> surely{}, perhaps{};
    for (size_t i = 0; i < points.size(); ++i) {
      if (percent > 0) halves[i] = Halves(points[i], percent / 100);
      for (int s = 1; s <= LastStep(halves[i] - kRounding); ++s) ++surely[static_cast<size_t>(s)];
      for (int s = 1; s <= LastStep(halves[i] + kRounding); ++s) ++perhaps[static_cast<size_t>(s)];
    }
    int step = 1;
    while (step < FF7RT_STEPS - 1 && surely[static_cast<size_t>(step)] > seen.room) ++step;
    const auto s = static_cast<size_t>(step);
    const bool cut_off = surely[s] > seen.room;  // no step has room for all
    check(cut_off || perhaps[s] <= seen.room, std::string(what) + ": the step is a matter of rounding");
    uint32_t at = 0, wrong = 0;
    std::map<uint64_t, uint32_t> begins;  // each group's first instance
    const auto same = [&](const D3D12_RAYTRACING_INSTANCE_DESC& d, const Point& p) {
      for (int k = 0; k < 12; ++k)
        if (!(std::abs(d.Transform[k / 4][k % 4] - p.transform[k]) <= (k % 4 == 3 ? 0.1f : 1e-5f))) return false;
      return d.AccelerationStructure == p.blas && d.InstanceID == (p.record & 0xFFFFFFu) && d.InstanceMask == 0x73 &&
             d.InstanceContributionToHitGroupIndex == 0 && d.Flags == (p.opaque ? 7u : 3u);
    };
    for (size_t i = 0; i < points.size(); ++i) {
      begins.emplace(points[i].group, at);
      if (at == seen.room || LastStep(halves[i] + kRounding) < step) continue;
      if (same(seen.instances[at], points[i])) ++at;
      else wrong += LastStep(halves[i] - kRounding) >= step;
    }
    const uint32_t placed = at;
    for (; at < seen.room; ++at) {
      const D3D12_RAYTRACING_INSTANCE_DESC none = {};
      wrong += std::memcmp(&seen.instances[at], &none, sizeof(none)) != 0;
    }
    const auto opaque = std::count_if(seen.instances.begin(), seen.instances.end(), [](const auto& d) {
      return (d.Flags & D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE) != 0;
    });
    check(wrong == 0, std::string(what) + ": " + std::to_string(wrong) + " instances wrong or missing");
    // What comes back of it.
    ff7rt::capture::Manager::EnvironmentView read;
    const Seen of = seen;
    for (int i = 0; i < 10 && read.serial == 0; ++i) {
      if (i != 0) frames.Run();
      read = manager.EnvironmentOf(of.serial);
    }
    check(read.serial == of.serial && read.room == of.room && read.points == all_points &&
              read.step == static_cast<uint32_t>(step) && read.placed == placed && read.wanted >= surely[1] &&
              read.wanted <= perhaps[1],
          std::string(what) + ": read back as step " + std::to_string(read.step) + ", " + std::to_string(read.placed) +
              " placed of " + std::to_string(read.wanted) + " wanted and " + std::to_string(read.points) + " points");
    uint32_t begin_wrong = read.groups_at.size() != least.size();
    for (const auto& [first, fingerprint] : read.groups_at)
      begin_wrong += begins.count(fingerprint) != 0 && std::min(begins[fingerprint], placed) != first;
    check(begin_wrong == 0, std::string(what) + ": where the groups begin");
    std::printf(
        "%s: %u of the %u points the size test keeps placed, at step %d, in room for %u (%lld forced opaque); %u "
        "wrong\n",
        what, placed, surely[1], step, of.room, static_cast<long long>(opaque), wrong);
    return surely[1];
  };
  const uint32_t most = std::min(all_points, settings.max_instances);
  // (What rounding leaves open can move the room by one step at the most.)
  const auto room_is = [&](uint32_t wanted) {
    const auto of = [&](uint32_t n) { return std::min(most, (n + n / 4 + 4096 + 4095) & ~4095u); };
    return seen.room >= of(wanted) && seen.room <= of(wanted + 64);
  };
  // The least size that leaves four points in ten, in whole percents of the game's.
  std::vector<double> times;
  for (const Point& p : points) times.push_back(p.times);
  std::sort(times.begin(), times.end());
  const auto few = static_cast<uint32_t>(100 * times[times.size() * 6 / 10]);

  manager.SetLeastSize(few);
  next_scene();
  check(seen.room == most, "a shot's first scene has room for " + std::to_string(seen.room));
  uint32_t wanted = compare("a shot's first scene", few);
  for (int i = 0; i < 8; ++i) frames.Run();
  next_scene();
  check(seen.room < most && room_is(wanted), "the next scenes have room for " + std::to_string(seen.room));
  compare("the scenes after it", few);
  manager.SetLeastSize(100);
  next_scene();
  const uint32_t short_room = seen.room;
  wanted = compare("the game's least size", 100);
  check(wanted > short_room, "the game's least size has room for every point: nothing tried");
  next_scene();
  check(room_is(wanted), "the room has not followed: " + std::to_string(seen.room));
  compare("... once the room has followed", 100);
  manager.SetLeastSize(0);
  next_scene();
  compare("every size", 0);
  manager.SetLeastSize(few);
  for (int i = 0; i < 12; ++i) frames.Run();
  next_scene();
  check(seen.room < most, "the room has not come down again");
  manager.NoteShot(frames.frame_index + 1);
  next_scene();
  check(seen.room == most, "a new shot has room for " + std::to_string(seen.room));
  compare("a new shot", few);
  manager.NoteShot(frames.frame_index + 1);
  manager.NoteShot(frames.frame_index + 1);  // (told by two of its lists: one shot)
  for (int i = 0; i < 12; ++i) frames.Run();
  next_scene();
  check(seen.room < most, "the room has not come down in a second shot");
  frames.sun_scene = false;
  frames.at_sun_draw = nullptr;

  const UINT64 debug_errors = gpu.DebugErrors();
  check(debug_errors == 0, "the debug layer reports errors");
  std::printf("environment: %d failed checks, %llu debug errors\n%s\n", check.wrong,
              static_cast<unsigned long long>(debug_errors), check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
