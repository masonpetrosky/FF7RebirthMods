// The game's character and GPU scene draw pipelines (draw_pipelines.hpp).
// SPDX-License-Identifier: MIT

#include "draw_pipelines.hpp"

#include <cstring>

#include "dxil_names.hpp"
#include "game_passes.hpp"

namespace ff7rt {

using namespace reshade::api;

namespace {

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

uint32_t FormatBytes(format f) {
  switch (f) {
    case format::r32g32b32a32_float: case format::r32g32b32a32_uint: case format::r32g32b32a32_sint: return 16;
    case format::r32g32b32_float: case format::r32g32b32_uint: case format::r32g32b32_sint: return 12;
    case format::r32g32_float: case format::r32g32_uint: case format::r32g32_sint: case format::r16g16b16a16_float:
    case format::r16g16b16a16_unorm: case format::r16g16b16a16_snorm: case format::r16g16b16a16_uint:
    case format::r16g16b16a16_sint: return 8;
    case format::r16g16_float: case format::r16g16_unorm: case format::r16g16_snorm: case format::r16g16_uint:
    case format::r16g16_sint: case format::r8g8b8a8_unorm: case format::r8g8b8a8_snorm: case format::r8g8b8a8_uint:
    case format::r8g8b8a8_sint: case format::r10g10b10a2_unorm: case format::r10g10b10a2_uint:
    case format::b8g8r8a8_unorm: case format::r32_float: case format::r32_uint: case format::r32_sint: return 4;
    default: return 0;
  }
}

}  // namespace

DrawShader ClassifyDrawShader(const void* code, size_t size) {
  DrawShader shader;
  shader.shadow_depth = ContainsName(code, size, "ShadowDepthPass");
  if (ContainsName(code, size, "BoneMatrices"))
    shader.draw = Draw::skinned;
  else if (ContainsName(code, size, "View_PrimitiveSceneData"))
    shader.draw = Draw::gpu_scene;
  return shader;
}

DrawLayout DrawLayoutOf(const ff7r::Dxc& reflection, Draw draw, uint32_t count, const pipeline_subobject* subobjects,
                        std::string* why) {
  DrawLayout l;
  const shader_desc* vs = nullptr;
  const shader_desc* ps = nullptr;
  const input_element* elements = nullptr;
  uint32_t element_count = 0;
  for (uint32_t i = 0; i < count; ++i) {
    if (subobjects[i].type == pipeline_subobject_type::vertex_shader) vs = Shader(subobjects[i]);
    if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
    if (subobjects[i].type == pipeline_subobject_type::input_layout) {
      elements = static_cast<const input_element*>(subobjects[i].data);
      element_count = subobjects[i].count;
    }
  }
  if (vs == nullptr || elements == nullptr) {
    *why = vs == nullptr ? "no vertex shader" : "no input layout";
    return l;
  }
  uint32_t next[16] = {};
  for (uint32_t i = 0; i < element_count; ++i) {
    const input_element& e = elements[i];
    if (e.buffer_binding >= 16) continue;
    const uint32_t offset = e.offset == 0xFFFFFFFFu ? next[e.buffer_binding] : e.offset;  // append aligned
    next[e.buffer_binding] = offset + FormatBytes(e.format);
    if (e.semantic == nullptr || _stricmp(e.semantic, "ATTRIBUTE") != 0) continue;
    switch (e.semantic_index) {
      case 0:
        if (e.format == format::r32g32b32_float && offset == 0) l.pos_slot = e.buffer_binding;
        break;
      case 3:
        if (e.format == format::r8g8b8a8_uint) l.skin_slot = e.buffer_binding, l.index_at = offset;
        break;
      case 4:
        if (e.format == format::r8g8b8a8_unorm) l.weight_at = offset;
        break;
      case 5:
        if (e.format == format::r16g16_float) l.uv_slot = e.buffer_binding, l.uv_at = offset;
        break;
      case 14:
        if (e.format == format::r8g8b8a8_uint) l.extra_index_at = offset;
        break;
      case 15:
        if (e.format == format::r8g8b8a8_unorm) l.extra_weight_at = offset;
        break;
      case 13:  // the GPU scene's primitive IDs, a stream per instance
        if (e.format == format::r32_uint && e.instance_step_rate != 0) l.id_slot = e.buffer_binding, l.id_offset = offset;
        break;
      case 1:  // ... at ATTRIBUTE1 in the shadow passes' position-only vertex shader (a tangent elsewhere)
        if (e.format == format::r32_uint && e.instance_step_rate != 0 && l.id_slot == 0xFF)
          l.id_slot = e.buffer_binding, l.id_offset = offset;
        break;
      default:
        break;
    }
  }
  // Four influences: the extra ones alias the first.
  if (l.extra_index_at == l.index_at || l.extra_weight_at == l.weight_at) l.extra_index_at = l.extra_weight_at = 0xFF;
  // One parse of the shader for all the names (pipelines are created while the game runs).
  const char* names[3] = {draw == Draw::skinned ? "BoneMatrices" : "View_PrimitiveSceneData", "View", "Primitive"};
  ff7r::ResourceInfo infos[3];
  if (!reflection.DescribeResources(vs->code, vs->code_size, names, draw == Draw::skinned ? 3 : 2, infos)) {
    *why = draw == Draw::skinned ? "its vertex shader declares no BoneMatrices, View or Primitive"
                                 : "its vertex shader declares no View_PrimitiveSceneData or View";
    return l;
  }
  l.srv = infos[0].binding;
  l.view = infos[1].binding;
  if (draw == Draw::skinned) l.primitive = infos[2].binding;
  // The View members read where it is bound: its translation (draw_geometry.hlsl) and frame (ViewIdentityOf).
  if (!ViewLayoutMatches(reflection, vs->code, vs->code_size, kViewPreViewTranslation | kViewStateFrameIndex, why))
    return l;
  // A masked material's mask, used when the game's shadow pass cuts this section out (RecordDraw).
  if (ps != nullptr && ContainsName(ps->code, ps->code_size, "Material_Texture2D_5")) {
    ff7r::ResourceInfo mask;
    if (reflection.DescribeResource(ps->code, ps->code_size, "Material_Texture2D_5", &mask)) l.mask = mask.binding;
  }
  l.ok = l.pos_slot != 0xFF && (draw == Draw::skinned ? l.skin_slot != 0xFF && l.weight_at != 0xFF
                                                       : l.id_slot != 0xFF);
  if (!l.ok)
    *why = l.pos_slot == 0xFF ? "no float3 positions at ATTRIBUTE0"
           : draw == Draw::skinned ? "no bone indices and weights at ATTRIBUTE3 and 4"
                                   : "no per-instance primitive IDs at ATTRIBUTE13 or 1";
  return l;
}

}  // namespace ff7rt
