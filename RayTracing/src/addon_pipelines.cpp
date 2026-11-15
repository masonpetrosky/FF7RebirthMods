// Which of the game's pipelines are which (addon_state.hpp): the environment passes by reflection (game_passes.hpp), the
// skinned and GPU scene draws with the layout our passes read, the shadow depth draws, the sun's shadow projections and
// its light draw; a View whose members are not at view_layout.h's offsets leaves the pipeline alone.
// SPDX-License-Identifier: MIT

#include "addon_state.hpp"

namespace ff7rt::addon {

namespace {

// A game pipeline left alone because a declaration our passes read differs (a View member elsewhere): the first few
// logged.
std::atomic<uint32_t> g_layout_notes{0};

void NoteLayout(const char* what, const std::string& why) {
  if (g_layout_notes++ < 8) Log(reshade::log::level::warning, std::string(what) + " left alone: " + why + ".");
}

const shader_desc* Shader(const pipeline_subobject& subobject) {
  const auto* s = static_cast<const shader_desc*>(subobject.data);
  return s != nullptr && s->code != nullptr && s->code_size != 0 ? s : nullptr;
}

PipelineInfo Classify(pipeline_subobject_type type, const shader_desc& s) {
  PipelineInfo info;
  const auto has = [&](const char* name) { return ff7rt::ContainsName(s.code, s.code_size, name); };
  const bool candidate =
      (type == pipeline_subobject_type::mesh_shader && has("BatchedMeshletsOffset0")) ||
      (type == pipeline_subobject_type::compute_shader &&
       (has("NumCulledControlPointsSRV") || has("MeshletLODHierarchyNodesSRVs") || has("MeshletGroupIndicesSRVs")));
  if (candidate) {
    std::string why;
    info.pass = ff7rt::ClassifyPass(g_reflection, s.code, s.code_size, &why);
    if (info.pass == ff7rt::PassKind::kNone && !why.empty()) {
      ++g_unmatched;
      std::lock_guard lock(g_unmatched_mutex);
      g_unmatched_why = why;
    }
  } else if (type == pipeline_subobject_type::vertex_shader) {
    info.shadow_depth = has("ShadowDepthPass");
    if (has("PreviousBoneMatrices"))
      info.draw = Draw::skinned;
    else if (has("View_PrimitiveSceneData"))
      info.draw = Draw::gpu_scene;
  }
  return info;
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

DrawLayout DrawLayoutOf(Draw draw, uint32_t count, const pipeline_subobject* subobjects) {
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
  if (vs == nullptr || elements == nullptr) return l;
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
  ff7rt::ResourceInfo infos[3];
  if (!g_reflection.DescribeResources(vs->code, vs->code_size, names, draw == Draw::skinned ? 3 : 2, infos)) return l;
  l.srv = infos[0].binding;
  l.view = infos[1].binding;
  if (draw == Draw::skinned) l.primitive = infos[2].binding;
  // The View members read where it is bound: its translation (draw_geometry.hlsl) and frame (ViewIdentityOf).
  std::string why;
  if (!ff7rt::ViewLayoutMatches(g_reflection, vs->code, vs->code_size,
                                ff7rt::kViewPreViewTranslation | ff7rt::kViewStateFrameIndex, &why)) {
    NoteLayout(draw == Draw::skinned ? "A skinned draw's pipeline" : "A GPU scene draw's pipeline", why);
    return l;
  }
  // A masked material's mask, used when the game's shadow pass cuts this section out (RecordDraw).
  if (ps != nullptr && ff7rt::ContainsName(ps->code, ps->code_size, "Material_Texture2D_5")) {
    ff7rt::ResourceInfo mask;
    if (g_reflection.DescribeResource(ps->code, ps->code_size, "Material_Texture2D_5", &mask)) l.mask = mask.binding;
  }
  l.ok = l.pos_slot != 0xFF && (draw == Draw::skinned ? l.skin_slot != 0xFF && l.weight_at != 0xFF
                                                       : l.id_slot != 0xFF);
  return l;
}

}  // namespace

void OnInitPipeline(device*, pipeline_layout, uint32_t count, const pipeline_subobject* subobjects, pipeline pipeline) {
  const Timer timer(kCbPipeline);
  PipelineInfo info;
  bool shadow_depth = false;
  for (uint32_t i = 0; i < count && info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none; ++i)
    if (const shader_desc* s = Shader(subobjects[i])) {
      info = Classify(subobjects[i].type, *s);
      shadow_depth = shadow_depth || info.shadow_depth;
    }
  info.shadow_depth = shadow_depth;
  if (shadow_depth)
    for (uint32_t i = 0; i < count; ++i)
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader)
        if (const shader_desc* ps = Shader(subobjects[i]))
          info.shadow_masked = ff7rt::ContainsName(ps->code, ps->code_size, "Material_Texture2D_5");
  // A prepass mesh shader is the masked prepass only with a pixel shader that reads the masks (the opaque prepass's
  // reads none).
  if (info.pass == ff7rt::PassKind::kMasked) {
    const shader_desc* ps = nullptr;
    for (uint32_t i = 0; i < count; ++i)
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
    std::string why;
    if (ps == nullptr || !ff7rt::MatchesPixelShader(g_reflection, info.pass, ps->code, ps->code_size, &why))
      info.pass = ff7rt::PassKind::kNone;
  }
  // The sun's shadow projections and its light draw (stage 2): by their shaders' names, and the projections by their
  // blend state too (the sun's write .x and .y; local lights' shadows .z and .w).
  {
    const shader_desc* vs = nullptr;
    const shader_desc* ps = nullptr;
    const blend_desc* blend = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      if (subobjects[i].type == pipeline_subobject_type::vertex_shader) vs = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::blend_state && subobjects[i].data != nullptr)
        blend = static_cast<const blend_desc*>(subobjects[i].data);
    }
    if (ps != nullptr) {
      const auto ps_has = [&](const char* name) { return ff7rt::ContainsName(ps->code, ps->code_size, name); };
      const uint8_t mask = blend != nullptr ? blend->render_target_write_mask[0] : 0xF;
      if ((mask & 0xF) == 0x3 && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.sun_projection = true;
        ++g_known_sun_projections;
      } else if (vs != nullptr && ff7rt::ContainsName(vs->code, vs->code_size, "DrawRectangleParameters") &&
                 ps_has("LightAttenuationTexture") && ps_has("DeferredLightUniforms") &&
                 ps_has("SceneTexturesStruct_GBufferBTexture")) {
        const char* names[5] = {"SceneTexturesStruct_SceneDepthTexture", "SceneTexturesStruct_GBufferATexture",
                                "SceneTexturesStruct_GBufferBTexture", "View", "DeferredLightUniforms"};
        ff7rt::ResourceInfo infos[5];
        // Its View: every member (our pass, the scene's instances and the frame identity read it).
        std::string why = "a binding our pass reads is missing";
        if (g_reflection.DescribeResources(ps->code, ps->code_size, names, 5, infos) &&
            ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewAllMembers, &why)) {
          info.sun_light = true;
          info.sun = {infos[0].binding, infos[1].binding, infos[2].binding, infos[3].binding, infos[4].binding};
          ++g_known_sun_lights;
        } else {
          ++g_sun_layouts_unknown;
          NoteLayout("The sun's light pipeline", why);
        }
      }
    }
  }
  if (info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none && !info.shadow_depth && !info.sun_projection &&
      !info.sun_light)
    return;
  if (info.shadow_depth) ++g_known_shadow_depth;
  if (info.draw != Draw::none) {
    info.layout = DrawLayoutOf(info.draw, count, subobjects);
    if (!info.layout.ok) ++g_draw_layouts_unknown;
  }
  if (info.pass != ff7rt::PassKind::kNone) ++g_known_passes[static_cast<int>(info.pass)];
  if (info.draw != Draw::none) ++g_known_draws[static_cast<int>(info.draw)];
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines[pipeline.handle] = info;
}

void OnDestroyPipeline(device*, pipeline pipeline) {
  std::unique_lock lock(g_pipelines_mutex);
  g_pipelines.erase(pipeline.handle);
}

}  // namespace ff7rt::addon
