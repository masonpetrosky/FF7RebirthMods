// Offline test of a group no base pass draws, decoded at a shadow mesh pass (docs/plan.md, "The environment's casters
// out of view"): Kalm's group 77104 (fingerprint 68c782537974d84c, 8 prefabs, 16 meshes), culled by the main view's
// chain 3759/3792/3814 (`captures/chain_masked_f8775`) and drawn only by the deforming shadow mesh pass 9787 (12,288
// of its meshlets), made a fake game with no base pass by tools/export_survey_reference.py.
// shadow_group_test <survey reference> <depth folder> <View cbuffer> [--gbv] [--outside <survey reference>]
//   A. The shadow pass with its texture coordinates: the group is built (within 300 frames) with every copy bit for
//      bit, every mesh cut as the CPU cuts it, every triangle and UV as the CPU decodes the shadow pass's arrays, each
//      prefab its BLAS, its origin the main view's culling pass's though the shadow pass's own origins are all zero
//      (never a shadow view's: session 32 met two groups at 0 0 0); the log counts no UV-less group.
//   B. A fresh capture, the shadow pass without its texture coordinates (as the opaque variant): no decode before
//      StuckFrames (40 here) have passed, then the group is built UV-less (positions as the CPU decodes them, every UV
//      zero; the log counts one UV-less group in use); then, the coordinates given again, it is built again (a
//      rebuild the log counts) with every UV the game's, and none is UV-less. While it waits, the log's line of groups
//      waiting longer than StuckFrames names it with how long ago each pass last found it: the base pass never, the
//      shadow mesh pass lately (session 34's line said only "found by ... 1 1 1 1, last found 0 frames ago" for a
//      rebuild that waited at the culling pass while the shadow mesh passes alone found its group).
//   C. With --outside: the same chain and the shadow pass 8498, whose batch draws 8 groups none of them in the chain
//      (`captures/survey_reference_f8775_shadow_outside`), the surveys of every dispatch every 60 frames: over 120
//      frames the capture knows the chain's 3 groups alone (a shadow pass makes no group: session 32's log named
//      such groups waiting for copies they could never get), and though the chain's groups wait for a pass that
//      draws them, the shadow pass is surveyed only in the first frame and at its periodic surveys (it draws none of
//      them: sessions 32 and 33 surveyed it for any waiting request).
// Groups no base pass draws go to the shadow pass only once their request has waited 30 frames
// (kShadowAfterFrames): A builds after that.
// (The depth folder and View serve the frames only: no check runs.)
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu/gpu_crash.hpp"
#include "group_reference.hpp"

namespace {

using ff7rt::PassKind;

// The capture of one phase: its manager and frames over the fake game, the log's UV-less count and rebuilds for UVs.
struct Phase {
  ff7rt::capture::Manager manager;
  std::unique_ptr<ff7rt::test::FakeFrames> frames;
  int uv_less = -1;                      // the last Capture line's "UV-less in use"
  uint64_t uv_rebuilds = 0;              // summed over the Capture lines' "rebuilt for their UVs"
  std::vector<std::string> stuck_lines;  // the lines of groups waiting longer than StuckFrames
  // The group at the last frame it was building its first generation (waited: there was such a frame).
  ff7rt::capture::Manager::GroupView waiting;
  bool waited = false;
};

bool Open(ff7rt::test::Gpu& gpu, ff7rt::test::FakeGame& game, ff7rt::test::Checks& check, const char* depth,
          const char* view, uint64_t group, Phase* p, uint32_t survey_every = 2) {
  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.stuck_frames = 40;
  settings.rebuild_frames = 30;
  settings.survey_every = survey_every;
  std::string error;
  if (!p->manager.Initialize(gpu.device, settings, &error)) {
    std::printf("manager: %s\n", error.c_str());
    return false;
  }
  p->frames = std::make_unique<ff7rt::test::FakeFrames>(gpu, game, p->manager, check);
  if (!p->frames->Load(depth, view)) {
    std::printf("no depth in %s or View in %s\n", depth, view);
    return false;
  }
  p->frames->draws = false;
  p->frames->after_frame = [p, group]() {
    static const std::regex uv_less(R"(UV-less in use (\d+))"), rebuilt(R"(rebuilt for their UVs (\d+))");
    for (const std::string& line : p->manager.Report()) {
      std::smatch m;
      if (std::regex_search(line, m, uv_less)) p->uv_less = std::stoi(m[1]);
      if (std::regex_search(line, m, rebuilt)) p->uv_rebuilds += std::stoull(m[1]);
      if (line.find("Groups in one stage longer") != std::string::npos) p->stuck_lines.push_back(line);
    }
    ff7rt::capture::Manager::GroupView v;
    if (p->manager.GroupOf(group, &v) && v.serial == 0 && v.building != 0) {
      p->waiting = v;
      p->waited = true;
    }
  };
  return true;
}

// The prefabs' BLASes as their triangles want.
int WrongBlases(ff7rt::capture::Manager& manager, const ff7rt::test::GroupData& d,
                const std::vector<ff7rt::test::CpuMesh>& cut) {
  ff7rt::capture::Manager::GroupView view;
  if (!manager.GroupOf(d.fingerprint, &view) || view.blas.size() != d.prefabs.size()) return -1;
  int wrong = 0;
  for (size_t p = 0; p < d.prefabs.size(); ++p) {
    uint32_t triangles = 0;
    for (uint64_t m = d.prefabs[p].first; m <= d.prefabs[p].second && m < cut.size(); ++m)
      triangles += cut[m].triangles;
    wrong += (triangles != 0) != (view.blas[p] != 0);
  }
  return wrong;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 4) {
    std::printf("usage: shadow_group_test <survey reference> <depth folder> <View cbuffer> [--gbv]\n");
    return 2;
  }
  bool gbv = false;
  std::string outside;
  for (int i = 4; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--outside" && i + 1 < argc) outside = argv[++i];
  }
  // Exercise the three-step geometry read on the same tables as the ordinary path.
  ff7rt::gpu_crash::g_dred_on.store(gbv);
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7rt::test::FakeGame game;
  if (!game.Build(gpu, argv[1], &error)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Checks check;
  const int kS = static_cast<int>(PassKind::kShadowMesh);
  check(game.has[kS] && !game.has[static_cast<int>(PassKind::kBase)], "the fake game is not a shadow pass alone");
  const auto& culled = game.expected[static_cast<int>(PassKind::kCulling)].elements;
  // A single shadow pass may draw multiple groups from this chain. Compare the
  // CPU decode on the original group when present, and verify the UV rebuilds
  // and stable generations for every shared group.
  constexpr uint64_t original = 0x68c782537974d84cull;
  std::map<uint64_t, uint32_t> shared;
  for (const auto& [e, x] : culled) {
    if (ff7rt::test::ElementOf(game, PassKind::kShadowMesh, x.fingerprint, ~0u) != ~0u)
      shared.emplace(x.fingerprint, e);
  }
  if (shared.empty()) {
    std::printf("No common group in the chain and shadow pass.\n");
    return 2;
  }
  const auto [group, element] = shared.count(original) ? *shared.find(original) : *shared.begin();
  const auto ready = [&](Phase& p) {
    return std::all_of(shared.begin(), shared.end(), [&](const auto& g) { return p.manager.Ready(g.first); });
  };
  const ff7rt::test::GroupData d = ff7rt::test::LoadGroup(game, element, group, PassKind::kShadowMesh);
  ff7rt::test::GroupData without_uvs = d;
  without_uvs.texcoords.clear();  // the CPU decode then gives every UV zero, as the decode without them
  const std::vector<ff7rt::test::CpuMesh> cut = ff7rt::test::CpuCut(d);
  uint64_t triangles = 0;
  for (const auto& m : cut) triangles += m.triangles;
  std::printf(
      "group %016llx: %zu prefabs, %u meshes, %llu triangles in its cut; the shadow pass's element %u, with "
      "texture coordinates: %s\n",
      static_cast<unsigned long long>(group), d.prefabs.size(), d.meshes(), static_cast<unsigned long long>(triangles),
      d.elements[kS], d.texcoords.empty() ? "no" : "yes");
  if (d.texcoords.empty()) {
    std::printf("This check needs a shadow pass with texture coordinates.\n");
    return 2;
  }
  for (const auto& [id, e] : shared) {
    if (id == group) continue;
    const auto other = ff7rt::test::LoadGroup(game, e, id, PassKind::kShadowMesh);
    if (other.texcoords.empty()) {
      std::printf("Missing UVs in a shared shadow group.\n");
      return 2;
    }
  }

  // A. With the texture coordinates, and the shadow pass's own group origins all zero (as some shadow view gave two
  // groups in session 32): the origin must be the culling pass's all the same.
  ID3D12Resource* zero_groups = gpu.Upload(std::vector<uint8_t>(6144));
  const D3D12_GPU_VIRTUAL_ADDRESS shadow_groups = game.bindings[kS].groups;
  {
    Phase a;
    if (!Open(gpu, game, check, argv[2], argv[3], group, &a)) return 1;
    game.bindings[kS].uv_sets = 1;
    game.bindings[kS].groups = zero_groups->GetGPUVirtualAddress();
    if (a.frames->RunUntil([&]() { return ready(a); }, 300, "A: the group built")) {
      std::printf("A: built after %d frames\n", a.frames->frame);
      std::vector<uint64_t> stored;
      ff7rt::test::VerifyGroup(gpu, a.manager, game, check, d, cut, &stored, "A");
      const int wrong = WrongBlases(a.manager, d, cut);
      check(wrong == 0, "A: " + std::to_string(wrong) + " prefabs without the BLAS they need, or with one they do not");
      std::string origin;
      const bool culling_origin = ff7rt::test::OriginIsTheCullingPasss(a.manager, game, group, &origin);
      check(culling_origin, "A: its origin " + origin + " is not the culling pass's");
      std::printf("A: its origin %s, the main view's culling pass's\n", origin.c_str());
      for (int i = 0; i < 30; ++i) a.frames->Run();  // a log window or more
      check(a.uv_less == 0, "A: the log counts " + std::to_string(a.uv_less) + " UV-less groups in use");
      std::printf("A: its prefabs' BLASes as their triangles want; UV-less in use %d\n", a.uv_less);
    }
  }
  game.bindings[kS].groups = shadow_groups;
  zero_groups->Release();  // (each frame waits for the GPU: nothing reads it now)

  // B. Without them, then with them again.
  {
    Phase b;
    if (!Open(gpu, game, check, argv[2], argv[3], group, &b)) return 1;
    game.bindings[kS].uv_sets = 0;
    const bool built = b.frames->RunUntil([&]() { return ready(b); }, 400, "B: the group built UV-less");
    // Its decode waited StuckFrames (40) in its stage before the shadow pass without UVs was offered it.
    check(!built || b.frames->frame > 40, "B: built after " + std::to_string(b.frames->frame) +
                                              " frames, before "
                                              "StuckFrames could pass");
    // While it waited: the shadow mesh pass found it lately, the base pass never (this fake game has none); and the
    // line of waiting groups gives, for the group it details (the first waiting, which may be another of the chain's),
    // how long ago each pass last found it, the base pass never ("-").
    const int kB = static_cast<int>(PassKind::kBase);
    check(b.waited && b.waiting.found_ago[kB] == ~0ull && b.waiting.found_ago[kS] <= 10,
          "B: while it waited, its passes last found it " +
              (b.waited ? "base " + std::to_string(b.waiting.found_ago[kB]) + ", shadow mesh " +
                              std::to_string(b.waiting.found_ago[kS]) + " frames ago"
                        : std::string("(it never waited)")) +
              ", not the base pass never and the shadow mesh pass lately");
    static const std::regex ago(
        R"(The first: group [0-9a-f]{16} [A-Za-z ]+ for \d+ frames \(a [a-z ]+\), last found by the culling, LOD, )"
        R"(meshlet, base and shadow mesh passes (\S+) (\S+) (\S+) (\S+) (\S+) frames ago \(- never\))");
    size_t formatted = 0;
    for (const std::string& line : b.stuck_lines) {
      std::smatch m;
      if (std::regex_search(line, m, ago) && m[4] == "-") {
        if (formatted == 0) std::printf("B: waiting, %s\n", line.substr(line.find("The first:")).c_str());
        ++formatted;
      }
    }
    check(!b.stuck_lines.empty() && formatted == b.stuck_lines.size(),
          "B: " + std::to_string(b.stuck_lines.size() - formatted) + " of " + std::to_string(b.stuck_lines.size()) +
              " lines of waiting groups do not give how long ago each pass found the group (the base pass never)" +
              (b.stuck_lines.empty() ? std::string()
                                     : ": " + b.stuck_lines.front().substr(b.stuck_lines.front().find("The first:"))));
    if (built) {
      std::printf("B: built UV-less after %d frames\n", b.frames->frame);
      std::vector<uint64_t> stored;
      ff7rt::test::VerifyGroup(gpu, b.manager, game, check, without_uvs, cut, &stored, "B (UV-less)");
      for (int i = 0; i < 5; ++i) b.frames->Run();
      check(b.uv_less == static_cast<int>(shared.size()),
            "B: expected " + std::to_string(shared.size()) + " UV-less groups, got " + std::to_string(b.uv_less));
      const auto generations = [&]() {
        std::map<uint64_t, uint32_t> result;
        for (const auto& [id, e] : shared) {
          ff7rt::capture::Manager::GroupView view;
          if (b.manager.GroupOf(id, &view) && view.serial && !view.building) result.emplace(id, view.serial);
        }
        return result;
      };
      const auto before = generations();
      check(before.size() == shared.size(), "B: missing a UV-less group");
      game.bindings[kS].uv_sets = 1;
      const bool rebuilt = b.frames->RunUntil(
          [&]() {
            const auto now = generations();
            return now.size() == shared.size() && std::all_of(before.begin(), before.end(), [&](const auto& prev) {
                     return now.at(prev.first) != prev.second;
                   });
          },
          400, "B: each group built again with its UVs");
      if (rebuilt) {
        for (int i = 0; i < 5; ++i) b.frames->Run();
        std::printf("B: built again with the texture coordinates after %d frames (rebuilt for their UVs: %llu)\n",
                    b.frames->frame, static_cast<unsigned long long>(b.uv_rebuilds));
        ff7rt::test::VerifyGroup(gpu, b.manager, game, check, d, cut, &stored, "B (with UVs)");
        // Once, and not again: the generation built for the UVs is in use, and no other follows.
        const auto after = generations();
        for (int i = 0; i < 90; ++i) b.frames->Run();
        check(b.uv_rebuilds == shared.size(),
              "B: " + std::to_string(b.uv_rebuilds) + " rebuilds for UVs, expected " + std::to_string(shared.size()));
        check(generations() == after, "B: built yet again after its UVs");
        check(b.uv_less == 0, "B: the log still counts " + std::to_string(b.uv_less) + " UV-less groups in use");
      }
    }
    game.bindings[kS].uv_sets = 1;
  }

  // D. The game fills a frame's shadow batches' work list and counts anew before each batch, all into the same
  // buffers (frame 8775: twelve fills of one work list), so a survey kept to its list's close reads the last fill
  // through an earlier batch's tables (2026-12-09: the GPU faulted on what such entries named). Here the batch's count
  // is zeroed after its dispatch, as the next batch's chain writes it. Kept to the close, the survey reads the zero
  // and never finds the group; handed over before the game's compute dispatch (Manager::ReplayKept, as the add-on
  // does) it reads the batch's own, and the group builds as in A.
  {
    ID3D12Resource* counts = game.MakeWritable(gpu, PassKind::kShadowMesh, 1);
    const ff7rt::test::FakeView* count_view = game.View(PassKind::kShadowMesh, 1, 0);
    check(counts != nullptr && count_view != nullptr, "D: the shadow pass has no count buffer to fill anew");
    if (counts != nullptr && count_view != nullptr) {
      const uint32_t bytes = count_view->count * 4;
      ID3D12Resource* zeros = gpu.Upload(std::vector<uint8_t>(bytes));
      ID3D12Resource* own = gpu.Upload(game.ViewBytes(*count_view), bytes);
      // (The buffer is COMMON at a list's start, and the survey's to read after a fill.)
      const auto fill = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* from, bool first) {
        if (!first)
          ff7rt::compute::Transition(list, counts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                     D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyBufferRegion(counts, 0, from, 0, bytes);
        ff7rt::compute::Transition(list, counts, D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      };
      for (const bool replay : {false, true}) {
        Phase refill;
        if (!Open(gpu, game, check, argv[2], argv[3], group, &refill)) return 1;
        game.bindings[kS].uv_sets = 1;
        refill.frames->replay = replay;
        refill.frames->fills = [&](ID3D12GraphicsCommandList* list) { fill(list, own, true); };
        refill.frames->next_fills = [&](ID3D12GraphicsCommandList* list) { fill(list, zeros, false); };
        if (replay) {
          const bool built = refill.frames->RunUntil([&]() { return refill.manager.Ready(group); }, 300,
                                                     "D: the group built, its survey run before the next fill");
          check(refill.manager.stats().replays_early != 0, "D: no survey ran before the game's compute dispatch");
          if (built) std::printf("D: surveyed before the next fill, built after %d frames\n", refill.frames->frame);
        } else {
          for (int i = 0; i < 150 && !refill.manager.Ready(group); ++i) refill.frames->Run();
          ff7rt::capture::Manager::GroupView view;
          const bool known = refill.manager.GroupOf(group, &view);
          check(!refill.manager.Ready(group),
                "D: kept to the close past a fill that empties the batch, the group built "
                "all the same: the phase tests nothing");
          check(known && view.found_ago[kS] == ~0ull,
                "D: kept to the close past the fill, the shadow pass's survey still found the group");
          std::printf(
              "D: kept to the close past the next fill, the survey reads that fill: the shadow pass never "
              "finds the group (%d frames)\n",
              refill.frames->frame);
        }
      }
      zeros->Release();
      own->Release();
    }
  }

  // C. A shadow pass drawing groups the chain does not know.
  if (!outside.empty()) {
    ff7rt::test::FakeGame other;
    if (!other.Build(gpu, outside, &error)) {
      std::printf("fake game (outside): %s\n", error.c_str());
      return 2;
    }
    const size_t chain = other.expected[static_cast<int>(PassKind::kCulling)].elements.size();
    size_t named_outside = 0;
    for (const auto& [e, x] : other.expected[kS].elements) {
      bool in_chain = false;
      for (const auto& [ce, cx] : other.expected[static_cast<int>(PassKind::kCulling)].elements)
        in_chain |= cx.fingerprint == x.fingerprint;
      named_outside += !in_chain;
    }
    Phase c;
    if (!Open(gpu, other, check, argv[2], argv[3], group, &c, 60)) return 1;
    for (int i = 0; i < 120; ++i) c.frames->Run();
    const uint64_t shadow_surveys = c.manager.stats().surveys[kS];
    std::printf(
        "C: the shadow pass draws %zu groups the chain does not know; the capture knows %zu groups (the chain "
        "%zu); the shadow pass surveyed %llu times in 120 frames\n",
        named_outside, c.manager.group_count(), chain, static_cast<unsigned long long>(shadow_surveys));
    check(named_outside != 0, "C: the shadow pass draws no group outside the chain: the phase tests nothing");
    check(c.manager.group_count() == chain, "C: the capture knows " + std::to_string(c.manager.group_count()) +
                                                " groups, not the chain's " + std::to_string(chain));
    check(shadow_surveys <= 3, "C: the shadow pass surveyed " + std::to_string(shadow_surveys) +
                                   " times, not only in the first frame and at its periodic surveys (3)");
  }

  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " debug layer errors");
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
