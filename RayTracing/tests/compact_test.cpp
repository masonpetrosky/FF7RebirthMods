// The environment's acceleration structures copied into the room they really take (RecordCompaction,
// src/capture/capture_environment.cpp), on a frame's whole view. The scene as it was built and the compacted one have
// to give every ray the same triangle at the same distance: rays from the camera, and from what those hit on in all
// directions. Printed: what the structures take before and after, and how long the rays take in both.
//   - Lists with copies in them that never run, as the game resets one it has no use for: the copies are made again.
//   - The copies go on while groups are still being built, in a buffer too small for the scene as it was built.
// And with the triangles' own buffer broken up, so that no large group fits in one piece of it (TakeSoup): the same
// again, each mesh's triangles and UVs those of the unbroken one, where its record says.
// compact_test <survey reference> <depth dump folder> <the base pass's View> <draws reference>
//              [--more <survey reference>]... [--gbv]      (tools/rdc/replay_scene.py, compact)
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "gpu/compute.hpp"
#include "gpu/view_layout.h"
#include "group_reference.hpp"
#include "kalm_scene.hpp"
#include "ray_passes.hpp"

namespace {

using ff7rt::capture::Manager;
using ff7rt::test::LoadAt;

struct Ray {
  float origin[3], least, direction[3], most;
};
struct Hit {
  float t;
  uint32_t instance, primitive, geometry;
};
static_assert(sizeof(Ray) == 32 && sizeof(Hit) == 16);

constexpr uint32_t kAcross = 480, kDown = 270;
constexpr float kFar = 1e6f;  // cm

// What a manager's structures of the environment take, in MB.
double BlasMb(Manager& manager) {
  uint64_t bytes[5] = {};
  manager.InUse(bytes);
  return static_cast<double>(bytes[3]) / 1048576;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 5) {
    std::fprintf(stderr, "compact_test <survey> <depth folder> <view> <draws> [--more <survey>]... [--gbv]\n");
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
  settings.compact = false;
  if (!scene.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error, "", true, settings) ||
      !ff7rt::test::InitializeRayPasses(scene.gpu.device, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = scene.gpu;
  ff7rt::test::Checks& check = scene.check;
  Manager& manager = scene.manager;
  auto& frames = scene.frames();
  frames.draws = false;  // the environment alone: the characters' and props' structures are not compacted
  frames.sun_scene = true;

  ID3D12QueryHeap* queries = nullptr;
  const D3D12_QUERY_HEAP_DESC pair = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
  gpu.device->CreateQueryHeap(&pair, IID_PPV_ARGS(&queries));
  ID3D12Resource* stamps = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 16, D3D12_RESOURCE_FLAG_NONE);
  UINT64 ticks = 1;
  gpu.queue()->GetTimestampFrequency(&ticks);
  double trace_ms = 0;
  // `rays` in the next frame's scene.
  const auto trace = [&](const std::vector<Ray>& rays) {
    const auto count = static_cast<uint32_t>(rays.size());
    ID3D12Resource* in = gpu.Upload(rays);
    ID3D12Resource* out = gpu.Uav(sizeof(Hit) * rays.size());
    frames.at_sun_draw = [&](ID3D12GraphicsCommandList* list, const Manager::SceneView& s) {
      list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
      for (int i = 0; i < 8; ++i) {  // (as often as gives a time worth reading)
        ff7rt::test::RecordRayTest(list, s.tlas, in->GetGPUVirtualAddress(), count, out->GetGPUVirtualAddress());
        ff7rt::compute::UavBarrier(list);
      }
      list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
      list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
    };
    frames.Run();
    frames.at_sun_draw = nullptr;
    const std::vector<Hit> hits = gpu.ReadArray<Hit>(out, rays.size());
    uint64_t* t = nullptr;
    if (SUCCEEDED(stamps->Map(0, nullptr, reinterpret_cast<void**>(&t)))) {
      trace_ms = 1e3 * static_cast<double>(t[1] - t[0]) / static_cast<double>(ticks) / 8;
      stamps->Unmap(0, nullptr);
    }
    ff7rt::compute::Release(in);
    ff7rt::compute::Release(out);
    return hits;
  };

  // From the camera through a grid of the picture.
  const auto view = [&](size_t at) { return LoadAt<float>(frames.view_bytes, at); };
  std::vector<Ray> first(size_t{kAcross} * kDown);
  for (uint32_t i = 0; i < first.size(); ++i) {
    const float clip[4] = {(2 * (static_cast<float>(i % kAcross) + 0.5f) / kAcross) - 1,
                           1 - (2 * (static_cast<float>(i / kAcross) + 0.5f) / kDown), 1, 1};
    float world[4] = {}, length = 0;
    for (size_t c = 0; c < 4; ++c)
      for (size_t r = 0; r < 4; ++r) world[c] += clip[r] * view(FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD + 16 * r + 4 * c);
    Ray& ray = first[i];
    ray = {{}, 0, {}, kFar};
    for (size_t c = 0; c < 3; ++c) {
      ray.origin[c] = view(FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN + 4 * c);
      ray.direction[c] = world[c] / world[3] - ray.origin[c];
      length += ray.direction[c] * ray.direction[c];
    }
    for (float& d : ray.direction) d /= std::sqrt(length);
  }
  const std::vector<Hit> seen = trace(first);
  const double first_ms = trace_ms;
  // From 2 cm before what they hit, in all directions.
  std::mt19937 random(7);
  std::normal_distribution<float> normal;
  std::vector<Ray> second = first;
  size_t met = 0;
  for (size_t i = 0; i < first.size(); ++i) {
    if (seen[i].t < 0) continue;
    ++met;
    Ray& ray = second[i];
    float length = 0;
    for (size_t c = 0; c < 3; ++c) {
      ray.origin[c] += ray.direction[c] * (seen[i].t - 2);
      ray.direction[c] = normal(random);
      length += ray.direction[c] * ray.direction[c];
    }
    for (float& d : ray.direction) d /= std::sqrt(std::max(length, 1e-6f));
  }
  const std::vector<Hit> bounced = trace(second);
  const double second_ms = trace_ms, built_mb = BlasMb(manager);
  check(met * 2 > first.size(), "the camera's rays hit little: " + std::to_string(met));
  check(manager.stats().blas_compacted == 0, "copies made though not asked for");
  std::printf("as built: %.1f MB; %zu of %zu camera rays hit (%.2f ms, those in all directions %.2f ms)\n", built_mb,
              met, first.size(), first_ms, second_ms);

  // What the triangles' buffer holds of each group's meshes (a hash of their positions and UVs).
  struct Held {
    std::map<std::pair<uint64_t, uint32_t>, uint64_t> meshes;
    uint32_t in_pieces = 0;  // groups
    uint32_t longest_mesh = 0, largest_group = 0;
  };
  const auto held = [&](const char* what) {
    std::set<uint64_t> groups;
    std::vector<const ff7rt::test::FakeGame*> games = {&scene.game};
    for (const auto& g : scene.more_games) games.push_back(g.get());
    for (const auto* g : games)
      for (const auto& pass : g->expected)
        for (const auto& [e, x] : pass.elements) groups.insert(x.fingerprint);
    Held h;
    std::vector<uint32_t> first, triangles;
    size_t end = 0;
    for (const uint64_t group : groups)
      if (manager.SoupOf(group, &first, &triangles))
        for (size_t m = 0; m < first.size(); ++m)
          if (triangles[m] != 0) end = std::max(end, size_t{first[m]} + triangles[m]);
    const std::vector<uint8_t> soup = gpu.Read(manager.soup(), end * 36), uvs = gpu.Read(manager.soup_uv(), end * 12),
                               records = gpu.Read(manager.records(), manager.records()->GetDesc().Width);
    uint32_t elsewhere = 0;
    for (const uint64_t group : groups) {
      if (!manager.SoupOf(group, &first, &triangles)) continue;
      const uint32_t record = manager.RecordsOf(group);
      uint32_t total = 0, next = ~0u, pieces = 0;
      for (uint32_t m = 0; m < first.size(); ++m) {
        if (triangles[m] == 0) continue;
        pieces += first[m] != next;
        next = first[m] + triangles[m];
        total += triangles[m];
        h.longest_mesh = std::max(h.longest_mesh, triangles[m]);
        h.meshes[{group, m}] =
            ff7rt::test::Fnv(uvs.data() + size_t{first[m]} * 12, size_t{triangles[m]} * 12,
                             ff7rt::test::Fnv(soup.data() + size_t{first[m]} * 36, size_t{triangles[m]} * 36));
        elsewhere += record == ~0u || LoadAt<uint32_t>(records, (size_t{record} + m) * 8) != first[m];
      }
      h.in_pieces += pieces > 1;
      h.largest_group = std::max(h.largest_group, total);
    }
    std::printf(
        "%s: %zu meshes of %zu groups, %u groups in several pieces; the longest mesh %u, the largest group %u\n", what,
        h.meshes.size(), groups.size(), h.in_pieces, h.longest_mesh, h.largest_group);
    check(elsewhere == 0, std::string(what) + ": " + std::to_string(elsewhere) + " records name another place");
    return h;
  };
  const Held whole = held("as built");
  check(whole.in_pieces == 0, "groups in pieces of an unbroken buffer");

  // `hits` of the compacted scene against `before`: the same distance and triangle, of one structure for one. Two
  // surfaces in one place may change places.
  const auto compare = [&](const char* what, const std::vector<Hit>& before, const std::vector<Hit>& hits) {
    std::map<uint32_t, uint32_t> to, back;
    size_t farther = 0, other = 0;
    for (size_t i = 0; i < before.size(); ++i) {
      const Hit &a = before[i], &b = hits[i];
      if (!(std::abs(a.t - b.t) <= 1e-5f * std::max(a.t, 1.0f))) {
        ++farther;
        continue;
      }
      if (a.t < 0) continue;
      const bool same = to.emplace(a.instance, b.instance).first->second == b.instance &&
                        back.emplace(b.instance, a.instance).first->second == a.instance &&
                        a.primitive == b.primitive && a.geometry == b.geometry;
      other += !same;
    }
    std::printf("%s: %zu of %zu rays at another distance, %zu on another triangle there, %zu instances met\n", what,
                farther, before.size(), other, to.size());
    check(farther == 0, std::string(what) + ": rays at another distance");
    check(other * 1000 < before.size(), std::string(what) + ": rays on other triangles");
  };
  // Every third frame a list with the copies due in it never runs.
  const auto compacted = [&](const char* what, double pool_mb) {
    double most = 0;
    scene.Compact([&] { most = std::max(most, BlasMb(manager)); });
    const Manager::Stats s = manager.stats();
    const double mb = BlasMb(manager);
    std::printf("%s: %llu structures copied, %.1f to %.1f MB; %.1f MB in use now, at most %.1f of %.0f; no room %llu\n",
                what, static_cast<unsigned long long>(s.blas_compacted), s.compacted_from / 1048576.0,
                s.compacted_to / 1048576.0, mb, most, pool_mb, static_cast<unsigned long long>(s.no_room));
    check(s.blas_compacted != 0 && mb < 0.8 * built_mb, std::string(what) + ": little gained");
    compare((std::string(what) + ", the camera's rays").c_str(), seen, trace(first));
    const double a = trace_ms;
    compare((std::string(what) + ", in all directions").c_str(), bounced, trace(second));
    std::printf("%s: %.2f ms, in all directions %.2f ms\n", what, a, trace_ms);
  };
  int wasted = 0;
  frames.after_frame = [&] {
    if (++wasted % 3 != 0) return;
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    ff7rt::capture::ListWork work;
    gpu.NewList(&allocator, &list);
    manager.AtClose(list, &work);
    list->Close();
    manager.AtReset(&work);
    list->Release();
    allocator->Release();
  };

  settings.compact = true;
  manager.Shutdown();
  if (!scene.Start(settings, &error)) std::printf("%s\n", error.c_str());
  compacted("compacted", 0);
  // In less room than the scene took as it was built.
  const auto pool = static_cast<uint32_t>(std::ceil(built_mb * 0.8));
  manager.Shutdown();
  if (!scene.Start(settings, &error, pool)) std::printf("%s\n", error.c_str());
  compacted("compacted in a small buffer", pool);
  // No free piece of the triangles' buffer longer than a quarter of the largest group.
  settings.break_soup = std::max(2 * whole.longest_mesh, whole.largest_group / 4);
  manager.Shutdown();
  if (!scene.Start(settings, &error)) std::printf("%s\n", error.c_str());
  compacted("with the triangles in pieces", 0);
  const Held pieces = held("with the triangles in pieces");
  check(pieces.in_pieces != 0, "no group in several pieces");
  check(pieces.meshes == whole.meshes, "meshes' triangles or UVs other than in one piece");
  frames.after_frame = nullptr;

  ff7rt::test::ShutdownRayPasses();
  ff7rt::compute::Release(queries);
  ff7rt::compute::Release(stamps);
  const UINT64 debug_errors = gpu.DebugErrors();
  check(debug_errors == 0, "the debug layer reports errors");
  std::printf("compact: %d failed checks, %llu debug errors\n%s\n", check.wrong,
              static_cast<unsigned long long>(debug_errors), check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
