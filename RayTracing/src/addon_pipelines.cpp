// Which of the game's pipelines are which (addon_state.hpp): the environment passes by reflection (game_passes.hpp), the
// skinned and GPU scene draws with the layout our passes read (draw_pipelines.hpp), the shadow depth draws, the sun's
// shadow projections and its light draw; a View whose members are not at view_layout.h's offsets leaves the pipeline
// alone.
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
    const ff7rt::DrawShader shader = ff7rt::ClassifyDrawShader(s.code, s.code_size);
    info.draw = shader.draw;
    info.shadow_depth = shader.shadow_depth;
  }
  return info;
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
    std::string why;
    info.layout = ff7rt::DrawLayoutOf(g_reflection, info.draw, count, subobjects, &why);
    if (!info.layout.ok) {
      ++g_draw_layouts_unknown;
      NoteLayout(info.draw == Draw::skinned ? "A skinned draw's pipeline" : "A GPU scene draw's pipeline", why);
    }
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
