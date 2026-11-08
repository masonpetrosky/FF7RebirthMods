// Offline check of the probe's pipeline recognition on shader containers dumped from a capture
// (tools/rdc_meshdispatch.py writes shader_<stage>.bin): reflect_test <dxcompiler folder> <container> <name> <name> ...
// For each name: found by the bit-shift search (dxil_names), found by the plain byte search, and its register and
// space from dxcompiler.dll's reflection (FindPair with the first name). Exit code 0 when every name is found and
// reflected.
// SPDX-License-Identifier: MIT

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "dxil_names.hpp"
#include "shader_reflection.hpp"

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: reflect_test <dxcompiler folder> <container> <name> [<name> ...]\n");
    return 2;
  }
  const std::filesystem::path dirs[] = {argv[1]};
  ff7rt::ShaderReflection reflection;
  std::string error;
  if (!reflection.Initialize(dirs, 1, &error)) {
    std::fprintf(stderr, "reflection: %s\n", error.c_str());
    return 2;
  }
  std::ifstream file(argv[2], std::ios::binary);
  const std::vector<char> code((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  int failures = 0;
  for (int i = 3; i < argc; ++i) {
    const bool names = ff7rt::ContainsName(code.data(), code.size(), argv[i]);
    const bool bytes = ff7rt::ContainsBytes(code.data(), code.size(), argv[i]);
    ff7rt::Binding first, second;
    const bool reflected = reflection.FindPair(code.data(), code.size(), argv[3], argv[i], &first, &second);
    std::printf("  %-30s name search %-3s  byte search %-3s  reflection %s t%u space%u\n", argv[i], names ? "yes" : "NO",
                bytes ? "yes" : "no", reflected ? "yes" : "NO", second.reg, second.space);
    if (!names || !reflected) ++failures;
  }
  return failures == 0 ? 0 : 1;
}
