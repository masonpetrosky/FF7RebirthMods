// Shader cache and option generations are synchronized together in shader_cache.cpp.
// SPDX-License-Identifier: MIT
#pragma once
#include "runtime.hpp"

namespace vegfix::runtime {
struct PatchRequest {
  PatchOptions options;
  uint64_t generation;
};

std::string HashName(uint32_t hash);
bool KnownUnpatchable(uint32_t hash);
bool ChangeOptions(Group group, const PatchOptions& options);
PatchRequest CurrentOptions(Group group);
ShaderCode GetPatchedShader(uint32_t hash, const void* code, size_t size, Group group, const PatchOptions& options,
                            uint64_t generation);
ShaderCode GetLayerShader(uint32_t hash, const void* code, size_t size);
FogView InspectFog(const void* code, size_t size);
}  // namespace vegfix::runtime
