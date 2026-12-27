// Offline check of the water reflection DXIL patcher (water_patch.hpp) on a dumped TranslucentBasePass water shader.
// SPDX-License-Identifier: MIT

#include "water_patch.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "common/dxc.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: water_patch_test <path-to-water-ps.bin> [DXC directory]\n");
    return 1;
  }
  std::ifstream in(argv[1], std::ios::binary | std::ios::ate);
  if (!in) {
    std::fprintf(stderr, "Failed to open %s\n", argv[1]);
    return 1;
  }
  const auto sz = in.tellg();
  in.seekg(0);
  std::vector<uint8_t> code(static_cast<size_t>(sz));
  in.read(reinterpret_cast<char*>(code.data()), sz);

  ff7r::Dxc dxc;
  std::string why;
  const auto dxc_dir = std::filesystem::absolute(argc >= 3 ? argv[2] : "third_party/dxc/release/bin/x64");
  if (!dxc.Initialize(&dxc_dir, 1, &why)) {
    std::fprintf(stderr, "Dxc::Initialize failed: %s\n", why.c_str());
    return 1;
  }
  std::printf("DXC loaded from %s (validating=%s)\n", dxc.path().string().c_str(), dxc.validating() ? "yes" : "no");

  if (!ff7rt::water_patch::IsWaterReflectionPS(code.data(), code.size())) {
    std::fprintf(stderr, "FAIL: IsWaterReflectionPS returned false\n");
    return 1;
  }
  std::printf("IsWaterReflectionPS: true\n");

  std::vector<uint8_t> gbuf_patched;
  if (!ff7rt::water_patch::PatchGbuf(dxc, code.data(), code.size(), &gbuf_patched, &why)) {
    std::fprintf(stderr, "FAIL: PatchGbuf failed: %s\n", why.c_str());
    return 1;
  }
  std::printf("PatchGbuf: PASS (%zu -> %zu bytes)\n", code.size(), gbuf_patched.size());

  std::vector<uint8_t> refl_patched;
  if (!ff7rt::water_patch::PatchReflect(dxc, code.data(), code.size(), &refl_patched, &why)) {
    std::fprintf(stderr, "FAIL: PatchReflect failed: %s\n", why.c_str());
    return 1;
  }
  std::printf("PatchReflect: PASS (%zu -> %zu bytes)\n", code.size(), refl_patched.size());

  std::vector<uint8_t> gbuf, reflect;
  if (!ff7rt::water_patch::PatchPair(dxc, code.data(), code.size(), &gbuf, &reflect, &why) || gbuf != gbuf_patched ||
      reflect != refl_patched) {
    std::fprintf(stderr, "FAIL: paired patch differs from independent patches: %s\n", why.c_str());
    return 1;
  }
  std::puts("PatchPair: both outputs byte-identical to the independent patches.");

  // Verify the patched reflect shader declares our t0, space99 ByteAddressBuffer SRV.
  std::string refl_disasm;
  if (!dxc.Disassemble(refl_patched.data(), refl_patched.size(), &refl_disasm, &why)) {
    std::fprintf(stderr, "FAIL: Disassemble(refl_patched) failed: %s\n", why.c_str());
    return 1;
  }
  if (refl_disasm.find("t0,space99") == std::string::npos) {
    std::fprintf(stderr, "FAIL: t0,space99 binding not found in patched reflect shader\n");
    return 1;
  }
  // Check the assembled shader, including the original confidence on misses. Selecting only
  // the RGB would still force cubemap lighting at every gap in the ray-traced geometry.
  for (const char* hit : {"%ff7rt_wr_r", "%ff7rt_wr_g", "%ff7rt_wr_b", "1.000000e+00"}) {
    const std::string choice = std::string("select i1 %ff7rt_wr_hit, float ") + hit + ", float %";
    if (refl_disasm.find(choice) == std::string::npos) {
      std::fprintf(stderr, "FAIL: missing screen-space fallback for %s\n", hit);
      return 1;
    }
  }
  std::printf("Verified t0,space99 and water reflection fallback. ALL PASS.\n");
  return 0;
}
