// Offline check of game_passes.hpp on shader containers dumped from a capture:
// pass_test <dxcompiler folder> <container> <expected: culling|LOD|meshlet|base|masked|shadow|none> [<container> <expected>
// ...] (shadow: the environment's shadow depth mesh passes)
// A mesh shader the masked prepass's declarations match counts as the masked prepass only with a pixel shader that
// reads the masks: shader_Pixel.bin beside the container (as the add-on decides per pipeline).
// Exit code 0 when every container is classified as expected.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "game_passes.hpp"

int main(int argc, char** argv) {
  if (argc < 4 || (argc - 2) % 2 != 0) {
    std::fprintf(stderr, "usage: pass_test <dxcompiler folder> <container> <expected kind> ...\n");
    return 2;
  }
  const std::filesystem::path dirs[] = {argv[1]};
  ff7rt::ShaderReflection reflection;
  std::string error;
  if (!reflection.Initialize(dirs, 1, &error)) {
    std::fprintf(stderr, "reflection: %s\n", error.c_str());
    return 2;
  }
  int failures = 0;
  for (int i = 2; i + 1 < argc; i += 2) {
    std::ifstream file(argv[i], std::ios::binary);
    const std::vector<char> code((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string why;
    ff7rt::PassKind kind = ff7rt::ClassifyPass(reflection, code.data(), code.size(), &why);
    if (kind == ff7rt::PassKind::kMasked) {
      std::ifstream ps_file(std::filesystem::path(argv[i]).parent_path() / "shader_Pixel.bin", std::ios::binary);
      const std::vector<char> ps((std::istreambuf_iterator<char>(ps_file)), std::istreambuf_iterator<char>());
      if (ps.empty() || !ff7rt::MatchesPixelShader(reflection, kind, ps.data(), ps.size(), &why)) {
        if (ps.empty()) why = "no pixel shader";
        kind = ff7rt::PassKind::kNone;
      }
    }
    const std::string expected = argv[i + 1];
    const bool ok = code.size() > 0 && (std::string(ff7rt::PassName(kind)) == expected ||
                                        (expected == "masked" && kind == ff7rt::PassKind::kMasked) ||
                                        (expected == "shadow" && kind == ff7rt::PassKind::kShadowMesh));
    std::printf("%-6s %s: %s%s%s\n", ok ? "ok" : "WRONG", argv[i], ff7rt::PassName(kind), why.empty() ? "" : " - ",
                why.c_str());
    if (!ok) ++failures;
  }
  return failures == 0 ? 0 : 1;
}
