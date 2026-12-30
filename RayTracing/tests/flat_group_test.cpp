// Offline test of an environment group whose prefabs have no LOD hierarchy (session 31, docs/recon.md): the cruise
// ship's group 2d3f5df62f1691b8 from capture 7739 (culling 1985, meshlet 2016, base pass 16382; made a fake game with
// no LOD pass by tools/export_survey_reference.py). Its prefabs' PrimitiveInfo +12 has bit 1 clear, so the game's
// culling pass sends each mesh's whole run of meshlets straight to the meshlet pass and no LOD pass ever sees the
// group; in session 31 it waited for a LOD pass copy for minutes and never reached our scene. flat_group_test <survey
// reference> <depth folder> <View cbuffer> [--gbv] [--visible]
//   --visible accepts a culling pass with hidden groups too. Exactly one must reach the base pass.
//   The group is built (a complete generation in use within 300 frames) from the culling and meshlet passes' copies
//   alone: every copy bit for bit, every mesh cut flat (MeshInfo +4 the first meshlet, +8 the count) and decoded as the
//   CPU decodes the base pass's arrays (tests/group_reference.hpp), each prefab with triangles has its BLAS, and no
//   group is left waiting longer than StuckFrames. (The depth folder and View serve the frames only: no check runs.)
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "group_reference.hpp"

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 4) {
    std::printf("usage: flat_group_test <survey reference> <depth folder> <View cbuffer> [--gbv] [--visible]\n");
    return 2;
  }
  bool gbv = false, visible = false;
  for (int i = 4; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--visible") visible = true;
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7rt::test::FakeGame game;
  if (!game.Build(gpu, argv[1], &error)) {
    std::printf("fake game: %s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  ff7rt::test::FakeFrames frames(gpu, game, manager, check);
  if (!frames.Load(argv[2], argv[3])) {
    std::printf("no depth in %s or View in %s\n", argv[2], argv[3]);
    return 2;
  }
  frames.draws = false;
  ff7rt::capture::Settings settings = ff7rt::test::FakeSettings();
  settings.stuck_frames = 40;
  if (!manager.Initialize(gpu.device, settings, &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 1;
  }
  const auto& culled = game.expected[static_cast<int>(ff7rt::PassKind::kCulling)].elements;
  check(!game.has[static_cast<int>(ff7rt::PassKind::kLod)], "the fake game has a LOD pass");
  const auto& base = game.expected[static_cast<int>(ff7rt::PassKind::kBase)].elements;
  // A single draw can batch groups from several other chains. Match by
  // fingerprint since the same group changes descriptor index at the draw.
  uint32_t count = 0, element = 0;
  uint64_t fp = 0;
  for (const auto& [index, group] : culled) {
    if (visible && std::none_of(base.begin(), base.end(),
                                [&](const auto& it) { return it.second.fingerprint == group.fingerprint; }))
      continue;
    element = index;
    fp = group.fingerprint;
    ++count;
  }
  if (count != 1) {
    std::printf("expected one %sgroup, got %u\n", visible ? "visible " : "", count);
    return 1;
  }
  const ff7rt::test::GroupData d = ff7rt::test::LoadGroup(game, element, fp);
  uint32_t flat = 0;
  for (const uint8_t f : d.flat) flat += f;
  std::printf(
      "group %016llx: %zu prefabs (with the LOD hierarchy: %s), %u meshes (%u flat); the base pass's element "
      "%u\n",
      static_cast<unsigned long long>(fp), d.prefabs.size(), d.lod_prefabs ? "some" : "none", d.meshes(), flat,
      d.elements[static_cast<int>(ff7rt::PassKind::kBase)]);
  check(!d.lod_prefabs && flat == d.meshes() && flat != 0, "the group's meshes are not all flat");

  // Built from the culling and meshlet passes alone.
  std::vector<std::string> stuck_lines;
  frames.after_frame = [&]() {
    for (const std::string& line : manager.Report())
      if (line.find("Groups in one stage longer") != std::string::npos) stuck_lines.push_back(line);
  };
  if (frames.RunUntil([&]() { return manager.Ready(fp); }, 300, "the flat group built")) {
    std::printf("built after %d frames\n", frames.frame);
    const std::vector<ff7rt::test::CpuMesh> cut = ff7rt::test::CpuCut(d);
    std::vector<uint64_t> stored;
    ff7rt::test::VerifyGroup(gpu, manager, game, check, d, cut, &stored, "flat");
    ff7rt::capture::Manager::GroupView view;
    check(manager.GroupOf(fp, &view), "no group view");
    int missing = 0;
    for (size_t p = 0; p < d.prefabs.size() && p < view.blas.size(); ++p) {
      uint32_t triangles = 0;
      for (uint64_t m = d.prefabs[p].first; m <= d.prefabs[p].second && m < cut.size(); ++m)
        triangles += cut[m].triangles;
      missing += (triangles != 0) != (view.blas[p] != 0);
    }
    check(view.blas.size() == d.prefabs.size() && missing == 0,
          std::to_string(missing) + " prefabs without the BLAS they need, or with one they do not");
    std::string origin;
    const bool culling_origin = ff7rt::test::OriginIsTheCullingPasss(manager, game, fp, &origin);
    check(culling_origin, "its origin " + origin + " is not the culling pass's");
    std::printf("its origin %s, the culling pass's\n", origin.c_str());
    std::printf("its %zu prefabs' BLASes as their triangles want (%d wrong)\n", view.blas.size(), missing);
  }
  // The frames go on: the base pass's other groups (no culling chain here) wait for their copies, so the log may name
  // groups waiting; never this one.
  for (int i = 0; i < 60; ++i) frames.Run();
  int named = 0;
  char fp_text[17];
  std::snprintf(fp_text, sizeof(fp_text), "%016llx", static_cast<unsigned long long>(fp));
  for (const std::string& line : stuck_lines) named += line.find(fp_text) != std::string::npos;
  check(named == 0, "the log names the flat group as waiting in " + std::to_string(named) + " windows");
  check(manager.Ready(fp), "the flat group not in use after 60 more frames");

  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " debug layer errors");
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
