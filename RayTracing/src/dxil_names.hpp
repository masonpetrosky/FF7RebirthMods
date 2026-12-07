// Resource names in DXIL containers. LLVM bitcode writes a string's characters as 8-bit fields that start at any bit,
// so a plain byte search misses most names (in this game's environment, LOD, culling and GPU-scene shaders all of
// them: shifts 1-7). From the Vegetation and Hair Fix (FF7RebirthMods, VegetationAndHairFix/src/dxil_patcher.cpp).
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <string_view>

namespace ff7rt {

// True when `name` occurs in the container at any bit offset.
bool ContainsName(const void* code, size_t size, std::string_view name);

// The plain byte search (what NPC Motion uses), kept for comparisons.
bool ContainsBytes(const void* code, size_t size, std::string_view text);

}  // namespace ff7rt
