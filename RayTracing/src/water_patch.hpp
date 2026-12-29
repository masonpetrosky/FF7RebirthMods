// Ray-traced water reflections (TranslucentBasePass pixel shaders with inline HZB SSR):
// FF7 Rebirth renders water after the deferred composite, in TranslucentBasePass, with its own inline HZB SSR blended
// in log space over the reflection capture cubemaps. We clone each matched water pipeline twice:
//   1. PatchGbuf: replaces SV_Target0 with the water's world-space reflection vector R (from its first
//   ReflectionCubemaps
//      SampleLevel) and SV_Target1.x with SV_Position.z (reversed-Z depth), keeping all wave normal maps and discard().
//   2. PatchReflect: adds a ByteAddressBuffer SRV at t0, space99 (WaterReflect). Geometry hits supply
//      the traced reflection. Escaped rays use the environment capture. Only an unavailable trace keeps SSR.
//      Diagnostic captures can restore the old depth-checked screen colour and SSR fallback independently.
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
