// Offline test of the whole capture (src/capture/capture_manager.cpp) over simulated frames on fake game tables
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
//   F  Finer at once, coarser late (Settings::coarsen_frames, 0 in A to E: every cut taken): group 12's mips to B's
//      (only coarser) leave the generation in use, and back at A's nothing is rebuilt, then or later; left at B's the
//      coarser cut is taken once it has stood coarsen_frames, the finer one (A's mips again) as soon as rebuild_frames
//      allows; with memory short a coarser cut is taken without that wait. Everything as after A at the end.
// manager_test <survey reference> <cut reference> <chain reference file> <depth dump folder> <View cbuffer file>
//              [--gbv | --timing] [--verbose] [--image <file>] [--hair <GBufferB>] [--draws <draws reference
//              folder>]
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
#include <functional>
#include <map>
#include <new>
#include <set>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu/gpu_crash.hpp"
#include "group_reference.hpp"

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
void operator delete(void* p) noexcept {
  std::free(p);
}
void operator delete(void* p, size_t) noexcept {
  std::free(p);
}

namespace {

using ff7rt::PassKind;
using ff7rt::test::As;
using ff7rt::test::CpuCut;
using ff7rt::test::CpuDecode;
using ff7rt::test::CpuMesh;
using ff7rt::test::Fnv;
using ff7rt::test::GroupData;
using ff7rt::test::SortedHash;
using ff7rt::test::Triangle;

template <class T>
T Load(const std::vector<uint8_t>& bytes, size_t at) {
  return ff7rt::test::LoadAt<T>(bytes, at);
}

// The rasterized hair test is dithered. The depth check casts every fourth pixel
// against a fixed coverage mask. For close-ups, report separately an earlier hit
// corroborated by the game's hair model AND depth at an adjacent render pixel.
// Only for a full-size D32S8 / GBufferB pair. Preserve the raw sample count.
uint32_t HairNeighbours(const ff7rt::capture::CheckResult& result, const char* folder, const std::string& buffer_b,
                        uint32_t width, uint32_t height, ff7rt::test::Checks& check) {
  if (buffer_b.empty()) return 0;
  const auto raw = ff7rt::test::ReadFile(ff7rt::test::SceneDepthStem(folder).string() + ".bin");
  const auto models = ff7rt::test::ReadFile(buffer_b);
  const size_t pixels = size_t{width} * height;
  constexpr size_t kValues = ff7rt::capture::kCheckImageBytes / 4;  // ours, the game's, ...
  if (raw.size() != pixels * 8 || models.size() != pixels * 4 || result.samples_x * 4 != width ||
      result.samples_y * 4 != height || result.image.size() != kValues * result.samples) {
    check(false, "need full-frame D32S8, GBufferB and depth-check distances at stride 4");
    return 0;
  }
  uint32_t matched = 0, nearer = 0;
  for (size_t i = 0; i < result.samples; ++i) {
    const float ours = result.image[kValues * i], game = result.image[kValues * i + 1];
    if (!(ours > 0 && ours < 0.99f * game)) continue;
    ++nearer;
    const size_t pixel = (4 * (i / result.samples_x) + 2) * width + 4 * (i % result.samples_x) + 2;
    const float z = Load<float>(raw, pixel * 8);
    if (!(z > 0)) continue;
    bool hair = false;
    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx) {
        const size_t n = pixel + dy * static_cast<int>(width) + dx;
        if (n == pixel || (models[4 * n + 3] & 15u) != 7u) continue;
        // Infinite reverse-Z. Project a neighbour's depth onto the sampled
        // camera ray before applying the same 1% criterion as depth_check.
        const float nz = Load<float>(raw, n * 8);
        if (nz > 0 && std::abs(ours * nz - game * z) <= 0.01f * game * z) hair = true;
      }
    if (hair) ++matched;
  }
  check(nearer == result.nearer && matched <= result.nearer, "nearer samples disagree with the GPU");
  std::printf("A: %u nearer, of which %u match a neighbouring hair pixel at the same depth\n", nearer, matched);
  return std::min(matched, result.nearer);
}

uint32_t FirstArray(PassKind kind) {
  return ff7rt::FirstArrayResource(kind);
}

}  // namespace

// Exercise the production queue lifecycle without the captured Kalm scene files.
static int UploadLifetime() {
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(true, true)) return 2;
  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  for (int cycle = 0; cycle < 2; ++cycle) {
    std::string error;
    if (!manager.Initialize(gpu.device, ff7rt::test::FakeSettings(), &error)) {
      std::printf("manager: %s\n", error.c_str());
      return 1;
    }
    {
      ff7rt::capture::ListWork producer, consumer, other;
      const auto first = manager.ReserveUpload(&producer, 1);
      check(first.generation && !manager.RetainUpload(&consumer, first), "unsubmitted probe upload exposed");
      manager.AtReset(&producer);
      const auto next = manager.ReserveUpload(&other, 1);
      check(next.generation && next.generation != first.generation && !manager.RetainUpload(&consumer, first),
            "stale probe generation accepted");
      ff7rt::capture::Submission pending;
      manager.AtExecute(gpu.queue(), &other, &pending);
      manager.AtPresent();
      check(!manager.RetainUpload(&consumer, next), "probe published before native submission");
      gpu.Run([](ID3D12GraphicsCommandList*) {});
      manager.FinishExecute(gpu.queue(), &pending);
      check(manager.RetainUpload(&consumer, next), "submitted probe bank inaccessible");
      manager.AtPresent();
      gpu.WaitIdle();
      manager.AtPresent();
      check(!manager.ReserveUpload(&producer, 1).generation, "water consumer lost its bank on producer retirement");
      manager.AtReset(&consumer);
      check(manager.ReserveUpload(&producer, 1).generation && !manager.RetainUpload(&consumer, next),
            "bank reuse did not invalidate the old view");
      manager.AtReset(&producer);
    }

    manager.Shutdown();
    manager.Shutdown();
  }
  const auto errors = gpu.DebugErrors();
  std::printf("upload lifetime, two device-state cycles: %d failures, %llu GPU errors\n", check.wrong,
              static_cast<unsigned long long>(errors));
  return check.wrong || errors ? 1 : 0;
}

int main(int argc, char** argv) {
  if (argc == 2 && std::string(argv[1]) == "--upload-lifetime") return UploadLifetime();
  // Two actors can wear the same mesh with distinct cutouts. Prop instances share one mask.
  ff7rt::capture::DrawRecord mask_a{};
  mask_a.section = 17;
  mask_a.primitive = 256;
  mask_a.mask_view = 42;
  auto mask_b = mask_a;
  mask_b.primitive = 512;
  mask_b.mask_view = 63;
  if (mask_a.MaskKey() != mask_b.MaskKey()) return 1;
  mask_a.skinned = mask_b.skinned = true;
  if (mask_a.MaskKey() == mask_b.MaskKey()) return 1;
  mask_b.mask_view = mask_a.mask_view;
  mask_b.mask.ptr = 768;  // same source view in another descriptor table and frame
  if (mask_a.MaskKey() != mask_b.MaskKey()) return 1;
  mask_a.mask_view = mask_b.mask_view = 0;
  if (mask_a.MaskKey() != mask_b.MaskKey()) return 1;

  if (argc < 6) {
    std::printf(
        "usage: manager_test <survey reference> <cut reference> <chain reference> <depth folder> "
        "<View cbuffer> [--gbv] [--verbose] [--held] [--image <file>] [--hair <GBufferB>]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path cut_root = argv[2];
  bool gbv = false, timing = false, verbose = false;  // --timing: no debug layer; --verbose: print per-frame Report()
  bool lists_bench = false;                           // --lists-bench (with --draws): build 3's (5a), then exit
  std::string image_path, draws_path, hair_path;
  uint32_t break_soup = 0;
  bool held = false;  // --held: the game holds the groups and draws none of them; they are to be built all the same
  for (int i = 6; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--timing") timing = true;
    if (std::string(argv[i]) == "--verbose") verbose = true;
    if (std::string(argv[i]) == "--held") held = true;
    if (std::string(argv[i]) == "--lists-bench") lists_bench = timing = true;
    if (std::string(argv[i]) == "--hair" && i + 1 < argc) hair_path = argv[++i];
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image_path = argv[++i];
    if (std::string(argv[i]) == "--draws" && i + 1 < argc) draws_path = argv[++i];
    if (std::string(argv[i]) == "--break-soup" && i + 1 < argc) break_soup = std::strtoul(argv[++i], nullptr, 10);
  }
  // Exercise the three-step geometry read on the same tables as the ordinary path.
  ff7rt::gpu_crash::g_dred_on.store(gbv);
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
  if (held && !game.HoldAll(gpu)) {
    std::printf("fake game: a pass without groups to hold\n");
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
  settings.break_soup = break_soup;
  settings.check_image = !image_path.empty() || !hair_path.empty();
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
  // our GPU time for them a frame and our CPU time for them under the capture's lock (build 3's (5a): whether the
  // lists' count costs time; (5b): one batch a frame at the sun's draw, so it should not).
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
      std::printf(
          "%2u lists a frame: GPU %.3f ms a frame for the characters and props (%.1f sections taken, %.1f "
          "refit, %.1f built; %.2f batches at the sun's draw, %.2f lists processed in themselves; the scene %u "
          "instances), the closes' staging %.3f ms in the lists; under the lock %.3f ms for them, "
          "%.3f ms for the closes, %.3f ms at the sun's draw; allocations a frame (the test's whole process) "
          "%.1f\n",
          k, double(b.gpu_ns[M::kDraws] - a.gpu_ns[M::kDraws]) / 1e6 / n, double(b.draws - a.draws) / n,
          double(b.sections_refit - a.sections_refit) / n, double(b.sections_built - a.sections_built) / n,
          double(b.batches_sun - a.batches_sun) / n, double(b.draw_lists_in_place - a.draw_lists_in_place) / n,
          frames.scene_instances, frame_ms / n, double(b.cpu_ns[M::kCpuDraws] - a.cpu_ns[M::kCpuDraws]) / 1e6 / n,
          double(b.cpu_ns[M::kCpuClose] - a.cpu_ns[M::kCpuClose]) / 1e6 / n,
          double(b.cpu_ns[M::kCpuLight] - a.cpu_ns[M::kCpuLight]) / 1e6 / n, allocations_a_frame);
    }
    return 0;
  }
  const auto& elements = game.expected[static_cast<int>(PassKind::kCulling)].elements;

  // The groups' arrays, from the fake game's views.
  const auto view_bytes = [&](PassKind kind, uint32_t array, uint32_t element) {
    return ff7rt::test::GroupArray(game, kind, array, element);
  };
  std::map<uint32_t, GroupData> data;
  for (const auto& [e, x] : elements) {
    data[e] = ff7rt::test::LoadGroup(game, e, x.fingerprint);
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
    std::printf("references: group %u, %zu meshes, C++ cut and decode as the Python tools' (%d, %d meshes differ)\n", e,
                cut.size(), cut_wrong, decode_wrong);
  }

  // The frames (tests/fake_frames.hpp): the base pass's dispatch while frames.base. The characters and props are
  // drawn in every frame the manager wants them, except while the memory settles (frames.draws off): their sections
  // are kept (they are dropped only after 120 frames unseen). After each one: the manager's CPU time, its log
  // lines (but the window's summaries) and its BLAS builds.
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
      if (verbose && line.rfind("Capture:", 0) != 0 && line.rfind("Streaming", 0) != 0 &&
          line.rfind("GPU time", 0) != 0 && line.rfind("Characters and props kept:", 0) != 0 &&
          line.rfind("Masks this window", 0) != 0 && line.rfind("Guards", 0) != 0 &&
          line.rfind("The sun's pass this window", 0) != 0 && line.rfind("Stale decodes", 0) != 0)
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
  // Every BLAS in the room it takes, then 40 frames (every quarantine over), then on until no capture round is in
  // flight and no status word is in use or in its quarantine (at most 400 more).
  const auto settle = [&]() {
    for (int i = 0; i < 400 && manager.compactions_left() != 0; ++i) frames.Run();
    check(manager.compactions_left() == 0, "BLASes not compacted after 400 frames");
    for (int i = 0; i < 40; ++i) frames.Run();
    for (int i = 0; i < 400 && (manager.capture_rounds_in_flight() != 0 || manager.status_words_in_use() != 0); ++i)
      frames.Run();
  };
  const auto run_check = [&](const std::string& what) {
    const size_t before = frames.checks.size();
    manager.RequestCheck();
    run_until([&]() { return frames.checks.size() > before; }, 20, true, what + " check");
    return frames.checks.size() > before ? frames.checks.back() : ff7rt::capture::CheckResult{};
  };

  // The generation in use of a group against the references for its mips now (tests/group_reference.hpp).
  const auto verify = [&](const GroupData& d, const std::vector<CpuMesh>& cut, std::vector<uint64_t>* stored,
                          const std::string& phase) {
    ff7rt::test::VerifyGroup(gpu, manager, game, check, d, cut, stored, phase);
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
    for (int k = 0; k < ff7rt::capture::Manager::kTimingKinds; ++k)
      gpu_ms += (now.gpu_ns[k] - phase_start.gpu_ns[k]) / 1e6;
    std::printf(
        "%s: %d frames, the manager's calls %.3f ms a frame on average, %.3f ms at most; at most %u BLAS "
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
      if (f.masked() && manager.DrawMaskSlot(fake_draws.Record(f).MaskKey()) == ~0u) all_in = false;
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
    std::printf(
        "A: the check's GPU time: instances and TLAS %.3f ms (%u instances), depth sample and rays %.3f ms, "
        "characters and props %.3f ms\n",
        ms(M::kTlas), check_a.instances + check_a.draw_instances, ms(M::kCheck), ms(M::kDraws));
  }
  if (!fake_draws.draws.empty()) {
    // Two frames with no draws first: the last frames' counters are still on their way back.
    frames.draws = false;
    for (int i = 0; i < 2; ++i) frames.Run();
    const auto background = run_check("A without characters and props");
    frames.draws = true;
    const ff7rt::capture::Manager::Stats st = manager.stats();
    // Every draw in a check's frame, a character's sections one instance (build 3 (5d)).
    const uint32_t check_draws = fake_draws.BatchInstances(true);
    check(check_a.draw_instances == check_draws, "A: " + std::to_string(check_a.draw_instances) +
                                                     " character and prop instances in the check, not " +
                                                     std::to_string(check_draws));
    // Session 11 (2026-11-08) read 256-byte rounded counter ranges and summed the stale words past them.
    check(st.draw_counters_read == st.draw_geometry, "A: counters of " + std::to_string(st.draw_counters_read) +
                                                         " sections read back, not " +
                                                         std::to_string(st.draw_geometry));
    check(st.draw_inactive == 0 && st.draw_bones_out == 0 && st.draws_no_room == 0,
          "A: draws with inactive triangles " + std::to_string(st.draw_inactive) + ", bone rows out of range " +
              std::to_string(st.draw_bones_out) + ", no room " + std::to_string(st.draws_no_room));
    // Without them the check had 34,108 samples within 1%, 70,178 farther (the characters and props among them).
    // With them (2026-11-08) 42,639 within: Cloud and the townspeople white in the agreement image; 43 nearer (0.03%),
    // single samples on their silhouettes where the game's alpha-tested hair and cloth leave holes in its depth.
    const uint32_t hair = HairNeighbours(check_a, argv[4], hair_path, frames.width, frames.height, check);
    check(!background.draw_instances && background.samples == check_a.samples, "A: no environment-only baseline");
    check(check_a.within >= std::max(34108u, background.within) + 8000 &&
              (check_a.nearer - hair) * 2000 <= check_a.samples,
          "A: with the characters and props, " + std::to_string(check_a.within) + " samples within 1% and " +
              std::to_string(check_a.nearer) + " nearer");
    std::printf(
        "A: with %u character and prop instances the check has %u samples within 1%% (%u without), "
        "%u farther, %u nearer\n",
        check_a.draw_instances, check_a.within, background.within, check_a.farther, check_a.nearer);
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
    std::printf(
        "A: against the sun's scene (%u instances) the check has %u samples within 1%%, %u farther, %u nearer: "
        "%s\n",
        sun_check.instances + sun_check.draw_instances, sun_check.within, sun_check.farther, sun_check.nearer,
        sun_check.within == check_a.within && sun_check.nearer == check_a.nearer ? "as against its own"
                                                                                 : "NOT as against its own");
  }
  // The environment is in a scene only while the game draws it. In a Queen's Blood match (2026-12-08) the game drew no
  // environment for minutes while its lighting went on; the scenes kept the old one, placed with a $Globals address
  // the game had long reused, so in some frames it stood in front of the camera. With no base pass the scenes hold it
  // for a few presents more (a frame's base pass list may be submitted late), then only the characters and props; the
  // first base pass brings it back.
  {
    uint32_t environment = 0;
    frames.at_sun_draw = [&](ID3D12GraphicsCommandList*, const ff7rt::capture::Manager::SceneView& s) {
      environment = s.environment_instances;
    };
    const ff7rt::capture::Manager::Stats before = manager.stats();
    frames.sun_scene = true;
    for (int i = 0; i < 3; ++i) frames.Run();  // (past the check's frames, whose scenes hold the non-casters too)
    const uint32_t drawn = environment, drawn_all = frames.scene_instances;
    frames.base = false;
    frames.Run();
    const uint32_t next = environment;
    int left = 0;
    for (int i = 2; i <= 16 && left == 0; ++i) {
      frames.Run();
      if (environment == 0) left = i;
    }
    for (int i = 0; i < 4; ++i) frames.Run();
    const uint32_t undrawn = environment, undrawn_all = frames.scene_instances;
    frames.base = true;
    frames.Run();
    const uint32_t back = environment, back_all = frames.scene_instances;
    frames.sun_scene = false;
    frames.at_sun_draw = nullptr;
    const ff7rt::capture::Manager::Stats after = manager.stats();
    check(drawn == check_a.instances && next == drawn,
          "A: the scene has " + std::to_string(drawn) + " environment instances, the check " +
              std::to_string(check_a.instances) + "; " + std::to_string(next) + " a frame after the last base pass");
    check(left != 0 && undrawn == 0 && undrawn_all == drawn_all - drawn,
          "A: with no base pass the scenes keep " + std::to_string(undrawn) + " environment instances and " +
              std::to_string(undrawn_all) + " in all (with it " + std::to_string(drawn_all) + ")");
    check(back == drawn && back_all == drawn_all, "A: with the base pass back the scene has " + std::to_string(back) +
                                                      " environment instances, not " + std::to_string(drawn));
    check(after.scene_environment_undrawn > before.scene_environment_undrawn &&
              after.scene_origin_unread == before.scene_origin_unread &&
              after.scene_no_globals == before.scene_no_globals,
          "A: scenes without the environment were not counted as such");
    std::printf(
        "A: with no base pass the environment (%u instances) left the scenes %d frames after the last one, the "
        "characters and props staying (%u); back with the first base pass\n",
        drawn, left, undrawn_all);
  }
  // A frame the game records in one list (2026-12-08). A pass of fewer than 64 draws goes into the list it is recorded
  // in, and with no parallel pass after it the frame's characters, props and lighting are one list: all of a Queen's
  // Blood match's, where the scene at the sun's draw had none of them (they were processed at the close, after it), the
  // board was missing from it and the frame was judged unfit, flickering with the frames whose passes went parallel.
  // The scene's light draw now takes the list's own draws so far, staged there through the heap bound there: the same
  // scene as with the lighting in a list of its own, to the check's last sample.
  if (!fake_draws.draws.empty()) {
    using Stats = ff7rt::capture::Manager::Stats;
    frames.sun_scene = true;
    for (int i = 0; i < 3; ++i) frames.Run();
    const uint32_t apart = frames.scene_instances;
    // A worker boundary through a skinned mesh must not turn the sections after it into separate instances.
    // Use the same view and draws, all workers submitted before lighting.
    const uint32_t saved_lists = frames.draw_lists;
    const Stats whole = manager.stats();
    for (uint32_t lists : {1u, 8u, 17u, 1u}) {
      frames.draw_lists = lists;
      frames.Run();
      check(frames.scene_instances == apart, "A in " + std::to_string(lists) +
                                                 " lists: " + std::to_string(frames.scene_instances) +
                                                 " instances, expected " + std::to_string(apart));
    }
    check(manager.stats().sections_waiting == whole.sections_waiting, "A: changing worker lists delayed builds");
    frames.draw_lists = saved_lists;
    // A cut to a new foreground character and new props together. The largest Kalm caster exceeds
    // this test's triangle limit, so it needs the first build. The props still have to land next.
    std::unordered_map<uint64_t, uint32_t> costs;
    for (const auto& f : fake_draws.draws)
      if (f.casts && f.skinned()) costs[f.primitive_id] += f.triangles();
    if (!costs.empty()) {
      const auto largest =
          *std::max_element(costs.begin(), costs.end(), [](auto a, auto b) { return a.second < b.second; });
      // An interior frame may have props but none in an active cascade. Cast one
      // in this synthetic cut only, so the test still submits work alongside the new character.
      const auto prop =
          std::find_if(fake_draws.draws.begin(), fake_draws.draws.end(), [](const auto& f) { return !f.skinned(); });
      const bool add_prop =
          prop != fake_draws.draws.end() && std::none_of(fake_draws.draws.begin(), fake_draws.draws.end(),
                                                         [](const auto& f) { return !f.skinned() && f.casts; });
      if (add_prop) prop->casts = true;
      const auto cut = [&]() {
        for (auto& f : fake_draws.draws)
          if (f.casts && (!f.skinned() || f.primitive_id == largest.first)) f.section_id ^= 0x732d99b56c287a39ull;
      };
      cut();
      const Stats old = manager.stats();
      frames.Run();
      const Stats first = manager.stats();
      frames.Run();
      const Stats second = manager.stats();
      cut();
      if (add_prop) prop->casts = false;
      frames.Run();
      std::printf(
          "Cut to %u triangles with a %u budget: first frame %llu character builds, %llu sections waiting, next %llu "
          "waiting.\n",
          largest.second, settings.blas_triangles_per_frame,
          static_cast<unsigned long long>(first.characters_built - old.characters_built),
          static_cast<unsigned long long>(first.sections_waiting - old.sections_waiting),
          static_cast<unsigned long long>(second.sections_waiting - first.sections_waiting));
      check(largest.second > settings.blas_triangles_per_frame && first.characters_built > old.characters_built &&
                first.sections_waiting > old.sections_waiting && second.sections_waiting == first.sections_waiting &&
                second.characters_built == first.characters_built,
            "A: cut delayed the foreground character or starved props");
    }
    const Stats before = manager.stats();
    frames.one_list = true;
    for (int i = 0; i < 4; ++i) frames.Run();
    const uint32_t one = frames.scene_instances;
    const Stats after = manager.stats();
    const ff7rt::capture::CheckResult one_check = run_check("A in one list");
    const Stats checked = manager.stats();
    check(one == apart, "A in one list: the scene has " + std::to_string(one) + " instances, with the lighting in a " +
                            "list of its own " + std::to_string(apart));
    check(after.draw_lists_at_light == before.draw_lists_at_light + 4 && after.batches_sun == before.batches_sun + 4 &&
              after.late_draw_lists == before.late_draw_lists &&
              after.draw_lists_in_place == before.draw_lists_in_place &&
              after.draws_other_heap == before.draws_other_heap,
          "A in one list: of 4 frames " + std::to_string(after.draw_lists_at_light - before.draw_lists_at_light) +
              " had their draws staged at the sun's draw, " +
              std::to_string(after.late_draw_lists - before.late_draw_lists) + " lists were late, " +
              std::to_string(after.draw_lists_in_place - before.draw_lists_in_place) + " processed in themselves");
    check(checked.checks_sun_scene == after.checks_sun_scene + 1 && checked.checks_own_scene == after.checks_own_scene,
          "A in one list: the check did not trace the sun's scene");
    check(one_check.samples == check_a.samples && one_check.within == check_a.within &&
              one_check.farther == check_a.farther && one_check.nearer == check_a.nearer &&
              one_check.instances == check_a.instances && one_check.draw_instances == check_a.draw_instances &&
              one_check.image == check_a.image,
          "A in one list: the check differs from the one with lists apart (" + std::to_string(one_check.within) +
              " within 1%, " + std::to_string(one_check.nearer) + " nearer, " +
              std::to_string(one_check.draw_instances) + " character and prop instances)");
    std::printf(
        "A in one list (draws, then the sun's draw): the scene %u instances (lists apart %u); the check %u within 1%%, "
        "%u nearer, %u character and prop instances: %s\n",
        one, apart, one_check.within, one_check.nearer, one_check.draw_instances,
        one_check.within == check_a.within && one_check.image == check_a.image ? "as with lists apart"
                                                                               : "NOT as with lists apart");
    // Draws whose descriptors are in another heap than the one bound at the sun's draw are not staged there (no heap
    // of the game's is changed mid-list): they wait for the close as before, late for that scene, and are counted.
    const int second = fake_draws.AddHeap(gpu, &error);
    check(second == 1, "no second heap for the draws: " + error);
    if (second == 1) {
      frames.other_heap_every = 2;
      for (int i = 0; i < 3; ++i) frames.Run();
      const Stats other = manager.stats();
      const uint32_t part = frames.scene_instances;
      frames.other_heap_every = 0;
      for (int i = 0; i < 3; ++i) frames.Run();
      check(other.draws_other_heap > checked.draws_other_heap && other.late_draw_lists > checked.late_draw_lists &&
                part < one && part > check_a.instances && frames.scene_instances == one,
            "A in one list, every second draw of another heap: " +
                std::to_string(other.draws_other_heap - checked.draws_other_heap) + " draws left for the close, " +
                std::to_string(other.late_draw_lists - checked.late_draw_lists) + " late lists, the scene " +
                std::to_string(part) + " instances, then " + std::to_string(frames.scene_instances));
      std::printf(
          "A in one list, every second draw of another heap: %llu draws left for the close in 3 frames, the "
          "scene %u instances; then %u again\n",
          static_cast<unsigned long long>(other.draws_other_heap - checked.draws_other_heap), part,
          frames.scene_instances);
    }
    frames.one_list = false;
    frames.sun_scene = false;
    // (The halves of characters those frames split are dropped as unseen before the tests below count sections.)
    for (int i = 0; i < 130; ++i) frames.Run();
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
    check(off.draw_instances == check_a.draw_instances, "A with ours off: " + std::to_string(off.draw_instances) +
                                                            " character and prop instances in the check, not " +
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
    std::printf(
        "A with ours off for 150 frames: the check has %u character and prop instances (with ours on %u), "
        "within 1%% %u; back on, the first scene %u instances\n",
        off.draw_instances, check_a.draw_instances, off.within, frames.scene_instances);
    // Frame generation's presents (two a frame): sections are built again as often per frame as with one (build 3:
    // the rebuild period counts the frames a section is taken in, not presents; session 15 had twice the builds).
    // After a build the use counter starts at zero and counts subsequent refits.
    // Compare two complete cycles. A 128-frame window can miss a whole character's
    // batch at its edge when there are only a few moving subjects in the view.
    const uint32_t window = 2 * (settings.character_rebuild_frames + 1);
    const auto builds_over = [&](bool generated) {
      const uint64_t start = manager.stats().sections_built;
      for (uint32_t i = 0; i < window; ++i) {
        if (generated) manager.AtPresent();  // a generated frame's present: no game frame
        frames.Run();
      }
      return manager.stats().sections_built - start;
    };
    builds_over(false);  // first a period on the steady cycle (a section's first rebuild is spread over two periods)
    const uint64_t one = builds_over(false), two = builds_over(true);
    std::printf("A: sections built in %u frames, %llu with one present a frame, %llu with two\n", window,
                static_cast<unsigned long long>(one), static_cast<unsigned long long>(two));
    check(one != 0 && two * 8 <= one * 9 && one * 8 <= two * 9,
          "A: frame generation's presents change how often sections are built again");
  }
  verify(g12, cut_a, &stored_a[g12.element], "A");
  verify(g13, cut_a13, &stored_a[g13.element], "A");
  settle();  // (the BLASes' addresses are compared from here on, and what they take)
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
  // Settle (every quarantine over, and no capture round in flight: a group whose rounds claim nothing gets a few in
  // quick succession, one in each list, then waits), then what is in use.
  frames.draws = false;
  settle();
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
      if (empty) bad += blas_b[p] != 0;
      else if (prefab_changed(g12, p, changed_b)) bad += blas_b[p] == 0 || blas_b[p] == blas_a[p];
      else bad += blas_b[p] != blas_a[p];
    }
    check(bad == 0 && blas_b.size() == g12.prefabs.size(),
          "B: " + std::to_string(bad) + " prefabs rebuilt or kept wrongly");
  }
  check(after_b.rebuilds_done - before_b.rebuilds_done == 1 &&
            after_b.prefabs_rebuilt - before_b.prefabs_rebuilt == prefabs_b &&
            after_b.prefabs_reused - before_b.prefabs_reused == kept_b,
        "B: " + std::to_string(after_b.rebuilds_done - before_b.rebuilds_done) + " rebuilds, " +
            std::to_string(after_b.prefabs_rebuilt - before_b.prefabs_rebuilt) + " prefabs rebuilt and " +
            std::to_string(after_b.prefabs_reused - before_b.prefabs_reused) + " kept");
  check(serial(g13) == serial_a13 && blas_of(g13) == blas_a13, "B: group 13 was rebuilt");
  std::printf("B: rebuilt in %d frames, %llu prefabs rebuilt, %llu kept; meshes finer %llu, coarser %llu\n",
              frames.frame - start_b,
              static_cast<unsigned long long>(after_b.prefabs_rebuilt - before_b.prefabs_rebuilt),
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
      if (prefab_triangles(g12, p, cut_a) == 0) bad += blas_c[p] != 0;
      else if (prefab_changed(g12, p, changed_b)) bad += blas_c[p] == 0 || blas_c[p] == blas_b[p];
      else bad += blas_c[p] != blas_a[p];
    }
    check(bad == 0, "C: " + std::to_string(bad) + " prefabs rebuilt or kept wrongly");
  }
  const ff7rt::capture::CheckResult check_c = run_check("C");
  check(check_c.samples == check_a.samples && check_c.within == check_a.within && check_c.farther == check_a.farther &&
            check_c.nearer == check_a.nearer && check_c.game_hit_ours_missed == check_a.game_hit_ours_missed &&
            check_c.sky_both == check_a.sky_both && check_c.sky_ours_hit == check_a.sky_ours_hit &&
            memcmp(check_c.bins, check_a.bins, sizeof(check_a.bins)) == 0,
        "C: the check differs from A's");
  std::printf(
      "C: rebuilt %d frames after B's rebuild began; the check as in A (within 1%% %u of %u samples, "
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
    // them. The survey that copied A should prevent a needless second rebuild.
    const uint32_t before = serial(g12);
    const ff7rt::capture::Manager::Stats s0 = manager.stats();
    set_mips(g12, mips_b);
    run_until([&]() { return building(g12) != 0; }, 100, true, "D: the rebuild to B beginning");
    set_mips(g12, original_mips_first);
    run_until([&]() { return serial(g12) != before; }, 200, true, "D: the rebuild with A's mips");
    const uint32_t rebuilt = serial(g12);
    settle();
    check(serial(g12) == rebuilt && building(g12) == 0 && manager.stats().rebuilds == s0.rebuilds + 1,
          "D: another rebuild after the copy took the current mips");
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
  settle();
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
  std::printf(
      "D: %llu rebuilds started, %llu done, %llu found nothing to rebuild; memory and status words in use "
      "as after A\n",
      static_cast<unsigned long long>(end.rebuilds), static_cast<unsigned long long>(end.rebuilds_done),
      static_cast<unsigned long long>(end.rebuilds_unchanged));
  check(end.meshes_unexpected == 0 && end.no_room == 0 && end.no_status == 0 && end.stale == 0,
        "unexpected triangle counts " + std::to_string(end.meshes_unexpected) + ", no room " +
            std::to_string(end.no_room) + ", no status word " + std::to_string(end.no_status) + ", stale records " +
            std::to_string(end.stale));
  print_cpu("D");

  // E. Both groups' mips change while the base pass is not drawn: the first rebuild waits for it, and does not hold
  // up the second.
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
    check(second - began < static_cast<int>(settings.stuck_frames),
          "E: the second rebuild waited " + std::to_string(second - began) + " frames for the first, out of view");
    check(serial(g12) == before12 && serial(g13) == before13 && all_ready(),
          "E: a generation changed while the base pass was not drawn");
    check(wanted <= 10, "E: the base pass's surveys wanted in " + std::to_string(wanted) +
                            " of 20 frames with only requests waiting longer than stuck_frames");
    // Memory runs short: what waits out of view gives its own back, and nothing out of view begins.
    const auto parted = manager.stats().rebuilds_parted, begun = manager.stats().rebuilds;
    check(building(g12) != 0 && building(g13) != 0, "E: a rebuild out of view given up with memory to spare");
    manager.SetKeep(18000, 100);
    for (int i = 0; i < 40; ++i) frames.Run();
    check(manager.stats().rebuilds_parted == parted + 2 && manager.stats().rebuilds == begun && building(g12) == 0 &&
              building(g13) == 0,
          "E: with memory short a rebuild out of view was kept or begun");
    manager.SetKeep(18000, 12);
    frames.base = true;
    const int back = frames.frame;
    run_until([&]() { return serial(g12) != before12 && serial(g13) != before13; }, 200, true,
              "E: both rebuilds finishing once the base pass is drawn again");
    std::printf(
        "E: the second rebuild began %d frames after the first, which waited out of view (stuck after %u frames); "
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
  settle();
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

  // F. Finer at once, coarser late.
  {
    const uint32_t hold = 60;
    manager.SetCoarsenFrames(hold);
    const uint32_t before = serial(g12);
    const ff7rt::capture::Manager::Stats s0 = manager.stats();
    set_mips(g12, mips_b);
    run_until([&]() { return manager.stats().rebuilds_held > s0.rebuilds_held; }, 200, true, "F: the coarser cut left");
    check(serial(g12) == before && building(g12) == 0, "F: a generation built or begun from mips only coarser");
    set_mips(g12, original_mips_first);
    run_until([&]() { return manager.stats().same_revisited > s0.same_revisited; }, 200, true,
              "F: the mips back, nothing to rebuild");
    for (uint32_t i = 0; i < hold + 40; ++i) frames.Run();  // and nothing is taken later
    const ff7rt::capture::Manager::Stats s1 = manager.stats();
    check(serial(g12) == before && building(g12) == 0 && s1.rebuilds_done == s0.rebuilds_done &&
              s1.rebuilds == s0.rebuilds + 1 && s1.coarsenings == s0.coarsenings && all_ready(),
          "F: a rebuild was done though the mips came back (" + std::to_string(s1.rebuilds_done - s0.rebuilds_done) +
              " done, " + std::to_string(s1.coarsenings - s0.coarsenings) + " coarser cuts taken)");
    // The active geometry is A. The last actual table copy still holds B.
    ff7rt::test::VerifyGroup(gpu, manager, game, check, g12, cut_a, &stored, "F (left)", &mips_b);
    check(stored == stored_a[g12.element], "F: group 12's triangles are not stored as in A while its cut was left");

    // Left at B's mips: taken once it has stood `hold` frames.
    set_mips(g12, mips_b);
    run_until([&]() { return manager.stats().coarser_revisited > s1.coarser_revisited; }, 200, true,
              "F: the coarser cut left again");
    check(manager.stats().rebuilds == s1.rebuilds, "F: repeated coarser mips ran another GPU rebuild");
    const int left = frames.frame;
    run_until([&]() { return serial(g12) != before; }, 400, true, "F: the coarser cut taken");
    const int taken = frames.frame;
    const ff7rt::capture::Manager::Stats s2 = manager.stats();
    check(taken - left >= static_cast<int>(hold), "F: the coarser cut taken " + std::to_string(taken - left) +
                                                      " frames after it was left, before " + std::to_string(hold));
    check(s2.coarsenings - s1.coarsenings == 1 && s2.rebuilds_done - s1.rebuilds_done == 1,
          "F: " + std::to_string(s2.coarsenings - s1.coarsenings) + " coarser cuts taken in " +
              std::to_string(s2.rebuilds_done - s1.rebuilds_done) + " rebuilds");
    verify(g12, cut_b, &stored, "F (taken)");

    // Finer: as soon as rebuild_frames allows, never left.
    const uint32_t coarse = serial(g12);
    set_mips(g12, original_mips_first);
    const int finer_from = frames.frame;
    run_until([&]() { return serial(g12) != coarse; }, 200, true, "F: the finer cut");
    const ff7rt::capture::Manager::Stats s3 = manager.stats();
    check(s3.rebuilds_held == s2.rebuilds_held &&
              frames.frame - finer_from <= static_cast<int>(settings.rebuild_frames) + 40,
          "F: the finer cut " + std::to_string(frames.frame - finer_from) + " frames after the mips, " +
              std::to_string(s3.rebuilds_held - s2.rebuilds_held) + " cuts left meanwhile");
    verify(g12, cut_a, &stored, "F (finer)");
    check(stored == stored_a[g12.element], "F: group 12's triangles are not stored as in A");
    std::printf(
        "F: a coarser cut left %llu times; taken %d frames after it was left (coarsen_frames %u), the finer "
        "one %d frames after its mips\n",
        static_cast<unsigned long long>(s3.rebuilds_held - s0.rebuilds_held), taken - left, hold,
        frames.frame - finer_from);

    // Memory short (every buffer under keep_free_percent free): a coarser cut is taken without the wait, by the
    // rebuild after the one that left it.
    manager.SetCoarsenFrames(100000);
    manager.SetKeep(18000, 100);
    const uint32_t fine = serial(g12);
    set_mips(g12, mips_b);
    const int short_from = frames.frame;
    run_until([&]() { return serial(g12) != fine; }, 200, true, "F: the coarser cut with memory short");
    const ff7rt::capture::Manager::Stats s4 = manager.stats();
    check(s4.coarsenings - s3.coarsenings == 1 &&
              frames.frame - short_from <= 2 * static_cast<int>(settings.rebuild_frames) + 40,
          "F: with memory short " + std::to_string(s4.coarsenings - s3.coarsenings) + " coarser cuts taken, " +
              std::to_string(frames.frame - short_from) + " frames after the mips");
    std::printf("F: with memory short the coarser cut taken %d frames after its mips\n", frames.frame - short_from);
    verify(g12, cut_b, &stored, "F (memory short)");
    manager.SetKeep(18000, 12);
    const uint32_t short_serial = serial(g12);
    set_mips(g12, original_mips_first);
    run_until([&]() { return serial(g12) != short_serial; }, 200, true, "F: back to A's mips");
    verify(g12, cut_a, &stored, "F (back)");
    check(stored == stored_a[g12.element], "F: group 12's triangles are not stored as in A at the end");
    manager.SetCoarsenFrames(0);
    frames.draws = false;
    settle();
    frames.draws = true;
    uint64_t in_use_f[5];
    manager.InUse(in_use_f);
    for (int b = 0; b < 5; ++b)
      check(in_use_f[b] == in_use_a[b], std::string("F: ") + buffers[b] + " in use " + std::to_string(in_use_f[b]) +
                                            ", after A " + std::to_string(in_use_a[b]));
    check(manager.status_words_in_use() == 0,
          "F: " + std::to_string(manager.status_words_in_use()) + " status words in use");
    const ff7rt::capture::Manager::Stats end_f = manager.stats();
    check(end_f.meshes_unexpected == 0 && end_f.no_room == 0 && end_f.no_status == 0 && end_f.stale == 0,
          "F: unexpected triangle counts, no room, no status word or stale records");
    print_cpu("F");
  }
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
          rows[12 + k] =
              view[304 + k] - view[312 + k] - (centre[0] * rows[k] + centre[1] * rows[4 + k] + centre[2] * rows[8 + k]);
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
    std::printf(
        "a character grown 50 times (event %u): ours nearer on %u and hitting the sky on %u of %u samples "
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
      std::printf(
          "a control point of group 12 given a quaternion of length 10: placed nowhere and counted in %llu "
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
    check(start.stale_decodes == 0 && start.decodes_unchecked == 0 && start.sized_past_meshlet == 0,
          "(7c): Kalm's decodes: " + std::to_string(start.stale_decodes) + " dropped as stale, " +
              std::to_string(start.decodes_unchecked) + " taken without their counters, " +
              std::to_string(start.sized_past_meshlet) + " entries sized past one meshlet");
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
    settle();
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
    std::printf(
        "%s: a vertex of B's cut of group 12 moved 1 km: %llu rebuilds dropped as stale (%llu triangles), the "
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
          "Primitive buffers moving every frame: in 30 frames characters built " + std::to_string(built) + ", refit " +
              std::to_string(refit) + ", dropped " +
              std::to_string(after.characters_dropped - before.characters_dropped) + ", sections dropped " +
              std::to_string(after.sections_dropped - before.sections_dropped) + "; the check " +
              (same ? "as before" : "changed"));
    std::printf(
        "Primitive buffers moving every frame (as the game's): in 30 frames characters built %llu and refit "
        "%llu, dropped %llu, sections dropped %llu; the check %s (within 1%% %u of %u samples, %u character "
        "and prop instances)\n",
        static_cast<unsigned long long>(built), static_cast<unsigned long long>(refit),
        static_cast<unsigned long long>(after.characters_dropped - before.characters_dropped),
        static_cast<unsigned long long>(after.sections_dropped - before.sections_dropped),
        same ? "as before" : "CHANGED", moving.within, moving.samples, moving.draw_instances);
  }

  // Chapter 12: the base pass disappears while the game replaces the mips of a pending cut, those of a third of the
  // meshes by coarser ones. On its return
  // A must remain in use until D is ready. Check the long wait and a shorter delay after Size.
  frames.draws = false;
  // The last animated batch has finished. Its build scratch must be available to the very next view, even
  // while the actual geometry is kept. Holding 32 frames of scratch lost whole batches in the Chapter 12 cabin.
  gpu.WaitIdle();
  manager.AtPresent();
  uint64_t drained[5];
  manager.InUse(drained);
  check(drained[4] == 0, "scratch still in use after the refits finished: " + std::to_string(drained[4]));
  // Let unused character geometry expire before measuring the environment's allocations.
  for (int i = 0; i < 196; ++i) frames.Run();
  // Return before Size, after Size with time for CPU readback, then immediately after Size.
  for (const int wait : {196, 15, 0}) {
    const bool sized = wait != 196;
    settle();
    uint64_t initial[5], final[5];
    manager.InUse(initial);
    const auto start = manager.stats();
    const uint32_t prior = serial(g12);
    frames.base = false;
    set_mips(g12, mips_b);
    run_until([&]() { return manager.stats().cuts_done > start.cuts_done; }, 200, true, "return: B cut");
    if (sized) {
      frames.base = true;
      run_until([&]() { return manager.stats().sizes_done > start.sizes_done; }, 40, true, "return: B sized");
      frames.base = false;
    }
    set_mips(g12, mips_d);
    const auto cut_d = CpuCut(g12);
    // Resume the base pass before the CPU sees the changed culling table in the immediate case.
    if (wait == 0) std::printf("Immediate residency change after Size, before Decode\n");
    for (int i = 0; i < wait; ++i) frames.Run();
    check(serial(g12) == prior && manager.stats().sizes_done == start.sizes_done + sized, "return: A left early");
    frames.base = true;
    run_until([&]() { return serial(g12) != prior; }, 200, true, "return: D ready");
    verify(g12, cut_d, &stored, "return: straight to D");
    settle();
    check(manager.stats().decodes_done == start.decodes_done + 1, "return: decoded the obsolete cut");
    check(manager.stats().generations_lost == start.generations_lost + 1 &&
              manager.stats().tables_moved == start.tables_moved,
          "return: " + std::to_string(manager.stats().generations_lost - start.generations_lost) +
              " cuts given up for lost mips, not the obsolete one alone");
    rebuild_to(original_mips_first, "return: A");
    settle();
    manager.InUse(final);
    for (int i = 0; i < 5; ++i)
      check(initial[i] == final[i], std::string("return: ") + buffers[i] + " from " + std::to_string(initial[i]) +
                                        " to " + std::to_string(final[i]));
    check(manager.status_words_in_use() == 0, "return: status words held");
  }

  // Mips that only become finer between a cut's Size and its Decode: the cut takes nothing that is gone, so it is
  // decoded and used, and the finer one follows. (Until 2026-12-24 each such change threw the rebuild away, and in a
  // town the mips of a group in view change several times a second.)
  {
    settle();
    rebuild_to(mips_b, "finer: B");
    settle();
    const auto start = manager.stats();
    const uint32_t prior = serial(g12);
    std::vector<uint32_t> half = original_mips_first;  // every other mesh that B has coarser, still so
    bool coarser = false;
    for (size_t m = 0; m < half.size(); ++m)
      if (half[m] != mips_b[m] && (coarser = !coarser)) half[m] = mips_b[m];
    set_mips(g12, half);
    const auto cut_half = CpuCut(g12);
    run_until([&]() { return manager.stats().sizes_done > start.sizes_done; }, 200, true, "finer: a cut sized");
    frames.base = false;  // its decode kept waiting
    set_mips(g12, original_mips_first);
    for (int i = 0; i < 8; ++i) frames.Run();
    check(serial(g12) == prior && manager.stats().tables_moved == start.tables_moved + 1,
          "finer: the change was not noticed");
    frames.base = true;
    run_until([&]() { return serial(g12) != prior; }, 200, true, "finer: the cut in use");
    const uint32_t half_way = serial(g12);
    check(manager.stats().generations_lost == start.generations_lost &&
              manager.stats().decodes_done == start.decodes_done + 1,
          "finer: the cut was given up though none of its mips were lost");
    ff7rt::test::VerifyGroup(gpu, manager, game, check, g12, cut_half, &stored, "finer: half way", &half);
    run_until([&]() { return serial(g12) != half_way; }, 200, true, "finer: the finest cut in use");
    verify(g12, cut_a, &stored, "finer: A");
    settle();
    check(manager.stats().decodes_done == start.decodes_done + 2 &&
              manager.stats().generations_lost == start.generations_lost,
          "finer: more than the two cuts decoded, or one given up");
  }

  // A second list records B's Size but waits while the first finishes it and two more cuts take its place.
  // Even after the 32-present quarantine, submitting the duplicate must leave the whole work buffer unchanged.
  {
    frames.draws = false;
    settle();
    uint64_t initial[5], final[5];
    manager.InUse(initial);
    const auto start = manager.stats();
    const uint32_t prior = serial(g12);
    set_mips(g12, mips_b);
    run_until([&]() { return manager.stats().cuts_done > start.cuts_done; }, 200, true, "late Size: cut B");
    ID3D12CommandAllocator* allocator = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    gpu.NewList(&allocator, &list);
    list->SetDescriptorHeaps(1, &game.heap);
    ff7rt::capture::ListWork work;
    manager.AtBaseDispatch(&work, game.bindings[static_cast<int>(PassKind::kBase)], game.heap, {});
    manager.AtClose(list, &work);
    list->Close();
    check(!work.records.empty() && manager.stats().sizes_done == start.sizes_done, "late Size: missed B's request");
    run_until([&]() { return serial(g12) != prior; }, 200, true, "late Size: B");
    settle();
    rebuild_to(mips_d, "late Size: D");
    settle();
    rebuild_to(original_mips_first, "late Size: A");
    // A recorded list is still the game's to submit past the old 600-present timeout.
    for (int i = 0; i < 601; ++i) manager.AtPresent();
    check(manager.stats().late_slots > start.late_slots, "late Size: the delayed list went unreported");
    const auto read_work = [&]() { return gpu.Read(manager.work_buffer(), manager.work_buffer()->GetDesc().Width); };
    const auto before = read_work();
    const auto processed = manager.stats().processed;
    ff7rt::capture::Submission pending;
    manager.AtExecute(gpu.queue(), &work, &pending);
    manager.AtPresent();
    gpu.Read(manager.work_buffer(), 4);
    manager.AtPresent();
    check(manager.stats().processed == processed, "pre-submit present retired work");
    ID3D12CommandList* lists[] = {list};
    gpu.queue()->ExecuteCommandLists(1, lists);
    manager.FinishExecute(gpu.queue(), &pending);
    const auto after = read_work();
    size_t changed = 0;
    for (size_t i = 0; i < before.size(); ++i) changed += before[i] != after[i];
    check(changed == 0, "late Size: B wrote " + std::to_string(changed) + " bytes after its replacement");
    frames.Present();
    manager.AtPresent();
    check(manager.stats().processed > processed, "late Size: the recorded survey never came back");
    list->Release();
    allocator->Release();
    settle();
    verify(g12, cut_a, &stored, "late Size");
    manager.InUse(final);
    check(final[1] == initial[1] && manager.status_words_in_use() == 0, "late Size: work storage did not settle");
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
