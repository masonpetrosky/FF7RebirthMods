// Offline test of the whole capture (src/capture_manager.cpp) over simulated frames on fake game tables
// (tests/fake_game.hpp): each frame one command list with one dispatch of each pass kind, as the Kalm chain
// 2570/2600/2622 and its base pass 11450 left them, and the base pass's scene depth and View for the check.
// The CPU references: the cut of tools/export_cut_reference.py and the decode of tools/export_chain_reference.py,
// ported to C++ (and checked against those tools' outputs first), so the cut and decode can be followed through mips
// that the capture of the game never saw.
//   A  The first build: the manager surveys, finds the two groups (global 12 and 13), copies their culling, LOD and
//      meshlet arrays, cuts them, sizes and decodes them through the base pass's tables, reads the prefabs back and
//      builds a BLAS per prefab, at most 64 builds a frame; then the check. Every copied array must equal the game's
//      view bit for bit, every mesh's cut and decoded triangles the references.
//   B  Streaming: a third of group 12's meshes that can go one mip coarser are made to (written into the fake game's
//      CurrentMeshMipIndices). Group 12 alone must be rebuilt, both groups ready on every frame meanwhile; then every
//      mesh's cut and triangles must be the references' for the new mips, the meshes whose cut did not change stored
//      byte for byte as before, exactly the prefabs with a changed mesh rebuilt and every other one's BLAS kept.
//   C  The mips back, rebuilt no sooner than rebuild_frames after B's rebuild began: everything as in A again, the
//      kept BLASes still A's, and the check's counters identical to A's.
//   D  Churn: the mips back and forth, once changed again just after a rebuild began (its copy takes the newer mips,
//      so the next rebuild finds nothing to rebuild), ending at A's mips: the result as in A, and the status words and
//      memory in use back to what they were after A.
//   E  Both groups' mips change while the base pass is not drawn (both out of view): each rebuild waits for its size
//      request; one waiting longer than stuck_frames no longer holds the other back, and only the surveys of every
//      dispatch still ask for the base pass. Once it is drawn again both finish as the references say, and back at
//      A's mips everything is as after A.
// manager_test <survey reference> <cut reference> <chain reference file> <depth dump folder> <View cbuffer file>
//              [--gbv | --timing] [--image <file>] [--draws <draws reference folder>]
// With --draws, Kalm's base pass characters and props (tools/export_draws_reference.py, tests/fake_draws.hpp) are drawn
// in every frame the manager wants them (a check's frame): the check then holds them too, and must agree with the
// game's depth on many more samples (the characters and props) with none nearer.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <new>
#include <set>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"

// Every allocation of the test's process, counted for --lists-bench (build 3 (5f)): the fake game's are the same from
// frame to frame, so a change in the count a frame is the manager's.
namespace {
std::atomic<uint64_t> g_allocations{0};
}
void* operator new(size_t bytes) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  if (void* p = std::malloc(bytes != 0 ? bytes : 1)) return p;
  throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

namespace {

using ff7rt::PassKind;
using Triangle = std::array<uint8_t, 36>;

uint64_t Fnv(const uint8_t* bytes, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
  for (size_t i = 0; i < n; ++i) {
    h ^= bytes[i];
    h *= 0x100000001b3ull;
  }
  return h;
}

// tools/export_chain_reference.py's hash: FNV-1a over the triangles sorted as 36-byte strings.
uint64_t SortedHash(std::vector<Triangle> triangles) {
  std::sort(triangles.begin(), triangles.end());
  uint64_t h = 0xcbf29ce484222325ull;
  for (const Triangle& t : triangles) h = Fnv(t.data(), t.size(), h);
  return h;
}

// A triangle with its vertices' first UVs: 36 bytes of positions, then three half2 (the UV soup's 12 bytes).
using TriangleUv = std::array<uint8_t, 48>;

// A half's bits with every NaN made one quiet NaN: the decode reads the game's halves as floats and converts them
// back (f32tof16), which keeps every other value's bits.
void CanonicalHalves(TriangleUv* t) {
  for (size_t at = 36; at < 48; at += 2) {
    uint16_t h;
    memcpy(&h, t->data() + at, 2);
    if ((h & 0x7C00) == 0x7C00 && (h & 0x03FF) != 0) h = 0x7E00;
    memcpy(t->data() + at, &h, 2);
  }
}

uint64_t SortedHashUv(std::vector<TriangleUv> triangles) {
  for (TriangleUv& t : triangles) CanonicalHalves(&t);
  std::sort(triangles.begin(), triangles.end());
  uint64_t h = 0xcbf29ce484222325ull;
  for (const TriangleUv& t : triangles) h = Fnv(t.data(), t.size(), h);
  return h;
}

template <class T>
T Load(const std::vector<uint8_t>& bytes, size_t at) {
  T v{};
  if (at + sizeof(T) <= bytes.size()) memcpy(&v, bytes.data() + at, sizeof(T));
  return v;
}

template <class T>
std::vector<T> As(const std::vector<uint8_t>& bytes) {
  std::vector<T> v(bytes.size() / sizeof(T));
  if (!v.empty()) memcpy(v.data(), bytes.data(), v.size() * sizeof(T));
  return v;
}

// One group's arrays as the fake game holds them.
struct GroupData {
  uint32_t element = 0;
  uint64_t fingerprint = 0;
  std::vector<uint8_t> mesh_infos, nodes, positions, texcoords;  // texcoords: R16G16_FLOAT, 4 bytes a vertex
  std::vector<int32_t> lod_groups;  // 16 a group: first entry, count, ...
  std::vector<uint32_t> group_indices, meshlets, uvi, prims;
  std::vector<float> own_error;     // CullData +32 per meshlet
  std::vector<uint32_t> mips;       // as the fake game has them now
  std::vector<std::pair<uint32_t, uint32_t>> prefabs;
  uint32_t meshes() const { return static_cast<uint32_t>(mesh_infos.size() / 112); }
};

struct CpuMesh {
  uint32_t limit_bits = 0;
  std::vector<uint32_t> meshlets;  // sorted
  uint32_t triangles = 0;
  bool operator==(const CpuMesh&) const = default;
};

// tools/export_cut_reference.py: per mesh root = (MeshInfo +12) >> 16, mip = min(mips[m], mip count - 1) (+20), limit =
// MeshInfo +48 + 4 mip; walk the hierarchy from the root, visiting a child when limit < its error (+256 + 16 c, .w),
// and in a LOD group (reference with the top bit set) take the meshlets whose own error is at most the limit.
std::vector<CpuMesh> CpuCut(const GroupData& d) {
  std::vector<CpuMesh> out(d.meshes());
  for (uint32_t m = 0; m < d.meshes(); ++m) {
    const size_t rec = size_t{m} * 112;
    const uint32_t root = Load<uint32_t>(d.mesh_infos, rec + 12) >> 16;
    const int32_t mip_count = Load<int32_t>(d.mesh_infos, rec + 20);
    const int64_t mip = m < d.mips.size() ? std::min<int64_t>(d.mips[m], std::max(mip_count - 1, 0)) : 0;
    const float limit = Load<float>(d.mesh_infos, rec + 48 + 4 * static_cast<size_t>(mip));
    std::set<uint32_t> selected;
    std::vector<uint32_t> stack = {root};
    while (!stack.empty()) {
      const uint32_t n = stack.back();
      stack.pop_back();
      const size_t node = size_t{n} * 416;
      if (node + 416 > d.nodes.size()) continue;
      for (uint32_t c = 0; c < 8; ++c) {
        const int32_t ref = Load<int32_t>(d.nodes, node + 384 + 4 * c);
        const float error = Load<float>(d.nodes, node + 256 + 16 * c + 12);
        if (ref == -1 || !(limit < error)) continue;
        if (ref < 0) {
          const size_t lod = size_t{static_cast<uint32_t>(ref) & 0x7FFFFFFFu} * 16;
          if (lod + 2 > d.lod_groups.size()) continue;
          const int32_t first = d.lod_groups[lod], count = d.lod_groups[lod + 1];
          for (int64_t entry = first; entry < int64_t{first} + count; ++entry) {
            if (entry < 0 || static_cast<size_t>(entry) >= d.group_indices.size()) continue;
            const uint32_t meshlet = d.group_indices[static_cast<size_t>(entry)];
            if (meshlet < d.own_error.size() && d.own_error[meshlet] <= limit) selected.insert(meshlet);
          }
        } else {
          stack.push_back(static_cast<uint32_t>(ref));
        }
      }
    }
    CpuMesh& mesh = out[m];
    memcpy(&mesh.limit_bits, &limit, 4);
    mesh.meshlets.assign(selected.begin(), selected.end());
    for (const uint32_t meshlet : mesh.meshlets)
      if (size_t{meshlet} * 4 + 3 < d.meshlets.size()) mesh.triangles += d.meshlets[size_t{meshlet} * 4 + 2];
  }
  return out;
}

// tools/export_chain_reference.py: the triangles of a mesh's cut from the base pass's arrays, three mesh-space
// positions each.
std::vector<Triangle> CpuDecode(const GroupData& d, const std::vector<uint32_t>& meshlets) {
  std::vector<Triangle> triangles;
  for (const uint32_t meshlet : meshlets) {
    const uint32_t vertex_offset = d.meshlets[size_t{meshlet} * 4 + 1], count = d.meshlets[size_t{meshlet} * 4 + 2],
                   triangle_offset = d.meshlets[size_t{meshlet} * 4 + 3];
    for (uint32_t t = 0; t < count; ++t) {
      const uint32_t packed = d.prims[size_t{triangle_offset} + t];
      Triangle tri{};
      for (int k = 0; k < 3; ++k) {
        const uint32_t vertex = d.uvi[size_t{vertex_offset} + ((packed >> (10 * k)) & 1023u)];
        memcpy(tri.data() + 12 * k, d.positions.data() + size_t{vertex} * 12, 12);
      }
      triangles.push_back(tri);
    }
  }
  return triangles;
}

// The same with each vertex's first UV (0 past the UV array, as the decode).
std::vector<TriangleUv> CpuDecodeUv(const GroupData& d, const std::vector<uint32_t>& meshlets) {
  std::vector<TriangleUv> triangles;
  for (const uint32_t meshlet : meshlets) {
    const uint32_t vertex_offset = d.meshlets[size_t{meshlet} * 4 + 1], count = d.meshlets[size_t{meshlet} * 4 + 2],
                   triangle_offset = d.meshlets[size_t{meshlet} * 4 + 3];
    for (uint32_t t = 0; t < count; ++t) {
      const uint32_t packed = d.prims[size_t{triangle_offset} + t];
      TriangleUv tri{};
      for (int k = 0; k < 3; ++k) {
        const uint32_t vertex = d.uvi[size_t{vertex_offset} + ((packed >> (10 * k)) & 1023u)];
        memcpy(tri.data() + 12 * k, d.positions.data() + size_t{vertex} * 12, 12);
        if (size_t{vertex} * 4 + 4 <= d.texcoords.size())
          memcpy(tri.data() + 36 + 4 * k, d.texcoords.data() + size_t{vertex} * 4, 4);
      }
      triangles.push_back(tri);
    }
  }
  return triangles;
}

uint32_t FirstArray(PassKind kind) { return ff7rt::FirstArrayResource(kind); }

}  // namespace

int main(int argc, char** argv) {
  if (argc < 6) {
    std::printf("usage: manager_test <survey reference> <cut reference> <chain reference> <depth folder> "
                "<View cbuffer> [--gbv] [--image <file>]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path cut_root = argv[2];
  bool gbv = false, timing = false;  // --timing: no debug layer, for the manager's CPU times as in the game
  bool lists_bench = false;          // --lists-bench (with --draws): build 3's (5a), then exit
  std::string image_path, draws_path;
  for (int i = 6; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--timing") timing = true;
    if (std::string(argv[i]) == "--lists-bench") lists_bench = timing = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image_path = argv[++i];
    if (std::string(argv[i]) == "--draws" && i + 1 < argc) draws_path = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv, !timing)) return 2;
  std::string error;
  ff7rt::test::FakeGame game;
  // A character's draws share one Primitive buffer, as in game (identity.txt): build 3 (5d) puts its sections in one
  // BLAS.
  ff7rt::test::SharedPrimitives shared_primitives;
  ff7rt::test::FakeDraws fake_draws;
  if (!game.Build(gpu, argv[1], &error)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  if (!draws_path.empty() && !fake_draws.Load(gpu, draws_path, &error, &shared_primitives, false, &game.arena)) {
    std::printf("fake draws: %s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  ff7rt::test::FakeFrames frames(gpu, game, manager, check, &fake_draws);
  if (!frames.Load(argv[4], argv[5])) {
    std::printf("no depth in %s\n", argv[4]);
    return 2;
  }

  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.check_image = !image_path.empty();
  settings.rebuild_frames = 30;
  settings.stuck_frames = 40;
  settings.max_rebuilding = 1;
  settings.blas_builds_per_frame = 64;
  settings.blas_triangles_per_frame = 1 << 17;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 1;
  }
  // --lists-bench: Kalm's characters and props in 1, 4 and 16 lists a frame (and 1 again, for the drift), as
  // Unreal's worker threads record a pass in several lists, with the frame's sun's draw in a lighting list after them:
  // our GPU time for them a frame and our CPU time for them under the capture's lock (build 3's (5a): whether the lists'
  // count costs time; (5b): one batch a frame at the sun's draw, so it should not).
  if (lists_bench) {
    using M = ff7rt::capture::Manager;
    frames.sun_scene = true;
    frames.time_frames = true;
    for (const uint32_t k : {1u, 4u, 16u, 1u}) {
      frames.draw_lists = k;
      for (int i = 0; i < 40; ++i) frames.Run();  // its sections built, the timings of the change read back
      const M::Stats a = manager.stats();
      const int f0 = frames.frame;
      const uint64_t allocations = g_allocations.load();
      double frame_ms = 0;
      for (int i = 0; i < 200; ++i) {
        frames.Run();
        frame_ms += frames.draw_lists_gpu_ms;
      }
      const M::Stats b = manager.stats();
      const double allocations_a_frame = double(g_allocations.load() - allocations) / (frames.frame - f0);
      const double n = frames.frame - f0;
      std::printf("%2u lists a frame: GPU %.3f ms a frame for the characters and props (%.1f sections taken, %.1f "
                  "refit, %.1f built; %.2f batches at the sun's draw, %.2f lists processed in themselves; the scene %u "
                  "instances), the closes' staging %.3f ms in the lists; under the lock %.3f ms for them, "
                  "%.3f ms for the closes, %.3f ms at the sun's draw; allocations a frame (the test's whole process) "
                  "%.1f\n",
                  k, double(b.gpu_ns[M::kDraws] - a.gpu_ns[M::kDraws]) / 1e6 / n, double(b.draws - a.draws) / n,
                  double(b.sections_refit - a.sections_refit) / n, double(b.sections_built - a.sections_built) / n,
                  double(b.batches_sun - a.batches_sun) / n,
                  double(b.draw_lists_in_place - a.draw_lists_in_place) / n, frames.scene_instances, frame_ms / n,
                  double(b.cpu_ns[M::kCpuDraws] - a.cpu_ns[M::kCpuDraws]) / 1e6 / n,
                  double(b.cpu_ns[M::kCpuClose] - a.cpu_ns[M::kCpuClose]) / 1e6 / n,
                  double(b.cpu_ns[M::kCpuSun] - a.cpu_ns[M::kCpuSun]) / 1e6 / n, allocations_a_frame);
    }
    return 0;
  }
  const auto& elements = game.expected[static_cast<int>(PassKind::kCulling)].elements;

  // The groups' arrays, from the fake game's views.
  const auto view_bytes = [&](PassKind kind, uint32_t array, uint32_t element) {
    const ff7rt::test::FakeView* v = game.View(kind, FirstArray(kind) + array, element);
    if (v == nullptr) return std::vector<uint8_t>();
    const uint8_t* p = game.ViewBytes(*v);
    return std::vector<uint8_t>(p, p + size_t{v->count} * ff7rt::test::FakeElementSize(v->type));
  };
  std::map<uint32_t, GroupData> data;
  for (const auto& [e, x] : elements) {
    GroupData& d = data[e];
    d.element = e;
    d.fingerprint = x.fingerprint;
    d.mesh_infos = view_bytes(PassKind::kCulling, 2, e);
    d.mips = As<uint32_t>(view_bytes(PassKind::kCulling, 3, e));
    const std::vector<uint8_t> primitives = view_bytes(PassKind::kCulling, 1, e);
    for (size_t p = 0; p + 144 <= primitives.size(); p += 144) {
      const int32_t first = Load<int32_t>(primitives, p), last = Load<int32_t>(primitives, p + 4);
      d.prefabs.push_back(first >= 0 && first <= last
                              ? std::pair<uint32_t, uint32_t>{static_cast<uint32_t>(first), static_cast<uint32_t>(last)}
                              : std::pair<uint32_t, uint32_t>{1, 0});
    }
    d.lod_groups = As<int32_t>(view_bytes(PassKind::kLod, 1, e));
    d.nodes = view_bytes(PassKind::kLod, 2, e);
    const std::vector<uint8_t> cull = view_bytes(PassKind::kMeshlet, 1, e);
    for (size_t i = 0; i + 68 <= cull.size(); i += 68) d.own_error.push_back(Load<float>(cull, i + 32));
    d.group_indices = As<uint32_t>(view_bytes(PassKind::kMeshlet, 2, e));
    d.meshlets = As<uint32_t>(view_bytes(PassKind::kBase, 1, e));
    d.uvi = As<uint32_t>(view_bytes(PassKind::kBase, 2, e));
    d.prims = As<uint32_t>(view_bytes(PassKind::kBase, 3, e));
    d.positions = view_bytes(PassKind::kBase, 4, e);
    d.texcoords = view_bytes(PassKind::kBase, 5, e);  // after the copied arrays: the decode's alone
  }
  check(data.size() == 2, "the fake game has " + std::to_string(data.size()) + " groups, not 2");
  const std::vector<uint32_t> original_mips_first = data.begin()->second.mips;

  // 0. The C++ references against the Python tools' outputs.
  std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint64_t>> chain;
  {
    std::ifstream file(argv[3]);
    uint32_t g, m, n;
    std::string hash;
    while (file >> g >> m >> n >> hash) chain[{g, m}] = {n, std::stoull(hash, nullptr, 16)};
  }
  check(!chain.empty(), "no chain reference");
  for (const auto& [e, d] : data) {
    const std::vector<CpuMesh> cut = CpuCut(d);
    const std::vector<uint32_t> expected =
        ff7rt::test::ReadArray<uint32_t>(cut_root / ("g" + std::to_string(e) + "_expected.bin"));
    size_t at = 1;
    int cut_wrong = 0, decode_wrong = 0;
    check(!expected.empty() && expected[0] == cut.size(), "group " + std::to_string(e) + ": mesh count");
    for (uint32_t m = 0; m < cut.size() && at < expected.size(); ++m) {
      const uint32_t n = expected[at];
      cut_wrong += std::vector<uint32_t>(expected.begin() + at + 1, expected.begin() + at + 1 + n) != cut[m].meshlets;
      at += 1 + n;
      const std::vector<Triangle> triangles = CpuDecode(d, cut[m].meshlets);
      const auto want = chain.find({e, m});
      decode_wrong += want == chain.end() || want->second.first != triangles.size() ||
                      want->second.first != cut[m].triangles || want->second.second != SortedHash(triangles);
    }
    check(cut_wrong == 0, "group " + std::to_string(e) + ": the C++ cut differs from the Python cut in " +
                              std::to_string(cut_wrong) + " meshes");
    check(decode_wrong == 0, "group " + std::to_string(e) + ": the C++ decode differs from the Python decode in " +
                                 std::to_string(decode_wrong) + " meshes");
    std::printf("references: group %u, %zu meshes, C++ cut and decode as the Python tools' (%d, %d meshes differ)\n",
                e, cut.size(), cut_wrong, decode_wrong);
  }

  // The frames (tests/fake_frames.hpp): the base pass's dispatch while frames.base. The characters and props are
  // drawn in every frame the manager wants them, except while the memory settles (frames.draws off): their sections
  // are kept (they are dropped only after 120 frames unseen) and the scratch of their per-frame refits leaves its
  // quarantine. After each one: the manager's CPU time, its log lines (but the window's summaries) and its BLAS builds.
  uint64_t last_built = 0;
  uint32_t most_builds = 0;
  double cpu_total = 0, cpu_most = 0;
  int cpu_frames = 0;
  std::vector<std::string> named_checks;  // the log's "Check named:" notes (build 3 (7))
  std::vector<std::string> guard_lines;   // and its "Guard:" notes
  bool primitives_moving = false;         // build 3 (5d): the Primitive buffers move every frame (MovePrimitives)
  frames.after_frame = [&]() {
    if (primitives_moving) check(fake_draws.NextPrimitives(), "moving Primitive buffers: a pool buffer not written");
    const double ms = frames.close_ms + frames.present_ms;
    cpu_total += ms;
    cpu_most = std::max(cpu_most, ms);
    if (timing && ms > 1.0)
      std::printf("frame %d: the manager's calls took %.3f ms (close %.3f, present %.3f)\n", frames.frame, ms,
                  frames.close_ms, frames.present_ms);
    ++cpu_frames;
    for (const std::string& line : manager.Report()) {
      if (line.rfind("Check named:", 0) == 0) named_checks.push_back(line);
      if (line.rfind("Guard:", 0) == 0) guard_lines.push_back(line);
      if (line.rfind("Capture:", 0) != 0 && line.rfind("Streaming", 0) != 0 && line.rfind("GPU time", 0) != 0 &&
          line.rfind("Characters and props kept:", 0) != 0 && line.rfind("Masks this window", 0) != 0 &&
          line.rfind("Guards", 0) != 0 && line.rfind("The sun's pass this window", 0) != 0 &&
          line.rfind("Stale decodes", 0) != 0)
        std::printf("frame %d: %s\n", frames.frame, line.c_str());
    }
    const uint64_t built = manager.stats().blas_built;
    most_builds = std::max<uint32_t>(most_builds, static_cast<uint32_t>(built - last_built));
    last_built = built;
  };
  const auto all_ready = [&]() {
    for (const auto& [e, d] : data)
      if (!manager.Ready(d.fingerprint)) return false;
    return true;
  };
  const auto serial = [&](const GroupData& d) {
    ff7rt::capture::Manager::GroupView v;
    return manager.GroupOf(d.fingerprint, &v) ? v.serial : 0u;
  };
  const auto building = [&](const GroupData& d) {
    ff7rt::capture::Manager::GroupView v;
    return manager.GroupOf(d.fingerprint, &v) ? v.building : 0u;
  };
  const auto blas_of = [&](const GroupData& d) {
    ff7rt::capture::Manager::GroupView v;
    manager.GroupOf(d.fingerprint, &v);
    return v.blas;
  };
  // Runs frames until `done` (at most `limit`); with `keep_ready` every frame must have both groups ready.
  const auto run_until = [&](const std::function<bool()>& done, int limit, bool keep_ready, const std::string& what) {
    int gaps = 0;
    const bool reached = frames.RunUntil(
        [&]() {
          gaps += keep_ready && !all_ready();
          return done();
        },
        limit, what);
    if (reached) check(gaps == 0, what + ": a group was not ready in " + std::to_string(gaps) + " frames");
    return reached;
  };
  const auto run_check = [&](const std::string& what) {
    const size_t before = frames.checks.size();
    manager.RequestCheck();
    run_until([&]() { return frames.checks.size() > before; }, 20, true, what + " check");
    return frames.checks.size() > before ? frames.checks.back() : ff7rt::capture::CheckResult{};
  };

  // The generation in use of a group against the references for its mips now; per mesh the hash of its stored
  // triangles (as stored, unsorted) into `stored`.
  const auto verify = [&](const GroupData& d, const std::vector<CpuMesh>& cut, std::vector<uint64_t>* stored,
                          const std::string& phase) {
    const std::string name = phase + " group " + std::to_string(d.element);
    // Every copied array, bit for bit (the mips as they are now).
    const struct {
      PassKind kind;
      uint32_t first, last;
    } copies[] = {{PassKind::kCulling, 0, 3}, {PassKind::kLod, 1, 2}, {PassKind::kMeshlet, 1, 2}};
    for (const auto& c : copies)
      for (uint32_t a = c.first; a <= c.last; ++a) {
        uint32_t offset = 0, bytes = 0;
        const std::vector<uint8_t> want = view_bytes(c.kind, a, d.element);
        if (!manager.CopyOf(d.fingerprint, c.kind, a, &offset, &bytes)) {
          check(false, name + " " + ff7rt::PassName(c.kind) + " array " + std::to_string(a) + ": no copy");
          continue;
        }
        const std::vector<uint8_t> copied = gpu.Read(manager.copies(), size_t{offset} + bytes);
        check(bytes == want.size() && memcmp(copied.data() + offset, want.data(), bytes) == 0,
              name + " " + ff7rt::PassName(c.kind) + " array " + std::to_string(a) + " differs");
      }
    // The cut, mesh by mesh: its error limit and its meshlets.
    ff7rt::capture::Manager::CutView cv;
    if (!manager.CutOf(d.fingerprint, &cv)) {
      check(false, name + ": not cut");
      return;
    }
    const std::vector<uint8_t> runs = gpu.Read(manager.work_buffer(), size_t{cv.runs} + 16 * cv.mesh_count);
    const std::vector<uint8_t> entries = gpu.Read(manager.work_buffer(), size_t{cv.entries} + 8 * cv.capacity);
    int cut_wrong = 0;
    check(cv.mesh_count == cut.size(), name + ": " + std::to_string(cv.mesh_count) + " meshes cut");
    for (uint32_t m = 0; m < cv.mesh_count && m < cut.size(); ++m) {
      const uint32_t n = Load<uint32_t>(runs, cv.runs + 16 * size_t{m}), base = Load<uint32_t>(runs, cv.runs + 16 * size_t{m} + 4),
                     limit = Load<uint32_t>(runs, cv.runs + 16 * size_t{m} + 12);
      std::vector<uint32_t> got;
      for (uint32_t i = 0; i < n && base + i < cv.capacity; ++i)
        got.push_back(Load<uint32_t>(entries, cv.entries + 8 * (size_t{base} + i) + 4));
      std::sort(got.begin(), got.end());
      cut_wrong += got != cut[m].meshlets || limit != cut[m].limit_bits;
    }
    check(cut_wrong == 0, name + ": " + std::to_string(cut_wrong) + " meshes cut wrong");
    // The decode, mesh by mesh.
    uint32_t first = 0;
    std::vector<uint32_t> triangles;
    if (!manager.SoupOf(d.fingerprint, &first, &triangles)) {
      check(false, name + ": not decoded");
      return;
    }
    uint64_t total = 0;
    for (const uint32_t t : triangles) total += t;
    const std::vector<uint8_t> soup = gpu.Read(manager.soup(), (size_t{first} + total) * 36);
    const std::vector<uint8_t> uvs = gpu.Read(manager.soup_uv(), (size_t{first} + total) * 12);
    int decode_wrong = 0, uv_wrong = 0;
    stored->assign(triangles.size(), 0);
    uint64_t base = first;
    for (uint32_t m = 0; m < triangles.size(); ++m) {
      std::vector<Triangle> tris(triangles[m]);
      for (uint32_t t = 0; t < triangles[m]; ++t) memcpy(tris[t].data(), soup.data() + (base + t) * 36, 36);
      (*stored)[m] = Fnv(soup.data() + base * 36, size_t{triangles[m]} * 36);
      base += triangles[m];
      const std::vector<Triangle> want = m < cut.size() ? CpuDecode(d, cut[m].meshlets) : std::vector<Triangle>();
      const bool ok = want.size() == tris.size() && SortedHash(want) == SortedHash(tris);
      if (!ok && ++decode_wrong <= 2)
        std::printf("  %s mesh %u: %u triangles, expected %zu\n", name.c_str(), m, triangles[m], want.size());
      // Each triangle with its UVs: the UV soup's slot is the triangle's.
      std::vector<TriangleUv> with_uvs(triangles[m]);
      for (uint32_t t = 0; t < triangles[m]; ++t) {
        memcpy(with_uvs[t].data(), tris[t].data(), 36);
        memcpy(with_uvs[t].data() + 36, uvs.data() + (base - triangles[m] + t) * 12, 12);
      }
      const std::vector<TriangleUv> want_uv =
          m < cut.size() ? CpuDecodeUv(d, cut[m].meshlets) : std::vector<TriangleUv>();
      if ((want_uv.size() != with_uvs.size() || SortedHashUv(want_uv) != SortedHashUv(with_uvs)) && ++uv_wrong <= 2)
        std::printf("  %s mesh %u: UVs differ\n", name.c_str(), m);
    }
    check(uv_wrong == 0, name + ": " + std::to_string(uv_wrong) + " meshes with UVs not the game's");
    check(triangles.size() == cut.size() && decode_wrong == 0,
          name + ": " + std::to_string(decode_wrong) + " meshes decoded wrong");
    std::printf("%s: copies identical, %u meshes cut as the reference (%u meshlets), %llu triangles decoded as the "
                "reference, their UVs the game's\n",
                name.c_str(), cv.mesh_count, cv.counters[0], static_cast<unsigned long long>(total));
  };
  // Per prefab: whether any of its meshes is marked, and its triangles.
  const auto prefab_changed = [](const GroupData& d, size_t p, const std::vector<uint8_t>& changed) {
    for (uint64_t m = d.prefabs[p].first; m <= d.prefabs[p].second && m < changed.size(); ++m)
      if (changed[m]) return true;
    return false;
  };
  const auto prefab_triangles = [](const GroupData& d, size_t p, const std::vector<CpuMesh>& cut) {
    uint64_t n = 0;
    for (uint64_t m = d.prefabs[p].first; m <= d.prefabs[p].second && m < cut.size(); ++m) n += cut[m].triangles;
    return n;
  };
  const auto set_mips = [&](GroupData& d, const std::vector<uint32_t>& mips) {
    d.mips = mips;
    check(game.WriteWords(PassKind::kCulling, FirstArray(PassKind::kCulling) + 3, d.element, mips),
          "the fake game's mips could not be written");
  };
  ff7rt::capture::Manager::Stats phase_start = manager.stats();
  const auto print_cpu = [&](const char* phase) {
    const ff7rt::capture::Manager::Stats now = manager.stats();
    double gpu_ms = 0;
    for (int k = 0; k < ff7rt::capture::Manager::kTimingKinds; ++k) gpu_ms += (now.gpu_ns[k] - phase_start.gpu_ns[k]) / 1e6;
    std::printf("%s: %d frames, the manager's calls %.3f ms a frame on average, %.3f ms at most; at most %u BLAS "
                "builds in a frame; our GPU work %.3f ms a frame (%llu blocks timed)\n",
                phase, cpu_frames, cpu_frames ? cpu_total / cpu_frames : 0.0, cpu_most, most_builds,
                cpu_frames ? gpu_ms / cpu_frames : 0.0,
                static_cast<unsigned long long>(now.gpu_blocks - phase_start.gpu_blocks));
    check(now.gpu_blocks > phase_start.gpu_blocks, std::string(phase) + ": no GPU block was timed");
    phase_start = now;
    cpu_total = cpu_most = 0;
    cpu_frames = 0;
    most_builds = 0;
  };

  GroupData& g12 = data.begin()->second;
  GroupData& g13 = std::next(data.begin())->second;
  const std::vector<CpuMesh> cut_a = CpuCut(g12), cut_a13 = CpuCut(g13);
  std::map<uint32_t, std::vector<uint64_t>> stored_a;
  std::vector<uint64_t> stored;

  // A. The first build.
  run_until(all_ready, 200, false, "A: the first build");
  const int first_build_frames = frames.frame;
  check(most_builds <= settings.blas_builds_per_frame,
        "A: " + std::to_string(most_builds) + " BLAS builds in one frame, over the budget");
  // The masked characters' masks are copied a few a list, in check frames: checks until they are all in, so A and the
  // checks after it see the same scene.
  for (int round = 0; round < 8 && !draws_path.empty(); ++round) {
    bool all_in = true;
    for (const ff7rt::test::FakeDraw& f : fake_draws.draws)
      if (f.masked() && manager.DrawMaskSlot(ff7rt::test::FakeDraws::Section(f)) == ~0u) all_in = false;
    if (all_in) break;
    run_check("masks");
  }
  const ff7rt::capture::Manager::Stats before_check = manager.stats();
  const ff7rt::capture::CheckResult check_a = run_check("A");
  {
    // The check's GPU time, timed apart: what stage 2 will pay every frame (the instances and the TLAS) and the rest.
    using M = ff7rt::capture::Manager;
    const M::Stats after = manager.stats();
    const auto ms = [&](int k) { return (after.gpu_ns[k] - before_check.gpu_ns[k]) / 1e6; };
    check(ms(M::kTlas) > 0 && ms(M::kCheck) > 0, "A: the check's TLAS and rays were not timed");
    std::printf("A: the check's GPU time: instances and TLAS %.3f ms (%u instances), depth sample and rays %.3f ms, "
                "characters and props %.3f ms\n",
                ms(M::kTlas), check_a.instances + check_a.draw_instances, ms(M::kCheck), ms(M::kDraws));
  }
  if (!fake_draws.draws.empty()) {
    // Two frames with no draws first: the last frames' counters are still on their way back.
    frames.draws = false;
    for (int i = 0; i < 2; ++i) frames.Run();
    frames.draws = true;
    const ff7rt::capture::Manager::Stats st = manager.stats();
    // Every draw in a check's frame, a character's sections one instance (build 3 (5d)).
    const uint32_t check_draws = fake_draws.BatchInstances(true);
    check(check_a.draw_instances == check_draws,
          "A: " + std::to_string(check_a.draw_instances) + " character and prop instances in the check, not " +
              std::to_string(check_draws));
    // Session 11 (2026-11-08) read 256-byte rounded counter ranges and summed the stale words past them.
    check(st.draw_counters_read == st.draw_geometry,
          "A: counters of " + std::to_string(st.draw_counters_read) + " sections read back, not " +
              std::to_string(st.draw_geometry));
    check(st.draw_inactive == 0 && st.draw_bones_out == 0 && st.draws_no_room == 0,
          "A: draws with inactive triangles " + std::to_string(st.draw_inactive) + ", bone rows out of range " +
              std::to_string(st.draw_bones_out) + ", no room " + std::to_string(st.draws_no_room));
    // Without them the check had 34,108 samples within 1%, 70,178 farther (the characters and props among them).
    // With them (2026-11-08) 42,639 within: Cloud and the townspeople white in the agreement image; 43 nearer (0.03%),
    // single samples on their silhouettes where the game's alpha-tested hair and cloth leave holes in its depth.
    check(check_a.within >= 34108 + 8000 && check_a.nearer * 2000 <= check_a.samples,
          "A: with the characters and props, " + std::to_string(check_a.within) + " samples within 1% and " +
              std::to_string(check_a.nearer) + " nearer");
    std::printf("A: with %u character and prop instances the check has %u samples within 1%% (34108 without them), "
                "%u farther (70178), %u nearer\n",
                check_a.draw_instances, check_a.within, check_a.farther, check_a.nearer);
  }
  // The same check against the scene the sun's draw builds (with the frame's View and the base pass's $Globals, the
  // check's own scene with its copies of them): the same instances, so the same numbers.
  {
    const ff7rt::capture::Manager::Stats before = manager.stats();
    frames.sun_scene = true;
    const ff7rt::capture::CheckResult sun_check = run_check("A against the sun's scene");
    frames.sun_scene = false;
    const ff7rt::capture::Manager::Stats after = manager.stats();
    check(after.checks_sun_scene == before.checks_sun_scene + 1 && after.checks_own_scene == before.checks_own_scene,
          "A: the check did not trace the sun's scene");
    check(sun_check.samples == check_a.samples && sun_check.within == check_a.within &&
              sun_check.farther == check_a.farther && sun_check.nearer == check_a.nearer &&
              sun_check.sky_both == check_a.sky_both && sun_check.sky_ours_hit == check_a.sky_ours_hit &&
              sun_check.game_hit_ours_missed == check_a.game_hit_ours_missed &&
              sun_check.instances == check_a.instances && sun_check.draw_instances == check_a.draw_instances &&
              sun_check.image == check_a.image,
          "A: the check against the sun's scene differs from the one against its own");
    // (The scene of the check's frame: its instances above. The last frame's sun scene may come after the check,
    // without the sections the game does not cast with, build 3.)
    std::printf("A: against the sun's scene (%u instances) the check has %u samples within 1%%, %u farther, %u nearer: "
                "%s\n",
                sun_check.instances + sun_check.draw_instances, sun_check.within, sun_check.farther, sun_check.nearer,
                sun_check.within == check_a.within && sun_check.nearer == check_a.nearer ? "as against its own"
                                                                                       : "NOT as against its own");
  }
  // With ours off (the add-on's key) characters and props are drawn only in a check's frame; their sections are kept
  // all the same (they age only in frames whose draws are processed), so a check after a long while off has every one
  // of them without waiting for builds, and so does the first scene once ours is back on (session 14: 65 and 126 of
  // about 650, then a rebuild of 2,663 at 64 a frame): its casters, as a frame without a check takes no section the
  // game does not cast with (build 3).
  if (!fake_draws.draws.empty()) {
    const uint32_t casting = fake_draws.BatchInstances(false);  // the instances of the draws the game casts with
    manager.SetSceneOn(false);
    for (int i = 0; i < 150; ++i) frames.Run();  // more presents than kSectionUnseenFrames
    const ff7rt::capture::Manager::Stats before = manager.stats();
    const ff7rt::capture::CheckResult off = run_check("A with ours off");
    const ff7rt::capture::Manager::Stats after = manager.stats();
    check(off.draw_instances == check_a.draw_instances,
          "A with ours off: " + std::to_string(off.draw_instances) + " character and prop instances in the check, not " +
              std::to_string(check_a.draw_instances));
    check(after.sections_dropped == before.sections_dropped && after.sections_waiting == before.sections_waiting,
          "A with ours off: sections dropped " + std::to_string(after.sections_dropped - before.sections_dropped) +
              ", waiting for the build budget " + std::to_string(after.sections_waiting - before.sections_waiting));
    manager.SetSceneOn(true);
    frames.Run();  // the switch's frame: draws wanted from its present on (the add-on takes the key before it)
    const ff7rt::capture::Manager::Stats on = manager.stats();
    frames.sun_scene = true;
    frames.Run();
    frames.sun_scene = false;
    check(frames.scene_instances == check_a.instances + casting,
          "A with ours back on: the first scene has " + std::to_string(frames.scene_instances) + " instances, not " +
              std::to_string(check_a.instances + casting));
    check(manager.stats().sections_waiting == on.sections_waiting, "A with ours back on: sections waited for builds");
    std::printf("A with ours off for 150 frames: the check has %u character and prop instances (with ours on %u), "
                "within 1%% %u; back on, the first scene %u instances\n",
                off.draw_instances, check_a.draw_instances, off.within, frames.scene_instances);
    // Frame generation's presents (two a frame): sections are built again as often per frame as with one (build 3:
    // the rebuild period counts the frames a section is taken in, not presents; session 15 had twice the builds).
    const auto builds_over = [&](bool generated) {
      const uint64_t start = manager.stats().sections_built;
      for (int i = 0; i < 128; ++i) {
        if (generated) manager.AtPresent();  // a generated frame's present: no game frame
        frames.Run();
      }
      return manager.stats().sections_built - start;
    };
    builds_over(false);  // first a period on the steady cycle (a section's first rebuild is spread over two periods)
    const uint64_t one = builds_over(false), two = builds_over(true);
    std::printf("A: sections built in 128 frames, %llu with one present a frame, %llu with two\n",
                static_cast<unsigned long long>(one), static_cast<unsigned long long>(two));
    check(one != 0 && two * 8 <= one * 9 && one * 8 <= two * 9,
          "A: frame generation's presents change how often sections are built again");
  }
  verify(g12, cut_a, &stored_a[g12.element], "A");
  verify(g13, cut_a13, &stored_a[g13.element], "A");
  const std::vector<uint64_t> blas_a = blas_of(g12), blas_a13 = blas_of(g13);
  const uint32_t serial_a13 = serial(g13);
  std::printf("A: ready after %d frames, %llu BLAS builds\n", first_build_frames,
              static_cast<unsigned long long>(manager.stats().blas_built));
  print_cpu("A");
  if (!frames.checks.empty() && !image_path.empty() && !frames.checks[0].image.empty()) {
    std::ofstream out(image_path, std::ios::binary);
    const uint32_t header[2] = {frames.checks[0].samples_x, frames.checks[0].samples_y};
    out.write(reinterpret_cast<const char*>(header), sizeof(header));
    out.write(reinterpret_cast<const char*>(frames.checks[0].image.data()), frames.checks[0].image.size() * 4);
    std::printf("check image: %u x %u samples -> %s\n", header[0], header[1], image_path.c_str());
  }
  // Settle (every quarantine over), then what is in use.
  frames.draws = false;
  for (int i = 0; i < 40; ++i) frames.Run();
  frames.draws = true;
  uint64_t in_use_a[5];
  manager.InUse(in_use_a);
  const uint32_t words_a = manager.status_words_in_use();

  // B. A third of group 12's meshes that can go one mip coarser do.
  std::vector<uint32_t> mips_b = original_mips_first;
  {
    int candidates = 0;
    for (uint32_t m = 0; m < g12.meshes() && m < mips_b.size(); ++m) {
      const int32_t mip_count = Load<int32_t>(g12.mesh_infos, size_t{m} * 112 + 20);
      if (int64_t{mips_b[m]} + 1 <= mip_count - 1 && candidates++ % 3 == 0) ++mips_b[m];
    }
  }
  set_mips(g12, mips_b);
  const std::vector<CpuMesh> cut_b = CpuCut(g12);
  std::vector<uint8_t> changed_b(cut_b.size());
  int meshes_b = 0;
  for (size_t m = 0; m < cut_b.size(); ++m) meshes_b += changed_b[m] = !(cut_b[m] == cut_a[m]);
  size_t prefabs_b = 0, kept_b = 0;
  for (size_t p = 0; p < g12.prefabs.size(); ++p) {
    if (prefab_triangles(g12, p, cut_b) == 0) continue;
    (prefab_changed(g12, p, changed_b) ? prefabs_b : kept_b) += 1;
  }
  std::printf("B: %d of group 12's %u meshes cut differently, in %zu prefabs (%zu kept)\n", meshes_b, g12.meshes(),
              prefabs_b, kept_b);
  check(meshes_b > 0 && prefabs_b > 0, "B: the changed mips change no cut: no test");
  const uint32_t serial_a = serial(g12);
  const ff7rt::capture::Manager::Stats before_b = manager.stats();
  int start_b = -1;
  run_until(
      [&]() {
        if (start_b < 0 && manager.stats().rebuilds > before_b.rebuilds) start_b = frames.frame;
        return serial(g12) != serial_a;
      },
      200, true, "B: the rebuild");
  const ff7rt::capture::Manager::Stats after_b = manager.stats();
  verify(g12, cut_b, &stored, "B");
  {
    int same = 0, moved = 0;
    for (size_t m = 0; m < stored.size() && m < changed_b.size(); ++m)
      if (!changed_b[m]) (stored[m] == stored_a[g12.element][m] ? same : moved) += 1;
    check(moved == 0, "B: " + std::to_string(moved) + " meshes with the same cut are stored differently");
    std::printf("B: %d meshes with the same cut stored byte for byte as in A\n", same);
  }
  const std::vector<uint64_t> blas_b = blas_of(g12);
  {
    int bad = 0;
    for (size_t p = 0; p < g12.prefabs.size() && p < blas_b.size() && p < blas_a.size(); ++p) {
      const bool empty = prefab_triangles(g12, p, cut_b) == 0;
      if (empty)
        bad += blas_b[p] != 0;
      else if (prefab_changed(g12, p, changed_b))
        bad += blas_b[p] == 0 || blas_b[p] == blas_a[p];
      else
        bad += blas_b[p] != blas_a[p];
    }
    check(bad == 0 && blas_b.size() == g12.prefabs.size(),
          "B: " + std::to_string(bad) + " prefabs rebuilt or kept wrongly");
  }
  check(after_b.rebuilds_done - before_b.rebuilds_done == 1 && after_b.prefabs_rebuilt - before_b.prefabs_rebuilt == prefabs_b &&
            after_b.prefabs_reused - before_b.prefabs_reused == kept_b,
        "B: " + std::to_string(after_b.rebuilds_done - before_b.rebuilds_done) + " rebuilds, " +
            std::to_string(after_b.prefabs_rebuilt - before_b.prefabs_rebuilt) + " prefabs rebuilt and " +
            std::to_string(after_b.prefabs_reused - before_b.prefabs_reused) + " kept");
  check(serial(g13) == serial_a13 && blas_of(g13) == blas_a13, "B: group 13 was rebuilt");
  std::printf("B: rebuilt in %d frames, %llu prefabs rebuilt, %llu kept; meshes finer %llu, coarser %llu\n",
              frames.frame - start_b, static_cast<unsigned long long>(after_b.prefabs_rebuilt - before_b.prefabs_rebuilt),
              static_cast<unsigned long long>(after_b.prefabs_reused - before_b.prefabs_reused),
              static_cast<unsigned long long>(after_b.meshes_finer - before_b.meshes_finer),
              static_cast<unsigned long long>(after_b.meshes_coarser - before_b.meshes_coarser));
  print_cpu("B");

  // C. The mips back.
  set_mips(g12, original_mips_first);
  const uint32_t serial_b = serial(g12);
  const ff7rt::capture::Manager::Stats before_c = manager.stats();
  int start_c = -1;
  run_until(
      [&]() {
        if (start_c < 0 && manager.stats().rebuilds > before_c.rebuilds) start_c = frames.frame;
        return serial(g12) != serial_b;
      },
      200, true, "C: the rebuild");
  check(start_b >= 0 && start_c - start_b >= static_cast<int>(settings.rebuild_frames),
        "C: rebuilt " + std::to_string(start_c - start_b) + " frames after B's, closer than rebuild_frames");
  verify(g12, cut_a, &stored, "C");
  check(stored == stored_a[g12.element], "C: group 12's triangles are not stored as in A");
  const std::vector<uint64_t> blas_c = blas_of(g12);
  {
    int bad = 0;
    for (size_t p = 0; p < g12.prefabs.size() && p < blas_c.size(); ++p) {
      if (prefab_triangles(g12, p, cut_a) == 0)
        bad += blas_c[p] != 0;
      else if (prefab_changed(g12, p, changed_b))
        bad += blas_c[p] == 0 || blas_c[p] == blas_b[p];
      else
        bad += blas_c[p] != blas_a[p];
    }
    check(bad == 0, "C: " + std::to_string(bad) + " prefabs rebuilt or kept wrongly");
  }
  const ff7rt::capture::CheckResult check_c = run_check("C");
  check(check_c.samples == check_a.samples && check_c.within == check_a.within && check_c.farther == check_a.farther &&
            check_c.nearer == check_a.nearer && check_c.game_hit_ours_missed == check_a.game_hit_ours_missed &&
            check_c.sky_both == check_a.sky_both && check_c.sky_ours_hit == check_a.sky_ours_hit &&
            memcmp(check_c.bins, check_a.bins, sizeof(check_a.bins)) == 0,
        "C: the check differs from A's");
  std::printf("C: rebuilt %d frames after B's rebuild began; the check as in A (within 1%% %u of %u samples, "
              "nearer %u, no hit %u)\n",
              start_c - start_b, check_c.within, check_c.samples, check_c.nearer, check_c.game_hit_ours_missed);
  print_cpu("C");

  // D. Churn, once with the mips changed again just after a rebuild began, ending at A's mips.
  std::vector<uint32_t> mips_d = original_mips_first;  // another third: the ones B left alone
  {
    int candidates = 0;
    for (uint32_t m = 0; m < g12.meshes() && m < mips_d.size(); ++m) {
      const int32_t mip_count = Load<int32_t>(g12.mesh_infos, size_t{m} * 112 + 20);
      if (int64_t{mips_d[m]} + 1 <= mip_count - 1 && candidates++ % 3 == 1) ++mips_d[m];
    }
  }
  const auto rebuild_to = [&](const std::vector<uint32_t>& mips, const std::string& what) {
    const uint32_t before = serial(g12);
    set_mips(g12, mips);
    run_until([&]() { return serial(g12) != before; }, 200, true, what);
  };
  for (int cycle = 0; cycle < 3; ++cycle) {
    rebuild_to(mips_b, "D: cycle " + std::to_string(cycle) + " to B");
    rebuild_to(mips_d, "D: cycle " + std::to_string(cycle) + " to D");
  }
  {
    // From D to B, and to A's mips as soon as that rebuild has begun: its copy takes A's mips, so it is cut with
    // them; the next rebuild (the mips are not the B the copy was planned for) must find nothing to rebuild.
    const uint32_t before = serial(g12);
    const ff7rt::capture::Manager::Stats s0 = manager.stats();
    set_mips(g12, mips_b);
    run_until([&]() { return building(g12) != 0; }, 100, true, "D: the rebuild to B beginning");
    set_mips(g12, original_mips_first);
    run_until([&]() { return serial(g12) != before; }, 200, true, "D: the rebuild with A's mips");
    const uint32_t rebuilt = serial(g12);
    run_until([&]() { return manager.stats().rebuilds_unchanged > s0.rebuilds_unchanged; }, 100, true,
              "D: the next rebuild finding nothing to rebuild");
    check(serial(g12) == rebuilt && building(g12) == 0, "D: a generation was swapped in that had nothing new");
  }
  verify(g12, cut_a, &stored, "D");
  check(stored == stored_a[g12.element], "D: group 12's triangles are not stored as in A");
  {
    const std::vector<uint64_t> blas_d = blas_of(g12);
    int bad = 0;
    for (size_t p = 0; p < g12.prefabs.size() && p < blas_d.size(); ++p)
      bad += (blas_d[p] == 0) != (prefab_triangles(g12, p, cut_a) == 0);
    check(bad == 0, "D: " + std::to_string(bad) + " prefabs without the BLAS they need, or with one they do not");
  }
  verify(g13, cut_a13, &stored, "D");
  check(serial(g13) == serial_a13 && blas_of(g13) == blas_a13, "D: group 13 was rebuilt");
  frames.draws = false;
  for (int i = 0; i < 40; ++i) frames.Run();
  frames.draws = true;
  uint64_t in_use_d[5];
  manager.InUse(in_use_d);
  const char* buffers[5] = {"copies", "work", "soup", "BLAS", "scratch"};
  for (int b = 0; b < 5; ++b)
    check(in_use_d[b] == in_use_a[b], std::string("D: ") + buffers[b] + " in use " + std::to_string(in_use_d[b]) +
                                          ", after A " + std::to_string(in_use_a[b]));
  check(manager.status_words_in_use() == words_a && words_a == 0,
        "D: " + std::to_string(manager.status_words_in_use()) + " status words in use, after A " +
            std::to_string(words_a));
  const ff7rt::capture::Manager::Stats end = manager.stats();
  std::printf("D: %llu rebuilds started, %llu done, %llu found nothing to rebuild; memory and status words in use "
              "as after A\n",
              static_cast<unsigned long long>(end.rebuilds), static_cast<unsigned long long>(end.rebuilds_done),
              static_cast<unsigned long long>(end.rebuilds_unchanged));
  check(end.meshes_unexpected == 0 && end.no_room == 0 && end.no_status == 0 && end.stale == 0,
        "unexpected triangle counts " + std::to_string(end.meshes_unexpected) + ", no room " +
            std::to_string(end.no_room) + ", no status word " + std::to_string(end.no_status) + ", stale records " +
            std::to_string(end.stale));
  print_cpu("D");

  // E. Both groups' mips change while the base pass is not drawn.
  const std::vector<uint32_t> original_mips_13 = g13.mips;
  std::vector<uint32_t> mips_e13 = original_mips_13;
  {
    int candidates = 0;
    for (uint32_t m = 0; m < g13.meshes() && m < mips_e13.size(); ++m) {
      const int32_t mip_count = Load<int32_t>(g13.mesh_infos, size_t{m} * 112 + 20);
      if (int64_t{mips_e13[m]} + 1 <= mip_count - 1 && candidates++ % 3 == 0) ++mips_e13[m];
    }
  }
  {
    const uint32_t before12 = serial(g12), before13 = serial(g13);
    const ff7rt::capture::Manager::Stats s0 = manager.stats();
    frames.base = false;
    set_mips(g12, mips_b);
    set_mips(g13, mips_e13);
    int began = -1;
    run_until(
        [&]() {
          if (began < 0 && manager.stats().rebuilds - s0.rebuilds >= 1) began = frames.frame;
          return manager.stats().rebuilds - s0.rebuilds >= 2;
        },
        400, true, "E: both rebuilds beginning while the base pass is not drawn");
    const int second = frames.frame;
    for (uint32_t i = 0; i < settings.stuck_frames + 10; ++i) frames.Run();  // both waiting longer than stuck_frames
    int wanted = 0;
    for (int i = 0; i < 20; ++i) {
      frames.Run();
      wanted += manager.base_surveys_wanted();  // (its close is wanted every frame for the scene)
    }
    check(serial(g12) == before12 && serial(g13) == before13 && all_ready(),
          "E: a generation changed while the base pass was not drawn");
    check(wanted <= 10, "E: the base pass's surveys wanted in " + std::to_string(wanted) +
                            " of 20 frames with only requests waiting longer than stuck_frames");
    frames.base = true;
    const int back = frames.frame;
    run_until([&]() { return serial(g12) != before12 && serial(g13) != before13; }, 200, true,
              "E: both rebuilds finishing once the base pass is drawn again");
    std::printf("E: the second rebuild began %d frames after the first, while it waited (stuck after %u frames); "
                "the base pass's surveys then wanted in %d of 20 frames; both done %d frames after it was drawn "
                "again\n",
                second - began, settings.stuck_frames, wanted, frames.frame - back);
    verify(g12, cut_b, &stored, "E");
    verify(g13, CpuCut(g13), &stored, "E");
  }
  {
    const uint32_t before12 = serial(g12), before13 = serial(g13);
    set_mips(g12, original_mips_first);
    set_mips(g13, original_mips_13);
    run_until([&]() { return serial(g12) != before12 && serial(g13) != before13; }, 400, true,
              "E: both back to A's mips");
  }
  verify(g12, cut_a, &stored, "E (back)");
  check(stored == stored_a[g12.element], "E: group 12's triangles are not stored as in A");
  verify(g13, cut_a13, &stored, "E (back)");
  check(stored == stored_a[g13.element], "E: group 13's triangles are not stored as in A");
  frames.draws = false;
  for (int i = 0; i < 40; ++i) frames.Run();
  frames.draws = true;
  uint64_t in_use_e[5];
  manager.InUse(in_use_e);
  for (int b = 0; b < 5; ++b)
    check(in_use_e[b] == in_use_a[b], std::string("E: ") + buffers[b] + " in use " + std::to_string(in_use_e[b]) +
                                          ", after A " + std::to_string(in_use_a[b]));
  check(manager.status_words_in_use() == 0,
        "E: " + std::to_string(manager.status_words_in_use()) + " status words in use");
  const ff7rt::capture::Manager::Stats end_e = manager.stats();
  check(end_e.meshes_unexpected == 0 && end_e.no_room == 0 && end_e.no_status == 0 && end_e.stale == 0,
        "E: unexpected triangle counts, no room, no status word or stale records");
  print_cpu("E");
  check(manager.group_count() == elements.size(), "groups found: " + std::to_string(manager.group_count()));

  // Build 3 (7), after session 20's fault: a character 50 times its size at the camera (its Primitive's basis scaled:
  // within the instance guard's limits) is around much of the view; the check finds ours nearer on more than 5% of its
  // samples, and its note names a character's section as the most of its suspects. Then the character as it was, and
  // the check as A's again.
  if (!fake_draws.draws.empty()) {
    ff7rt::test::FakeDraw* grown = nullptr;  // the largest character section the game casts with
    for (ff7rt::test::FakeDraw& f : fake_draws.draws)
      if (f.skinned() && f.casts && f.prim.size() >= 64 && (grown == nullptr || f.triangles() > grown->triangles()))
        grown = &f;
    // Its own centre (its indexed vertices' bounds, in mesh space) at the camera: the camera's translated origin less
    // the View's translation (the instance adds that back), less the centre's offset. As session 20's check found ours:
    // hit within centimetres of the camera everywhere.
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (uint32_t i = 0; i < grown->index_count; ++i) {
      uint32_t index = 0;
      memcpy(&index, grown->idx.data() + size_t{i} * grown->index_stride, grown->index_stride);
      const int64_t v = int64_t{index} + grown->base_vertex;
      if (v < 0 || size_t(v + 1) * 12 > grown->pos.size()) continue;
      float p[3];
      memcpy(p, grown->pos.data() + size_t(v) * 12, 12);
      for (int a = 0; a < 3; ++a) lo[a] = std::min(lo[a], p[a]), hi[a] = std::max(hi[a], p[a]);
    }
    const float centre[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
    const std::vector<float>& view = fake_draws.view;
    const auto scale = [&](float factor) {
      std::vector<float> rows(16);
      memcpy(rows.data(), grown->prim.data(), 64);
      for (int k = 0; k < 12; ++k) rows[k] *= factor;
      if (factor != 1.0f)
        for (int k = 0; k < 3; ++k)
          rows[12 + k] = view[304 + k] - view[312 + k] -
                         (centre[0] * rows[k] + centre[1] * rows[4 + k] + centre[2] * rows[8 + k]);
      void* mapped = nullptr;
      grown->prim_buf->Map(0, nullptr, &mapped);
      memcpy(mapped, rows.data(), 64);
      grown->prim_buf->Unmap(0, nullptr);
    };
    const ff7rt::capture::CheckResult before_grown = run_check("before a character grows");
    const size_t named_before = named_checks.size();
    const uint64_t guarded_before = manager.stats().guarded_instances;
    scale(50.0f);
    const ff7rt::capture::CheckResult grown_check = run_check("a character grown 50 times");
    for (int i = 0; i < 2; ++i) frames.Run();  // its notes reported
    scale(1.0f);
    const ff7rt::capture::CheckResult back = run_check("the character as it was");
    // Build 3 (5d): the character's sections are one instance, named as a character.
    const bool named = named_checks.size() == named_before + 1 &&
                       named_checks.back().find(" at instance ") != std::string::npos &&
                       named_checks.back().find("a character (its key") != std::string::npos;
    // The most of the suspects first: their count comes right after the colon that ends the note's head.
    const size_t head = named_checks.empty() ? std::string::npos : named_checks.back().find("in all): ");
    const bool first_is_character =
        named && head != std::string::npos &&
        named_checks.back().find("a character (its key", head) < named_checks.back().find(';', head);
    check(grown_check.nearer + grown_check.sky_ours_hit > grown_check.samples / 20 && named && first_is_character &&
              manager.stats().guarded_instances == guarded_before && back.nearer == before_grown.nearer &&
              back.within == before_grown.within,
          "a character grown 50 times: nearer " + std::to_string(grown_check.nearer) + " and sky hit " +
              std::to_string(grown_check.sky_ours_hit) + " of " + std::to_string(grown_check.samples) + ", named " +
              (named ? named_checks.back() : std::string("nothing")) + "; back as it was: nearer " +
              std::to_string(back.nearer) + " (before " + std::to_string(before_grown.nearer) + ")");
    std::printf("a character grown 50 times (event %u): ours nearer on %u and hitting the sky on %u of %u samples "
                "(within %u, farther %u; before: within %u, farther %u); %s\n",
                grown->eid, grown_check.nearer, grown_check.sky_ours_hit, grown_check.samples, grown_check.within,
                grown_check.farther, before_grown.within, before_grown.farther,
                named ? named_checks.back().c_str() : "no check named");
  }
  // Build 3 (7b), after session 20's slivers: a control point of group 12's copy that has a BLAS given a quaternion of
  // length 10 (as a copy caught while its group streams might hold): the sun's scenes place nothing for it, count it
  // and name the group; put back, nothing more is counted.
  {
    uint32_t offset = 0, bytes = 0;
    ff7rt::capture::Manager::GroupView view;
    const bool known = manager.CopyOf(g12.fingerprint, PassKind::kCulling, 0, &offset, &bytes) &&
                       manager.GroupOf(g12.fingerprint, &view);
    const std::vector<uint8_t> points =
        known ? gpu.Read(manager.copies(), size_t{offset} + bytes) : std::vector<uint8_t>();
    uint32_t pick = ~0u;
    for (uint32_t k = 0; known && size_t{k} * 32 + 32 <= bytes && pick == ~0u; ++k) {
      uint32_t head = 0;
      memcpy(&head, points.data() + offset + size_t{k} * 32, 4);
      const uint32_t prefab = head & 0x3FFFFFFFu;
      if (prefab < view.blas.size() && view.blas[prefab] != 0) pick = k;
    }
    check(pick != ~0u, "group 12: no control point with a BLAS in our copy");
    if (pick != ~0u) {
      const uint64_t at = uint64_t{offset} + uint64_t{pick} * 32 + 16;  // its quaternion
      const float garbage[4] = {10, 0, 0, 0};
      ID3D12Resource* bad = gpu.Upload(garbage, 16);
      ID3D12Resource* good = gpu.Upload(points.data() + at, 16);
      const auto put = [&](ID3D12Resource* from) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(manager.copies(), at, from, 0, 16); });
      };
      const uint64_t before = manager.stats().guarded_control_points;
      const size_t lines_before = guard_lines.size();
      frames.sun_scene = true;
      put(bad);
      for (int i = 0; i < 8; ++i) frames.Run();  // its scenes built and read back
      const uint64_t while_bad = manager.stats().guarded_control_points - before;
      put(good);
      for (int i = 0; i < 8; ++i) frames.Run();  // the last scenes with it read back
      const uint64_t settled = manager.stats().guarded_control_points - before;
      for (int i = 0; i < 8; ++i) frames.Run();
      const uint64_t later = manager.stats().guarded_control_points - before;
      frames.sun_scene = false;
      char group[24];
      snprintf(group, sizeof(group), "%016llx", static_cast<unsigned long long>(g12.fingerprint));
      bool named = false;
      for (size_t i = lines_before; i < guard_lines.size(); ++i)
        named |= guard_lines[i].find(std::string("the environment's group ") + group) != std::string::npos;
      check(while_bad >= 1 && later == settled && named,
            "a garbage quaternion: " + std::to_string(while_bad) + " placements guarded while it was there, " +
                std::to_string(settled) + " then " + std::to_string(later) + " after it was put back, group 12 " +
                (named ? "named" : "not named"));
      std::printf("a control point of group 12 given a quaternion of length 10: placed nowhere and counted in %llu "
                  "scenes, its group %s; put back, the count stayed at %llu\n",
                  static_cast<unsigned long long>(while_bad), named ? "named" : "NOT named",
                  static_cast<unsigned long long>(later));
      bad->Release();
      good->Release();
    }
  }

  // Build 3 (7c), after session 21's spike: B's mips for group 12 again, but the game's pool changes after the cut (a
  // vertex of a meshlet the new cut takes moved 1 km, as a slot the game gave to another mesh would hold it). Each
  // decode of the rebuild finds it stale and is dropped (counted, the group named): no BLAS is built from it and the
  // generation in use stays. The vertex put back, the rebuild ends with B's references; A's mips back, with A's. Run
  // twice: with the frame's one list, then with the base pass also in a list closed after it but submitted before it
  // (fake_frames.hpp late_base_list), where a decode's counters come from that list's record, read first because the
  // records are read in submission order (in slot order the frame's list's record, with none, would come first).
  {
    const ff7rt::capture::Manager::Stats start = manager.stats();
    check(start.stale_decodes == 0 && start.decodes_unchecked == 0,
          "(7c): Kalm's decodes: " + std::to_string(start.stale_decodes) + " dropped as stale, " +
              std::to_string(start.decodes_unchecked) + " taken without their counters");
  }
  // A meshlet of a mesh whose cut B changes, in B's cut: its first triangle's first vertex.
  uint32_t vertex_7c = ~0u;
  for (size_t m = 0; m < cut_b.size() && vertex_7c == ~0u; ++m) {
    if (!changed_b[m] || cut_b[m].meshlets.empty()) continue;
    const uint32_t k = cut_b[m].meshlets.front();
    if (size_t{k} * 4 + 4 > g12.meshlets.size() || g12.meshlets[k * 4 + 2] == 0) continue;
    const uint32_t local = g12.prims[g12.meshlets[k * 4 + 3]] & 1023u;
    vertex_7c = g12.uvi[g12.meshlets[k * 4 + 1] + local];
  }
  const bool movable = vertex_7c != ~0u && size_t{vertex_7c} * 12 + 12 <= g12.positions.size();
  check(movable, "(7c): no vertex of B's cut to move");
  const auto stale_rebuild = [&](const std::string& label) {
    const int wrong_before = check.wrong;
    const ff7rt::capture::Manager::Stats start = manager.stats();
    std::vector<uint32_t> words(g12.positions.size() / 4), moved;
    memcpy(words.data(), g12.positions.data(), words.size() * 4);
    moved = words;
    float x;
    memcpy(&x, &moved[size_t{vertex_7c} * 3], 4);
    x += 1e5f;
    memcpy(&moved[size_t{vertex_7c} * 3], &x, 4);
    const uint32_t positions = FirstArray(PassKind::kBase) + 4;
    check(game.WriteWords(PassKind::kBase, positions, g12.element, moved), label + ": the vertex could not be moved");
    const uint32_t serial_before = serial(g12);
    const std::vector<uint64_t> blas_before = blas_of(g12);
    const size_t lines_before = guard_lines.size();
    set_mips(g12, mips_b);
    // Two rebuilds dropped (the second rebuild_frames after the first began); the generation in use kept throughout.
    run_until([&]() { return manager.stats().stale_decodes >= start.stale_decodes + 2; }, 300, true,
              label + ": the stale rebuilds");
    const ff7rt::capture::Manager::Stats dropped = manager.stats();
    char group[24];
    snprintf(group, sizeof(group), "%016llx", static_cast<unsigned long long>(g12.fingerprint));
    bool named = false;
    for (size_t i = lines_before; i < guard_lines.size(); ++i)
      named |= guard_lines[i].find(std::string("group ") + group + "'s decode found") != std::string::npos;
    const bool kept = serial(g12) == serial_before && blas_of(g12) == blas_before;
    check(kept && dropped.rebuilds_done == start.rebuilds_done && dropped.prefabs_rebuilt == start.prefabs_rebuilt &&
              named,
          label + ": while the vertex was moved, the generation in use " + std::string(kept ? "kept" : "replaced") +
              ", " + std::to_string(dropped.rebuilds_done - start.rebuilds_done) + " rebuilds done, " +
              std::to_string(dropped.prefabs_rebuilt - start.prefabs_rebuilt) + " prefabs rebuilt, group 12 " +
              (named ? "named" : "not named"));
    // The vertex back: the next rebuild (a decode recorded before may still come back stale) ends with B's cut.
    check(game.WriteWords(PassKind::kBase, positions, g12.element, words),
          label + ": the vertex could not be put back");
    run_until([&]() { return serial(g12) != serial_before; }, 300, true,
              label + ": the rebuild once the vertex is back");
    const ff7rt::capture::Manager::Stats rebuilt = manager.stats();
    verify(g12, cut_b, &stored, label);
    for (int i = 0; i < 40; ++i) frames.Run();
    check(manager.stats().stale_decodes == rebuilt.stale_decodes, label + ": stale decodes after the clean rebuild");
    // A's mips back.
    const uint32_t serial_b7c = serial(g12);
    set_mips(g12, original_mips_first);
    run_until([&]() { return serial(g12) != serial_b7c; }, 300, true, label + ": A's mips back");
    verify(g12, cut_a, &stored, label + " A");
    check(stored == stored_a[g12.element], label + ": group 12's triangles are not stored as in A");
    const ff7rt::capture::Manager::Stats finish = manager.stats();
    check(finish.decodes_unchecked == start.decodes_unchecked,
          label + ": " + std::to_string(finish.decodes_unchecked - start.decodes_unchecked) +
              " decodes taken as done without their counters");
    if (check.wrong != wrong_before) {
      std::printf("%s: FAILED (above)\n", label.c_str());
      return;
    }
    std::printf("%s: a vertex of B's cut of group 12 moved 1 km: %llu rebuilds dropped as stale (%llu triangles), the "
                "generation in use kept and no BLAS built from them, the group named; put back, rebuilt with B's "
                "references (%llu dropped in all), then A's mips back with A's triangles; no decode without its "
                "counters\n",
                label.c_str(), static_cast<unsigned long long>(dropped.stale_decodes - start.stale_decodes),
                static_cast<unsigned long long>(dropped.stale_triangles - start.stale_triangles),
                static_cast<unsigned long long>(rebuilt.stale_decodes - start.stale_decodes));
  };
  if (movable) {
    stale_rebuild("(7c) one list");
    frames.late_base_list = true;
    stale_rebuild("(7c) a base list submitted first");
    frames.late_base_list = false;
  }

  // Build 3 (5d), after session 24: the game gives a character's draws a Primitive buffer at another address every
  // frame (a uniform buffer of the frame's). A character keeps its BLAS all the same, its identity being its sections:
  // once the buffers move, its BLAS work is refits (90% at least: a few are due to be built again), no character or
  // section is dropped, and the check is as before.
  if (!fake_draws.draws.empty()) {
    const ff7rt::capture::CheckResult still = run_check("before the Primitive buffers move");
    check(fake_draws.MovePrimitives(gpu, true), "moving Primitive buffers: no copies");
    primitives_moving = true;
    for (int i = 0; i < 4; ++i) frames.Run();
    const ff7rt::capture::Manager::Stats before = manager.stats();
    for (int i = 0; i < 30; ++i) frames.Run();
    const ff7rt::capture::Manager::Stats after = manager.stats();
    const ff7rt::capture::CheckResult moving = run_check("the Primitive buffers moving");
    primitives_moving = false;
    fake_draws.MovePrimitives(gpu, false);
    const uint64_t built = after.characters_built - before.characters_built;
    const uint64_t refit = after.characters_refit - before.characters_refit;
    const bool same = moving.samples == still.samples && moving.within == still.within &&
                      moving.farther == still.farther && moving.nearer == still.nearer &&
                      moving.draw_instances == still.draw_instances &&
                      memcmp(moving.bins, still.bins, sizeof(still.bins)) == 0;
    check(refit != 0 && built * 10 <= built + refit && after.characters_dropped == before.characters_dropped &&
              after.sections_dropped == before.sections_dropped && same,
          "Primitive buffers moving every frame: in 30 frames characters built " + std::to_string(built) +
              ", refit " + std::to_string(refit) + ", dropped " +
              std::to_string(after.characters_dropped - before.characters_dropped) + ", sections dropped " +
              std::to_string(after.sections_dropped - before.sections_dropped) + "; the check " +
              (same ? "as before" : "changed"));
    std::printf("Primitive buffers moving every frame (as the game's): in 30 frames characters built %llu and refit "
                "%llu, dropped %llu, sections dropped %llu; the check %s (within 1%% %u of %u samples, %u character "
                "and prop instances)\n",
                static_cast<unsigned long long>(built), static_cast<unsigned long long>(refit),
                static_cast<unsigned long long>(after.characters_dropped - before.characters_dropped),
                static_cast<unsigned long long>(after.sections_dropped - before.sections_dropped),
                same ? "as before" : "CHANGED", moving.within, moving.samples, moving.draw_instances);
  }

  // Build 3 (5g): a character farther than character_half_rate_cm from the camera is refit every other frame, its
  // placement every frame. At 10 m (Kalm's view has characters on both sides of it): over 40 frames every character
  // is built, refit or kept each frame; the far ones are kept on half of them (less their builds), the near ones never;
  // the check as before (the fake game's bones do not move, so a kept BLAS is the refit one). Each character's distance
  // is its own (its instance's translation in the draw ring: the fake game's characters stand still), and in two frames
  // in a row a near one is kept in neither, a far one (not built in either) in exactly one.
  if (!fake_draws.draws.empty()) {
    const ff7rt::capture::CheckResult every = run_check("every character refit every frame");
    manager.SetCharacterHalfRate(1000);
    for (int i = 0; i < 6; ++i) frames.Run();  // the distances read back
    uint32_t far_count = 0, near_count = 0, unknown = 0;
    for (const float d : manager.CharacterDistances()) (d < 0 ? unknown : d > 1000 ? far_count : near_count) += 1;
    const ff7rt::capture::Manager::Stats before = manager.stats();
    constexpr int kFrames = 40;
    for (int i = 0; i < kFrames; ++i) frames.Run();
    const ff7rt::capture::Manager::Stats after = manager.stats();
    using Placement = ff7rt::capture::Manager::CharacterPlacement;
    uint32_t own_distance = 0, other_distance = 0;
    const auto placed = [&] {
      const std::vector<Placement> p = manager.CharacterPlacements();
      uint32_t end = 0;
      for (const Placement& c : p) end = std::max(end, c.instance + 1);
      const std::vector<uint8_t> ring = gpu.Read(manager.draw_ring(), size_t{end} * 64);
      for (const Placement& c : p) {
        float t[3];  // the instance's translation: the 3x4 transform's last column
        for (int r = 0; r < 3; ++r) memcpy(&t[r], ring.data() + size_t{c.instance} * 64 + 16 * r + 12, 4);
        const float length = std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
        (std::fabs(length - c.distance) <= 1e-3f * std::max(1.0f, length) ? own_distance : other_distance) += 1;
      }
      return p;
    };
    const std::vector<Placement> first = placed();
    frames.Run();
    const std::vector<Placement> second = placed();
    std::map<uint64_t, const Placement*> before_work;
    for (const Placement& c : first) before_work[c.key] = &c;
    uint32_t in_both = 0, near_kept = 0, far_pairs = 0, far_once = 0;
    for (const Placement& c : second) {
      const auto f = before_work.find(c.key);
      if (f == before_work.end()) continue;
      ++in_both;
      const int kept_frames = (f->second->work == 0) + (c.work == 0);
      if (c.distance <= 1000) {
        near_kept += kept_frames != 0;
      } else if (f->second->work != 2 && c.work != 2) {
        ++far_pairs;
        far_once += kept_frames == 1;
      }
    }
    const ff7rt::capture::CheckResult half = run_check("far characters refit every other frame");
    manager.SetCharacterHalfRate(0);
    const uint64_t built = after.characters_built - before.characters_built;
    const uint64_t refit = after.characters_refit - before.characters_refit;
    const uint64_t kept = after.characters_kept_far - before.characters_kept_far;
    const uint64_t per_frame = uint64_t{far_count + near_count} * kFrames;
    const bool same = half.samples == every.samples && half.within == every.within && half.farther == every.farther &&
                      half.nearer == every.nearer && memcmp(half.bins, every.bins, sizeof(every.bins)) == 0;
    const uint32_t characters = far_count + near_count;
    check(unknown == 0 && far_count != 0 && near_count != 0 && built + refit + kept == per_frame &&
              kept <= uint64_t{far_count} * kFrames / 2 && kept + built >= uint64_t{far_count} * kFrames / 2 &&
              refit + built >= uint64_t{near_count} * kFrames && same && first.size() == characters &&
              second.size() == characters && other_distance == 0 && in_both == characters && near_kept == 0 &&
              far_pairs != 0 && far_once == far_pairs,
          "far characters every other frame: " + std::to_string(far_count) + " far, " +
              std::to_string(near_count) + " near, " + std::to_string(unknown) + " with no distance; in " +
              std::to_string(kFrames) + " frames built " + std::to_string(built) + ", refit " + std::to_string(refit) +
              ", kept " + std::to_string(kept) + "; placed " + std::to_string(first.size()) + " and " +
              std::to_string(second.size()) + " (" + std::to_string(in_both) + " in both), distances not their own " +
              std::to_string(other_distance) + "; near ones kept " + std::to_string(near_kept) + ", far ones kept in " +
              "one frame of two " + std::to_string(far_once) + " of " + std::to_string(far_pairs) + "; the check " +
              (same ? "as before" : "changed"));
    std::printf("far characters (beyond 10 m) refit every other frame: %u far and %u near; in %d frames %llu "
                "refits, %llu kept, %llu builds; each its own distance (%u of %u placements); in two frames a near "
                "one kept %u times, a far one kept in one of them %u of %u; the check %s\n",
                far_count, near_count, kFrames, static_cast<unsigned long long>(refit),
                static_cast<unsigned long long>(kept), static_cast<unsigned long long>(built), own_distance,
                own_distance + other_distance, near_kept, far_once, far_pairs, same ? "as before" : "CHANGED");
  }

  manager.AtPresent();
  const std::vector<std::string> last = manager.Report();
  for (const std::string& line : last)
    if (line.rfind("Capture:", 0) == 0 || line.rfind("GPU time", 0) == 0) std::printf("%s\n", line.c_str());
  const UINT64 errors = gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("%d frames; debug layer errors: %llu%s\n%s\n", frames.frame, static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  manager.Shutdown();
  return pass ? 0 : 1;
}
