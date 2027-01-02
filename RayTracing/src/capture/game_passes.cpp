// SPDX-License-Identifier: MIT

#include "capture/game_passes.hpp"

#include <d3dcommon.h>

#include <iterator>
#include <string_view>

#include "gpu/view_layout.h"
#include "lamps/lamps.hpp"

namespace ff7rt {
namespace {

constexpr uint32_t kTyped = D3D_SIT_TEXTURE, kStructured = D3D_SIT_STRUCTURED;
constexpr uint32_t kUint = D3D_RETURN_TYPE_UINT, kFloat = D3D_RETURN_TYPE_FLOAT;
constexpr uint32_t kTexture2D = D3D_SRV_DIMENSION_TEXTURE2D;

// Registers, types and strides as the captured shaders declare them (Kalm chain 2570/2600/2622, base pass 11450;
// the integer buffers are Buffer<uint>, which RenderDoc's disassembly prints as int).
constexpr PassResource kCulling[] = {
    {"NumCulledControlPointsSRV", 0, 0, kTyped, kUint, 0, false},
    {"CulledControlPointsSRV", 1, 0, kTyped, kUint, 0, false},
    {"ControlPointsSRVs", 0, 2, kStructured, 0, 32, true},
    {"PrimitiveInfosSRVs", 0, 3, kStructured, 0, 144, true},
    {"MeshInfosSRVs", 0, 4, kStructured, 0, 112, true},
    {"CurrentMeshMipIndicesSRVs", 0, 6, kTyped, kUint, 0, true},
};
constexpr PassResource kLod[] = {
    {"RearrangedIndirectDispatchInstanceCountSRV", 0, 0, kTyped, kUint, 0, false},
    {"BatchedNodesSRV", 1, 0, kStructured, 0, 16, false},
    {"ControlPointsSRVs", 0, 2, kStructured, 0, 32, true},
    {"MeshletLODGroupsSRVs", 0, 8, kStructured, 0, 64, true},
    {"MeshletLODHierarchyNodesSRVs", 0, 10, kStructured, 0, 416, true},
};
constexpr PassResource kMeshlet[] = {
    {"RearrangedIndirectDispatchInstanceCountSRV", 1, 0, kTyped, kUint, 0, false},
    {"BatchedNodesSRV", 2, 0, kStructured, 0, 16, false},
    {"ControlPointsSRVs", 0, 2, kStructured, 0, 32, true},
    {"CullDataSRVs", 0, 7, kStructured, 0, 68, true},
    {"MeshletGroupIndicesSRVs", 0, 9, kStructured, 0, 4, true},
};
constexpr PassResource kBase[] = {
    {"BatchedMeshletsSRV", 0, 0, kTyped, kUint, 0, false},
    {"BatchedMeshletsOffset0", 1, 0, kTyped, kUint, 0, false},
    {"RearrangedIndirectDispatchMeshInstanceCountSRV", 2, 0, kTyped, kUint, 0, false},
    {"ControlPointsSRVs", 0, 1, kStructured, 0, 32, true},
    {"MeshletsSRVs", 0, 3, kStructured, 0, 16, true},
    {"UniqueVertexIndicesSRVs", 0, 4, kTyped, kUint, 0, true},
    {"PrimitiveIndicesSRVs", 0, 5, kTyped, kUint, 0, true},
    {"PositionsSRVs", 0, 6, kTyped, kFloat, 0, true},
    // Read by the decode alone (not copied; after the copyable arrays): R16G16_FLOAT views, Buffer<half2> in the game.
    {"TexcoordsSRVs", 0, 7, kTyped, kFloat, 0, true},
};
// The environment's shadow depth mesh passes (Kalm 8211, 8631, 8892; the cruise ship's 11010, 11270, 11400): the
// batch (no offset table: from entry 0), the groups' control points and the arrays the decode reads, at the base
// pass's registers; the texture coordinates only in the masked and deforming variants.
constexpr PassResource kShadowMesh[] = {
    {"BatchedMeshletsSRV", 0, 0, kTyped, kUint, 0, false},
    {"RearrangedIndirectDispatchMeshInstanceCountSRV", 1, 0, kTyped, kUint, 0, false},
    {"ControlPointsSRVs", 0, 1, kStructured, 0, 32, true},
    {"MeshletsSRVs", 0, 3, kStructured, 0, 16, true},
    {"UniqueVertexIndicesSRVs", 0, 4, kTyped, kUint, 0, true},
    {"PrimitiveIndicesSRVs", 0, 5, kTyped, kUint, 0, true},
    {"PositionsSRVs", 0, 6, kTyped, kFloat, 0, true},
    {"TexcoordsSRVs", 0, 7, kTyped, kFloat, 0, true, 1, false, true},
};
// The masked prepass (MainInPrePass, Kalm 4513-4582): the batch it draws, the groups' control points, and in its pixel
// shader one mask per material (Texture2D, the group's first slot in MassiveEnvironmentCullingGroups b2).
constexpr PassResource kMasked[] = {
    {"BatchedMeshletsSRV", 0, 0, kTyped, kUint, 0, false},
    {"BatchedMeshletsOffset0", 1, 0, kTyped, kUint, 0, false},
    {"RearrangedIndirectDispatchMeshInstanceCountSRV", 2, 0, kTyped, kUint, 0, false},
    {"ControlPointsSRVs", 0, 1, kStructured, 0, 32, true},
    {"MaterialTextures", 0, 21, kTyped, kFloat, 0, true, kTexture2D, true},
};
// The albedo capture at a base pass dispatch (stage 4; Kalm 11650's pixel shader bb732bbe): the batch and the groups'
// control points as the base pass's mesh shader reads them, and its pixel shader's material records (112 bytes: texture
// indices at +0 the base colour and +4 metallic) and textures, one table each for the dispatch's own batch.
constexpr PassResource kAlbedo[] = {
    {"BatchedMeshletsSRV", 0, 0, kTyped, kUint, 0, false},
    {"BatchedMeshletsOffset0", 1, 0, kTyped, kUint, 0, false},
    {"RearrangedIndirectDispatchMeshInstanceCountSRV", 2, 0, kTyped, kUint, 0, false},
    {"ControlPointsSRVs", 0, 1, kStructured, 0, 32, true},
    {"MaterialTextures", 0, 21, kTyped, kFloat, 0, true, kTexture2D, true},
    {"MaterialInfosSRVs", 0, 22, kStructured, 0, 112, true, 1, true},
};

struct Constant {
  const char* buffer;
  uint32_t reg;
  const char* variable;
  uint32_t offset;
  bool pixel = false;  // the pixel shader's (the others the mesh or compute shader's)
};

constexpr Constant kCullingConstants[] = {
    {"$Globals", 0, "BatchableCountsParameters", 400},
    {"MassiveEnvironmentCullingGroups", 2, "MassiveEnvironmentCullingGroups_RenderDataPositions", 4096}};
constexpr Constant kLodConstants[] = {{"$Globals", 0, "BatchableCountsParameters", 400}};
constexpr Constant kMeshletConstants[] = {{"$Globals", 0, "BatchableCountsParameters", 416}};
constexpr Constant kBaseConstants[] = {
    {"$Globals", 0, "MassiveEnvironmentOrigin", 0},
    {"$Globals", 0, "MassiveEnvironmentCounts", 400},
    {"View", 1, "View_TranslatedWorldToClip", 0},
    {"View", 1, "View_ClipToTranslatedWorld", FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD},
    {"View", 1, "View_WorldCameraOrigin", 1200},
    {"View", 1, "View_TranslatedWorldCameraOrigin", FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN},
    {"View", 1, "View_PreViewTranslation", FF7RT_VIEW_PRE_VIEW_TRANSLATION},
    {"View", 1, "View_ViewRectMin", FF7RT_VIEW_RECT_MIN},
    {"View", 1, "View_ViewSizeAndInvSize", FF7RT_VIEW_SIZE_AND_INV_SIZE},
    {"View", 1, "View_StateFrameIndex", FF7RT_VIEW_STATE_FRAME_INDEX},
    {"MassiveEnvironmentRenderingGroups", 2, "MassiveEnvironmentRenderingGroups_RenderDataPositions", 0},
};
constexpr Constant kMaskedConstants[] = {
    {"$Globals", 0, "MassiveEnvironmentCounts", 400},
    {"MassiveEnvironmentCullingGroups", 2, "MassiveEnvironmentCullingGroups_RenderDataCounters", 0},
};
// The culling groups' buffer is at b2, or b3 in the deforming variant (kAnyRegister; ShadowMeshLayout finds it).
constexpr uint32_t kAnyRegister = 0xFFFFFFFFu;
constexpr Constant kShadowMeshConstants[] = {
    {"$Globals", 0, "MassiveEnvironmentCounts", 432},
    {"ShadowDepthPass", kAnyRegister, "PrePadding_ShadowDepthPass_0", 0},
    {"MassiveEnvironmentCullingGroups", kAnyRegister, "MassiveEnvironmentCullingGroups_RenderDataPositions", 4096},
};
constexpr Constant kAlbedoConstants[] = {
    {"$Globals", 0, "MassiveEnvironmentCounts", 400},
    {"MassiveEnvironmentRenderingGroups", 2, "MassiveEnvironmentRenderingGroups_RenderDataOffsets", 2048},
    {"$Globals", 0, "BatchedCounterLimits", 32, true},  // .x the groups, .z the first textures: the clamps
};

struct Kind {
  PassKind kind;
  const char* signature;  // a resource only this kind declares
  const PassResource* resources;
  size_t resource_count;
  const Constant* constants;
  size_t constant_count;
  bool classified = true;  // false: never returned by ClassifyPass (kAlbedo)
};

constexpr Kind kKinds[] = {
    {PassKind::kCulling, "NumCulledControlPointsSRV", kCulling, std::size(kCulling), kCullingConstants,
     std::size(kCullingConstants)},
    {PassKind::kLod, "MeshletLODHierarchyNodesSRVs", kLod, std::size(kLod), kLodConstants, std::size(kLodConstants)},
    {PassKind::kMeshlet, "MeshletGroupIndicesSRVs", kMeshlet, std::size(kMeshlet), kMeshletConstants,
     std::size(kMeshletConstants)},
    {PassKind::kBase, "BatchedMeshletsOffset0", kBase, std::size(kBase), kBaseConstants, std::size(kBaseConstants)},
    {PassKind::kMasked, "BatchedMeshletsOffset0", kMasked, std::size(kMasked), kMaskedConstants,
     std::size(kMaskedConstants)},
    {PassKind::kAlbedo, "BatchedMeshletsOffset0", kAlbedo, std::size(kAlbedo), kAlbedoConstants,
     std::size(kAlbedoConstants), false},
    {PassKind::kShadowMesh, "RearrangedIndirectDispatchMeshInstanceCountSRV", kShadowMesh, std::size(kShadowMesh),
     kShadowMeshConstants, std::size(kShadowMeshConstants)},
};

// The resources of one stage (`pixel` or not) and, for the mesh or compute shader, the constants.
bool Matches(const ff7r::Dxc& reflection, const void* code, size_t size, const Kind& kind, bool pixel,
             std::string* why) {
  for (size_t i = 0; i < kind.resource_count; ++i) {
    const PassResource& want = kind.resources[i];
    if (want.pixel != pixel) continue;
    ff7r::ResourceInfo got;
    if (!reflection.DescribeResource(code, size, want.name, &got)) {
      if (want.optional) continue;
      *why = std::string(want.name) + " missing";
      return false;
    }
    const bool view = got.type == want.type && got.dimension == want.dimension &&
                      (want.type != kTyped || got.return_type == want.return_type) &&
                      (want.type != kStructured || got.stride == want.stride);
    if (got.binding.reg != want.reg || got.binding.space != want.space || !view || (got.count == 0) != want.array) {
      *why = std::string(want.name) + " at t" + std::to_string(got.binding.reg) + " space" +
             std::to_string(got.binding.space) + ", type " + std::to_string(got.type) + ", return " +
             std::to_string(got.return_type) + ", stride " + std::to_string(got.stride) + ", count " +
             std::to_string(got.count);
      return false;
    }
  }
  for (size_t i = 0; i < kind.constant_count; ++i) {
    const Constant& want = kind.constants[i];
    if (want.pixel != pixel) continue;
    ff7r::Binding cb;
    uint32_t offset = 0;
    if (!reflection.FindConstant(code, size, want.buffer, want.variable, &cb, &offset) ||
        (want.reg != kAnyRegister && cb.reg != want.reg) || cb.space != 0 || offset != want.offset) {
      *why = std::string(want.variable) + " not at " + want.buffer +
             (want.reg != kAnyRegister ? " b" + std::to_string(want.reg) : std::string()) + " +" +
             std::to_string(want.offset);
      return false;
    }
  }
  return true;
}

}  // namespace

const char* PassName(PassKind kind) {
  switch (kind) {
    case PassKind::kCulling:
      return "culling";
    case PassKind::kLod:
      return "LOD";
    case PassKind::kMeshlet:
      return "meshlet";
    case PassKind::kBase:
      return "base";
    case PassKind::kMasked:
      return "masked prepass";
    case PassKind::kAlbedo:
      return "albedo";
    case PassKind::kShadowMesh:
      return "shadow mesh";
    default:
      return "none";
  }
}

uint32_t FirstArrayResource(PassKind kind) {
  size_t count = 0;
  const PassResource* resources = PassResources(kind, &count);
  for (size_t i = 0; i < count; ++i)
    if (std::string_view(resources[i].name) == "ControlPointsSRVs") return static_cast<uint32_t>(i);
  return 0;
}

bool ShadowMeshLayout(const ff7r::Dxc& reflection, const void* code, size_t size, uint32_t* groups_register,
                      bool* texcoords) {
  ff7r::Binding cb;
  uint32_t offset = 0;
  if (!reflection.FindConstant(code, size, "MassiveEnvironmentCullingGroups",
                               "MassiveEnvironmentCullingGroups_RenderDataPositions", &cb, &offset))
    return false;
  *groups_register = cb.reg;
  ff7r::ResourceInfo info;
  *texcoords = reflection.DescribeResource(code, size, "TexcoordsSRVs", &info);
  return true;
}

const PassResource* PassResources(PassKind kind, size_t* count) {
  for (const Kind& k : kKinds) {
    if (k.kind == kind) {
      *count = k.resource_count;
      return k.resources;
    }
  }
  *count = 0;
  return nullptr;
}

PassKind ClassifyPass(const ff7r::Dxc& reflection, const void* code, size_t size, std::string* why) {
  why->clear();
  // Several kinds share a signature (the base pass and the masked prepass): the first that matches; else why the
  // first did not.
  std::string first_why;
  for (const Kind& kind : kKinds) {
    if (!kind.classified) continue;
    ff7r::ResourceInfo signature;
    if (!reflection.DescribeResource(code, size, kind.signature, &signature)) continue;
    std::string reason;
    if (Matches(reflection, code, size, kind, false, &reason)) return kind.kind;
    if (first_why.empty()) first_why = std::string(PassName(kind.kind)) + " pass, but " + reason;
  }
  *why = first_why;
  return PassKind::kNone;
}

bool MatchesLocalLight(const ff7r::Dxc& reflection, const void* vs_code, size_t vs_size, const void* ps_code,
                       size_t ps_size, ff7r::Binding* uniforms, std::string* why) {
  if (vs_code == nullptr || ps_code == nullptr) {
    *why = "a shader is missing";
    return false;
  }
  ff7r::ResourceInfo rectangle, attenuation;
  if (reflection.DescribeResource(vs_code, vs_size, "DrawRectangleParameters", &rectangle)) {
    *why = "a full-screen rectangle (the sun's draw)";
    return false;
  }
  if (!reflection.DescribeResource(ps_code, ps_size, "LightAttenuationTexture", &attenuation)) {
    *why = "no LightAttenuationTexture";
    return false;
  }
  const char* names[lamps::kUniformMemberCount];
  for (size_t i = 0; i < lamps::kUniformMemberCount; ++i) names[i] = lamps::kUniformMembers[i].name;
  uint32_t offsets[lamps::kUniformMemberCount] = {};
  if (!reflection.FindConstants(ps_code, ps_size, "DeferredLightUniforms", names, lamps::kUniformMemberCount, uniforms,
                                offsets)) {
    *why = "no DeferredLightUniforms with the members our lamps read";
    return false;
  }
  for (size_t i = 0; i < lamps::kUniformMemberCount; ++i)
    if (offsets[i] != lamps::kUniformMembers[i].offset) {
      *why = std::string(names[i]) + " at +" + std::to_string(offsets[i]) + ", not +" +
             std::to_string(lamps::kUniformMembers[i].offset);
      return false;
    }
  return true;
}

bool ViewLayoutMatches(const ff7r::Dxc& reflection, const void* code, size_t size, uint32_t members, std::string* why) {
  static constexpr struct {
    uint32_t bit;
    const char* name;
    uint32_t offset;
  } kMembers[] = {
      {kViewClipToTranslatedWorld, "View_ClipToTranslatedWorld", FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD},
      {kViewTranslatedWorldCameraOrigin, "View_TranslatedWorldCameraOrigin", FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN},
      {kViewPreViewTranslation, "View_PreViewTranslation", FF7RT_VIEW_PRE_VIEW_TRANSLATION},
      {kViewRectMin, "View_ViewRectMin", FF7RT_VIEW_RECT_MIN},
      {kViewSizeAndInvSize, "View_ViewSizeAndInvSize", FF7RT_VIEW_SIZE_AND_INV_SIZE},
      {kViewStateFrameIndex, "View_StateFrameIndex", FF7RT_VIEW_STATE_FRAME_INDEX},
      {kViewTemporalSamplerBias, "View_TemporalSamplerBias", FF7RT_VIEW_TEMPORAL_SAMPLER_BIAS},
      {kViewTemporalAAJitter, "View_TemporalAAJitter", FF7RT_VIEW_TEMPORAL_AA_JITTER},
      {kViewPreExposure, "View_PreExposure", FF7RT_VIEW_PRE_EXPOSURE},
      {kViewTranslatedWorldToClip, "View_TranslatedWorldToClip", FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP},
      {kViewCameraCut, "View_CameraCut", FF7RT_VIEW_CAMERA_CUT},
      {kViewSunScale, "View_WorldCameraOrigin", FF7RT_VIEW_WORLD_CAMERA_ORIGIN},
      {kViewSunScale, "View_LightModifierDirectionalLight", FF7RT_VIEW_SUN_MODIFIER},
      {kViewSunScale, "View_NumberOfFogContext", FF7RT_VIEW_FOG_CONTEXTS},
      {kViewSunScale, "View_FogContextRegionContext", FF7RT_VIEW_FOG_REGIONS},
      {kViewSunScale, "View_FogContextLightContext", FF7RT_VIEW_FOG_LIGHTS},
      {kViewMist, "View_VolumetricFogGridSize", FF7RT_VIEW_MIST_GRID},
      {kViewMist, "View_VolumetricFogGridZParameter", FF7RT_VIEW_MIST_DEPTHS},
      {kViewMist, "View_VolumetricFogGridCoordinateSolver", FF7RT_VIEW_MIST_SCALE},
      {kViewMist, "View_VolumetricFogGridCoordinateMinimum", FF7RT_VIEW_MIST_LEAST},
      {kViewMist, "View_VolumetricFogGridCoordinateMaximum", FF7RT_VIEW_MIST_MOST},
  };
  const char* names[std::size(kMembers)];
  uint32_t wanted[std::size(kMembers)];
  size_t count = 0;
  for (const auto& m : kMembers) {
    if ((members & m.bit) == 0) continue;
    names[count] = m.name;
    wanted[count++] = m.offset;
  }
  uint32_t offsets[std::size(kMembers)] = {};
  ff7r::Binding cb;
  if (!reflection.FindConstants(code, size, "View", names, count, &cb, offsets)) {
    // Which one: one parse each, only when it fails.
    for (size_t i = 0; i < count; ++i)
      if (!reflection.FindConstant(code, size, "View", names[i], &cb, &offsets[i])) {
        *why = std::string(names[i]) + " is not in its View";
        return false;
      }
    *why = "its View could not be reflected";
    return false;
  }
  for (size_t i = 0; i < count; ++i)
    if (offsets[i] != wanted[i]) {
      *why = std::string(names[i]) + " at View +" + std::to_string(offsets[i]) + ", not +" + std::to_string(wanted[i]);
      return false;
    }
  return true;
}

bool MatchesPixelShader(const ff7r::Dxc& reflection, PassKind kind, const void* code, size_t size, std::string* why) {
  for (const Kind& k : kKinds) {
    if (k.kind != kind) continue;
    // The opaque prepass's pixel shader reads no masks (it writes the depth and the meshlet's ID alone).
    return Matches(reflection, code, size, k, true, why);
  }
  *why = "no such kind";
  return false;
}

bool MatchesAlbedo(const ff7r::Dxc& reflection, const void* mesh_code, size_t mesh_size, const void* pixel_code,
                   size_t pixel_size, std::string* why) {
  for (const Kind& k : kKinds) {
    if (k.kind != PassKind::kAlbedo) continue;
    std::string reason;
    if (!Matches(reflection, mesh_code, mesh_size, k, false, &reason)) {
      *why = "its mesh shader: " + reason;
      return false;
    }
    if (!Matches(reflection, pixel_code, pixel_size, k, true, &reason)) {
      *why = "its pixel shader: " + reason;
      return false;
    }
    return true;
  }
  *why = "no such kind";
  return false;
}

}  // namespace ff7rt
