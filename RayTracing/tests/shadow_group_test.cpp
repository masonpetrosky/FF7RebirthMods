// Offline test of a group no base pass draws, decoded at a shadow mesh pass (docs/plan.md, "The environment's casters
// out of view"): Kalm's group 77104 (fingerprint 68c782537974d84c, 8 prefabs, 16 meshes), culled by the main view's
// chain 3759/3792/3814 (`captures/chain_masked_f8775`) and drawn only by the deforming shadow mesh pass 9787 (12,288
// of its meshlets), made a fake game with no base pass by tools/export_survey_reference.py.
// shadow_group_test <survey reference> <depth folder> <View cbuffer> [--gbv]
//   A. The shadow pass with its texture coordinates: the group is built (within 300 frames) with every copy bit for
//      bit, every mesh cut as the CPU cuts it, every triangle and UV as the CPU decodes the shadow pass's arrays, each
//      prefab its BLAS; the log counts no UV-less group.
//   B. A fresh capture, the shadow pass without its texture coordinates (as the opaque variant): no decode before
//      StuckFrames (40 here) have passed, then the group is built UV-less (positions as the CPU decodes them, every UV
//      zero; the log counts one UV-less group in use); then, the coordinates given again, it is built again (a
//      rebuild the log counts) with every UV the game's, and none is UV-less.
// (The depth folder and View serve the frames only: no check runs.)
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "group_reference.hpp"

namespace {

using ff7rt::PassKind;

constexpr uint64_t kGroup = 0x68c782537974d84cull;

// The capture of one phase: its manager and frames over the fake game, the log's UV-less count and rebuilds for UVs.
struct Phase {
  ff7rt::capture::Manager manager;
  std::unique_ptr<ff7rt::test::FakeFrames> frames;
  int uv_less = -1;         // the last Capture line's "UV-less in use"
  uint64_t uv_rebuilds = 0;  // summed over the Capture lines' "rebuilt for their UVs"
};

bool Open(ff7rt::test::Gpu& gpu, ff7rt::test::FakeGame& game, ff7rt::test::Checks& check, const char* depth,
          const char* view, Phase* p) {
  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.stuck_frames = 40;
  settings.rebuild_frames = 30;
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
  p->frames->after_frame = [p]() {
    static const std::regex uv_less(R"(UV-less in use (\d+))"), rebuilt(R"(rebuilt for their UVs (\d+))");
    for (const std::string& line : p->manager.Report()) {
      std::smatch m;
      if (std::regex_search(line, m, uv_less)) p->uv_less = std::stoi(m[1]);
      if (std::regex_search(line, m, rebuilt)) p->uv_rebuilds += std::stoull(m[1]);
    }
  };
  return true;
}

// The prefabs' BLASes as their triangles want.
int WrongBlases(ff7rt::capture::Manager& manager, const ff7rt::test::GroupData& d,
                const std::vector<ff7rt::test::CpuMesh>& cut) {
  ff7rt::capture::Manager::GroupView view;
  if (!manager.GroupOf(kGroup, &view) || view.blas.size() != d.prefabs.size()) return -1;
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
  for (int i = 4; i < argc; ++i)
    if (std::string(argv[i]) == "--gbv") gbv = true;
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
  uint32_t element = ~0u;
  for (const auto& [e, x] : culled)
    if (x.fingerprint == kGroup) element = e;
  check(element != ~0u, "the chain does not cull group 77104");
  if (element == ~0u) return 1;
  const ff7rt::test::GroupData d = ff7rt::test::LoadGroup(game, element, kGroup, PassKind::kShadowMesh);
  ff7rt::test::GroupData without_uvs = d;
  without_uvs.texcoords.clear();  // the CPU decode then gives every UV zero, as the decode without them
  const std::vector<ff7rt::test::CpuMesh> cut = ff7rt::test::CpuCut(d);
  uint64_t triangles = 0;
  for (const auto& m : cut) triangles += m.triangles;
  std::printf("group 77104: %zu prefabs, %u meshes, %llu triangles in its cut; the shadow pass's element %u, with "
              "texture coordinates: %s\n",
              d.prefabs.size(), d.meshes(), static_cast<unsigned long long>(triangles),
              d.elements[kS], d.texcoords.empty() ? "no" : "yes");
  check(!d.texcoords.empty(), "the shadow pass binds no texture coordinates for the group");

  // A. With the texture coordinates.
  {
    Phase a;
    if (!Open(gpu, game, check, argv[2], argv[3], &a)) return 1;
    game.bindings[kS].texcoords = true;
    if (a.frames->RunUntil([&]() { return a.manager.Ready(kGroup); }, 300, "A: the group built")) {
      std::printf("A: built after %d frames\n", a.frames->frame);
      std::vector<uint64_t> stored;
      ff7rt::test::VerifyGroup(gpu, a.manager, game, check, d, cut, &stored, "A");
      const int wrong = WrongBlases(a.manager, d, cut);
      check(wrong == 0, "A: " + std::to_string(wrong) + " prefabs without the BLAS they need, or with one they do not");
      for (int i = 0; i < 30; ++i) a.frames->Run();  // a log window or more
      check(a.uv_less == 0, "A: the log counts " + std::to_string(a.uv_less) + " UV-less groups in use");
      std::printf("A: its prefabs' BLASes as their triangles want; UV-less in use %d\n", a.uv_less);
    }
  }

  // B. Without them, then with them again.
  {
    Phase b;
    if (!Open(gpu, game, check, argv[2], argv[3], &b)) return 1;
    game.bindings[kS].texcoords = false;
    const bool built = b.frames->RunUntil([&]() { return b.manager.Ready(kGroup); }, 400, "B: the group built UV-less");
    // Its decode waited StuckFrames (40) in its stage before the shadow pass without UVs was offered it.
    check(!built || b.frames->frame > 40, "B: built after " + std::to_string(b.frames->frame) + " frames, before "
                                              "StuckFrames could pass");
    if (built) {
      std::printf("B: built UV-less after %d frames\n", b.frames->frame);
      std::vector<uint64_t> stored;
      ff7rt::test::VerifyGroup(gpu, b.manager, game, check, without_uvs, cut, &stored, "B (UV-less)");
      for (int i = 0; i < 5; ++i) b.frames->Run();
      check(b.uv_less == 1, "B: the log counts " + std::to_string(b.uv_less) + " UV-less groups in use, not 1");
      ff7rt::capture::Manager::GroupView before;
      b.manager.GroupOf(kGroup, &before);
      game.bindings[kS].texcoords = true;
      const bool rebuilt = b.frames->RunUntil(
          [&]() {
            ff7rt::capture::Manager::GroupView now;
            return b.manager.GroupOf(kGroup, &now) && now.serial != before.serial && now.building == 0;
          },
          400, "B: the group built again with its UVs");
      if (rebuilt) {
        for (int i = 0; i < 5; ++i) b.frames->Run();
        std::printf("B: built again with the texture coordinates after %d frames (rebuilt for their UVs: %llu)\n",
                    b.frames->frame, static_cast<unsigned long long>(b.uv_rebuilds));
        ff7rt::test::VerifyGroup(gpu, b.manager, game, check, d, cut, &stored, "B (with UVs)");
        // Once, and not again: the generation built for the UVs is in use, and no other follows.
        ff7rt::capture::Manager::GroupView after;
        b.manager.GroupOf(kGroup, &after);
        for (int i = 0; i < 90; ++i) b.frames->Run();
        ff7rt::capture::Manager::GroupView later;
        b.manager.GroupOf(kGroup, &later);
        check(b.uv_rebuilds == 1, "B: the log counts " + std::to_string(b.uv_rebuilds) + " rebuilds for UVs, not 1");
        check(later.serial == after.serial && later.building == 0, "B: built yet again after its UVs");
        check(b.uv_less == 0, "B: the log still counts " + std::to_string(b.uv_less) + " UV-less groups in use");
      }
    }
    game.bindings[kS].texcoords = true;
  }

  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " debug layer errors");
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
