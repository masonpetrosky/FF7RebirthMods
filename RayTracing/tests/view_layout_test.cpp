// Offline check of the View members our code reads (src/gpu/view_layout.h) in the reflection of the game's shaders
// dumped from the Kalm capture (tools/rdc_meshdispatch.py writes shader_<stage>.bin): the base pass's mesh shader and
// the sun's light pixel shader with every member, a skinned and a GPU scene draw's vertex shader with the translation
// and the frame index (ViewLayoutMatches, as the add-on asks at each pipeline), and a shader with no View, which must
// fail. view_layout_test <dxcompiler folder> <captures folder> [--all]. Exit code 0 when every shader is as expected.
// --all lists every dumped container instead (Kalm, 2026-11-15: every shader that declares a View has the six members
// at these offsets; the others, such as the shadow projections' vertex shaders, have no View). With --sources, supply
// six paths relative to <captures folder>, in order: base mesh, sun pixel, SampleGI compute, skinned vertex, GPU scene
// vertex and a vertex shader with no View. SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "capture/game_passes.hpp"
#include "gpu/dxil_names.hpp"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: view_layout_test <dxcompiler folder> <captures folder>\n");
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
  // --find NAME: the offset of the View's member NAME (e.g. View_TemporalAAJitter) in every dumped container that
  // declares it, for a member's offset before view_layout.h takes it.
  if (argc > 4 && std::string(argv[3]) == "--find") {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(captures)) {
      const std::string name = entry.path().filename().string();
      if (name.rfind("shader_", 0) != 0 || entry.path().extension() != ".bin") continue;
      std::ifstream file(entry.path(), std::ios::binary);
      const std::vector<char> code((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
      if (!ff7rt::ContainsName(code.data(), code.size(), argv[4])) continue;
      ff7r::Binding cb;
      uint32_t offset = 0;
      if (reflection.FindConstant(code.data(), code.size(), "View", argv[4], &cb, &offset))
        std::printf("%s: %u\n", std::filesystem::relative(entry.path(), captures).string().c_str(), offset);
    }
    return 0;
  }
  // --all: every dumped container, with whether its View holds every member (what each shader has).
  if (argc > 3 && std::string(argv[3]) == "--all") {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(captures)) {
      const std::string name = entry.path().filename().string();
      if (name.rfind("shader_", 0) != 0 || entry.path().extension() != ".bin") continue;
      std::ifstream file(entry.path(), std::ios::binary);
      const std::vector<char> code((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
      std::string why;
      const bool matches = ff7rt::ViewLayoutMatches(reflection, code.data(), code.size(), ff7rt::kViewAllMembers, &why);
      std::printf("%s: %s\n", std::filesystem::relative(entry.path(), captures).string().c_str(),
                  matches ? "every member" : why.c_str());
    }
    return 0;
  }
  struct Case {
    const char* what;
    const char* path;
    uint32_t members;
    bool expected;
    const char* name;  // a name the shader must declare (what it is), or null
  };
  constexpr uint32_t kDraw = ff7rt::kViewPreViewTranslation | ff7rt::kViewStateFrameIndex;
  const Case cases[] = {
      {"the base pass's mesh shader (11450)", "meshdispatch_f8775_11450/eid_11450/shader_Mesh.bin",
       ff7rt::kViewAllMembers, true, "BatchedMeshletsOffset0"},
      {"the sun's light pixel shader (14481)", "lighting_f8775/eid_14481/shader_Pixel.bin",
       ff7rt::kViewAllMembers | ff7rt::kViewSunScale, true, "DeferredLightUniforms"},
      {"SampleGI's compute shader (14538), our ambient light's View", "composite_f8775/eid_14538/shader_Compute.bin",
       ff7rt::kViewAllMembers | ff7rt::kViewPreExposure | ff7rt::kViewTranslatedWorldToClip | ff7rt::kViewCameraCut,
       true, "RWEnvironmentIrradianceBTexture"},
      {"a skinned draw's vertex shader (12361)", "vsdraws_f8775/eid_12361/shader_Vertex.bin", kDraw, true,
       "PreviousBoneMatrices"},
      {"a GPU scene draw's vertex shader (12347)", "vsdraws_f8775/eid_12347/shader_Vertex.bin", kDraw, true,
       "View_PrimitiveSceneData"},
      {"a sun shadow projection's vertex shader (14418), which has no View",
       "shadowproj_f8775/eid_14418/shader_Vertex.bin", kDraw, false, nullptr},
  };
  const bool sources = argc > 3 && std::string(argv[3]) == "--sources";
  if (sources && argc != 4 + static_cast<int>(std::size(cases))) {
    std::fprintf(stderr, "Need the base, sun, SampleGI, skinned, GPU scene and no-View paths after --sources.\n");
    return 2;
  }
  int failures = 0, arg = 4;
  for (const Case& c : cases) {
    const char* path = sources ? argv[arg++] : c.path;
    std::ifstream file(captures / path, std::ios::binary);
    const std::vector<char> code((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string why;
    const bool what = code.empty() || c.name == nullptr || ff7rt::ContainsName(code.data(), code.size(), c.name);
    const bool matches =
        !code.empty() && ff7rt::ViewLayoutMatches(reflection, code.data(), code.size(), c.members, &why);
    const bool ok = !code.empty() && what && matches == c.expected;
    std::printf("%-6s %s: %s%s%s\n", ok ? "ok" : "WRONG", sources ? path : c.what,
                code.empty() ? "no container"
                : !what      ? "not that shader"
                : matches    ? "every member at its offset"
                             : "",
                why.empty() ? "" : why.c_str(),
                matches == c.expected ? "" : (c.expected ? " (expected to match)" : " (expected not to)"));
    if (!ok) ++failures;
  }
  std::printf("%s\n", failures == 0 ? "PASS" : "FAIL");
  return failures == 0 ? 0 : 1;
}
