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

#include "common/dxc.hpp"

namespace ff7rt {

// kMasked: the depth prepass of the environment's masked batches (docs/recon.md "Masked surfaces"), where the masks
// are bound: its mesh shader reads the batched meshlets like the base pass's, its pixel shader one mask per material.
// kAlbedo (stage 4): not a pass of its own but what our albedo capture reads at a base pass dispatch whose pixel shader
// binds the materials (docs/plan.md, stage 4): ClassifyPass never returns it; a base pass pipeline takes it when
// MatchesAlbedo says so.
// kShadowMesh: the environment's shadow depth mesh passes (docs/plan.md, "The environment's casters out of view"): they
// draw a batch like the base pass's (from entry 0, the entry's group its element as it is) with the same meshlet,
// index and position arrays, so a group no base pass draws is decoded there; texture coordinates only in some.
enum class PassKind : uint8_t { kNone = 0, kCulling, kLod, kMeshlet, kBase, kMasked, kAlbedo, kShadowMesh };
constexpr int kPassKinds = 8;

const char* PassName(PassKind kind);

// One resource a pass kind reads: a typed buffer (return type), a structured buffer (stride) or a texture.
struct PassResource {
  const char* name;
  uint32_t reg, space;
  uint32_t type;           // D3D_SHADER_INPUT_TYPE
  uint32_t return_type;    // typed buffers: D3D_RESOURCE_RETURN_TYPE, else 0
  uint32_t stride;         // structured buffers, else 0
  bool array;              // one element per rendering group, unbounded
  uint32_t dimension = 1;  // D3D_SRV_DIMENSION: 1 a buffer, 4 a 2D texture
  bool pixel = false;      // declared by the pipeline's pixel shader (the others by its mesh or compute shader)
  bool optional = false;   // the kind matches without it (kShadowMesh's texture coordinates)
};

// The resources of a kind in the order our survey and copy root signatures take them (one descriptor table each):
// the work list first, then the per-group arrays our copies take (the control points first, survey::ArrayCount after
// them), then (base pass) the arrays only the decode reads (the UVs).
const PassResource* PassResources(PassKind kind, size_t* count);

// The index of the control points among PassResources(kind): the first copyable array.
uint32_t FirstArrayResource(PassKind kind);

// A shadow mesh pass's own layout, from its mesh shader: the register of its MassiveEnvironmentCullingGroups (b2, or
// b3 in the deforming variant) and whether it binds the texture coordinates. False when not found.
bool ShadowMeshLayout(const ff7r::Dxc& reflection, const void* code, size_t size, uint32_t* groups_register,
                      bool* texcoords);

// Classifies a mesh or compute shader container. `why` says what differed when the entry names say it is one of the
// kinds but a declaration does not match.
// The count of the groups in a batch, drawn or not. The pass over its control points, just before the culling pass, has
// it in NumMassiveEnvironmentData: the points, the groups, 1 << 20 and the batch's index. The culling pass declares
// that constant too, elsewhere, and never has it filled; but the game writes one block of constants for both, and what
// the pass before put there is still in it: in one of the kHeldRows rows from kHeldFrom on (the shadow views' has its
// own), known by the last two words.
constexpr uint32_t kHeldFrom = 432, kHeldRows = 5, kHeldMark = 1u << 20;
// And in the pixel shader's $Globals of a base pass (kAlbedo's, checked by MatchesAlbedo): one less than it. The LOD
// and meshlet passes have no such count: they work on the batch of the culling pass before them, by the index at these
// offsets of theirs.
constexpr uint32_t kBaseLastGroupAt = 32, kChainBatchAt = 412, kMeshletBatchAt = 416;

PassKind ClassifyPass(const ff7r::Dxc& reflection, const void* code, size_t size, std::string* why);

// Whether a pipeline's pixel shader declares the kind's pixel shader resources (kMasked: the masks).
bool MatchesPixelShader(const ff7r::Dxc& reflection, PassKind kind, const void* code, size_t size, std::string* why);

// Whether a base pass pipeline's mesh and pixel shaders declare what the albedo capture reads (kAlbedo): its mesh
// shader the batch, the control points and the groups' first textures, its pixel shader the material tables and
// their clamps.
bool MatchesAlbedo(const ff7r::Dxc& reflection, const void* mesh_code, size_t mesh_size, const void* pixel_code,
                   size_t pixel_size, std::string* why);

// A local light's draw (stage 5's lamps, docs/plan.md, "Lamps"; docs/recon.md, "The game's lights"): its pixel shader
// declares a LightAttenuationTexture and DeferredLightUniforms with lamps::kUniformMembers at their offsets, and its
// vertex shader is no full-screen rectangle (the sun's binds DrawRectangleParameters). `uniforms` gets the constant
// buffer's register. False, with what differed in why.
bool MatchesLocalLight(const ff7r::Dxc& reflection, const void* vs_code, size_t vs_size, const void* ps_code,
                       size_t ps_size, ff7r::Binding* uniforms, std::string* why);

// The members of the game's View our code reads (view_layout.h), one bit each.
enum ViewMember : uint32_t {
  kViewClipToTranslatedWorld = 1u << 0,
  kViewTranslatedWorldCameraOrigin = 1u << 1,
  kViewPreViewTranslation = 1u << 2,
  kViewRectMin = 1u << 3,
  kViewSizeAndInvSize = 1u << 4,
  kViewStateFrameIndex = 1u << 5,
  kViewTemporalAAJitter = 1u << 8,  // build 58: the reflections' own motion (the game's motion vectors are unjittered)
  kViewTemporalSamplerBias = 1u << 11,  // .w scales the visible foliage gradients
  kViewAllMembers = ((1u << 6) - 1) | kViewTemporalAAJitter | kViewTemporalSamplerBias,
  kViewPreExposure = 1u << 6,            // stage 5: SampleGI's View, read on the CPU for our ambient light
  kViewTranslatedWorldToClip = 1u << 7,  // stage 5's lamps: SampleGI's View, its frustum read on the CPU
  kViewCameraCut = 1u << 9,              // SampleGI's View, read on the CPU: a camera cut's first frame
  kViewSunScale = 1u << 10,  // the sun's light pixel shader's: what the game scales its sun by (sun_scale.hlsli)
  kViewMist = 1u << 12,      // its fog pass's: where a point of the view lies in its volume of mist (mist.hlsl)
};
// Whether a game shader's View constant buffer holds `members` at view_layout.h's offsets (one parse). False, with
// the first that is missing or elsewhere in why.
bool ViewLayoutMatches(const ff7r::Dxc& reflection, const void* code, size_t size, uint32_t members, std::string* why);

}  // namespace ff7rt
