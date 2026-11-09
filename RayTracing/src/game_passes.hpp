// The game's environment passes the capture reads through (docs/recon.md, "How the passes number the groups"): the
// culling, LOD and meshlet passes of each view's culling chain and the base pass's mesh shader. A pipeline is one of
// them only when its shader declares every resource our passes read at the same register and space, with the same
// view type, return type or structure stride, and the constants at the same offsets: our survey and copy passes
// (game_survey.hlsl) repeat exactly these declarations, so they read the game's descriptors as the game's shader does.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "shader_reflection.hpp"

namespace ff7rt {

enum class PassKind : uint8_t { kNone = 0, kCulling, kLod, kMeshlet, kBase };
constexpr int kPassKinds = 5;

const char* PassName(PassKind kind);

// One resource a pass kind reads: a typed buffer (return type), a structured buffer (stride) or a texture.
struct PassResource {
  const char* name;
  uint32_t reg, space;
  uint32_t type;         // D3D_SHADER_INPUT_TYPE
  uint32_t return_type;  // typed buffers: D3D_RESOURCE_RETURN_TYPE, else 0
  uint32_t stride;       // structured buffers, else 0
  bool array;            // one element per rendering group, unbounded
};

// The resources of a kind in the order our survey and copy root signatures take them (one descriptor table each):
// the work list first, then the per-group arrays our copies take (the control points first, survey::ArrayCount after
// them), then (base pass) the arrays only the decode reads (the UVs).
const PassResource* PassResources(PassKind kind, size_t* count);

// The index of the control points among PassResources(kind): the first copyable array.
uint32_t FirstArrayResource(PassKind kind);

// Classifies a shader container. `why` says what differed when the entry names say it is one of the four kinds but
// a declaration does not match.
PassKind ClassifyPass(const ShaderReflection& reflection, const void* code, size_t size, std::string* why);

}  // namespace ff7rt
