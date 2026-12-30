// Ray-traced water reflections (TranslucentBasePass pixel shaders with inline HZB SSR):
// FF7 Rebirth renders water after the deferred composite, in TranslucentBasePass, with its own inline HZB SSR blended
// in log space over the reflection capture cubemaps. We clone each matched water pipeline twice:
//   1. PatchGbuf: write the wave normal's mirror direction and reversed depth. For an unexamined variant
//      keep its cubemap lookup direction. Known shaders also store a relative depth gap. Preserve the original discard
//      and coverage.
//   2. PatchReflect: add t0, space99. A traced hit uses relit material detail. Capture comparisons
//      can add four depth-checked samples. Escaped rays use the environment capture. An unavailable trace
//      keeps SSR. Near contact, blend the completed colour with the unrefracted scene under the surface.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "common/dxc.hpp"

namespace ff7rt::water_patch {

// Register space for our injected ByteAddressBuffer WaterReflect SRV (t0, space99).
constexpr uint32_t kReflectSrvRegister = 0;
constexpr uint32_t kReflectSrvSpace = 99;

// Quick container check (before any disassembly): TranslucentBasePass water with inline HZB SSR + ReflectionCubemaps.
bool IsWaterReflectionPS(const void* code, size_t size);

// Both clones from a single disassembly and parse. Each patch starts from the original instructions.
bool PatchPair(const ff7r::Dxc& dxc, const void* code, size_t size, std::vector<uint8_t>* gbuf,
               std::vector<uint8_t>* reflect, std::string* why);

// Each variant on its own for offline checks.
bool PatchGbuf(const ff7r::Dxc& dxc, const void* code, size_t size, std::vector<uint8_t>* patched, std::string* why);
bool PatchReflect(const ff7r::Dxc& dxc, const void* code, size_t size, std::vector<uint8_t>* patched, std::string* why);

}  // namespace ff7rt::water_patch
