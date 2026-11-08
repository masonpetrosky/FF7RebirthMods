// Offline check of env_variant.hpp on mesh shader containers dumped from a capture:
// env_variant_test <dxcompiler folder> <container> <expected 0|1> [<container> <expected> ...]
// Exit code 0 when every container is classified as expected.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "env_variant.hpp"

int main(int argc, char** argv) {
  if (argc < 4 || (argc - 2) % 2 != 0) {
    std::fprintf(stderr, "usage: env_variant_test <dxcompiler folder> <container> <0|1> ...\n");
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
    ff7rt::EnvRegisters regs;
    std::string why;
    const bool ok = ff7rt::ReadTestCompatible(reflection, code.data(), code.size(), &regs, &why);
    const bool expected = std::atoi(argv[i + 1]) != 0;
    std::printf("%-6s %s: %s%s\n", ok == expected ? "ok" : "WRONG", argv[i], ok ? "compatible" : "not compatible: ",
                ok ? "" : why.c_str());
    if (ok != expected) ++failures;
  }
  return failures == 0 ? 0 : 1;
}
