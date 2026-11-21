// Which of the game's pipelines are which (addon_state.hpp): the environment passes by reflection (game_passes.hpp), the
// skinned and GPU scene draws with the layout our passes read (draw_pipelines.hpp), the shadow depth draws, the sun's
// shadow projections and its light draw, the game's AO resolve and the AO texture's readers; a View whose members are
// not at view_layout.h's offsets leaves the pipeline alone.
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
      (type == pipeline_subobject_type::mesh_shader &&
       (has("BatchedMeshletsOffset0") || (has("BatchedMeshletsSRV") && has("ShadowDepthPass")))) ||
      (type == pipeline_subobject_type::compute_shader &&
       (has("NumCulledControlPointsSRV") || has("MeshletLODHierarchyNodesSRVs") || has("MeshletGroupIndicesSRVs")));
  if (candidate) {
    std::string why;
    info.pass = ff7rt::ClassifyPass(g_reflection, s.code, s.code_size, &why);
    if (info.pass == ff7rt::PassKind::kShadowMesh &&
        !ff7rt::ShadowMeshLayout(g_reflection, s.code, s.code_size, &info.groups_register, &info.texcoords)) {
      info.pass = ff7rt::PassKind::kNone;
      why = "shadow mesh pass, but its culling groups' buffer not found";
    }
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
  // A base pass pipeline whose pixel shader binds the environment's materials: our albedo capture reads them at its
  // dispatches (stage 4). Without them the base pass's decode runs as before.
  if (info.pass == ff7rt::PassKind::kBase) {
    const shader_desc* ms = nullptr;
    const shader_desc* ps = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      if (subobjects[i].type == pipeline_subobject_type::mesh_shader) ms = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
    }
    std::string why = "no mesh or pixel shader";
    if (ms != nullptr && ps != nullptr &&
        ff7rt::MatchesAlbedo(g_reflection, ms->code, ms->code_size, ps->code, ps->code_size, &why)) {
      info.albedo = true;
      ++g_known_passes[static_cast<int>(ff7rt::PassKind::kAlbedo)];
    } else {
      NoteLayout("A base pass pipeline's materials", why);
    }
  }
  // The sun's shadow projections and its light draw (stage 2): by their shaders' names, and the projections by their
  // blend state too (the sun's write .x and .y; local lights' shadows .z and .w). The game's AO resolve and the AO
  // texture's readers (stage 3, docs/plan.md): by their shaders' names (Kalm: the resolve 14258, the local lights'
  // draws 14287 on and the sun's 14481 with ScreenSpaceAOTexture, the ambient and reflection composite 14568, a
  // compute shader, with AmbientOcclusionTexture).
  {
    const shader_desc* vs = nullptr;
    const shader_desc* ps = nullptr;
    const shader_desc* cs = nullptr;
    const blend_desc* blend = nullptr;
    for (uint32_t i = 0; i < count; ++i) {
      if (subobjects[i].type == pipeline_subobject_type::vertex_shader) vs = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader) ps = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::compute_shader) cs = Shader(subobjects[i]);
      if (subobjects[i].type == pipeline_subobject_type::blend_state && subobjects[i].data != nullptr)
        blend = static_cast<const blend_desc*>(subobjects[i].data);
    }
    if (ps != nullptr) {
      const auto ps_has = [&](const char* name) { return ff7rt::ContainsName(ps->code, ps->code_size, name); };
      const bool rectangle = vs != nullptr && ff7rt::ContainsName(vs->code, vs->code_size, "DrawRectangleParameters");
      const uint8_t mask = blend != nullptr ? blend->render_target_write_mask[0] : 0xF;
      // Its scene depth, G-buffers A and B and View, and `more`; the View with every member (our passes, the scene's
      // instances and the frame identity read it).
      const auto lighting = [&](const char* more, LightLayout* l, std::string* why) {
        const char* names[5] = {"SceneTexturesStruct_SceneDepthTexture", "SceneTexturesStruct_GBufferATexture",
                                "SceneTexturesStruct_GBufferBTexture", "View", more};
        const uint32_t n = more != nullptr ? 5 : 4;
        ff7rt::ResourceInfo infos[5];
        *why = "a binding our pass reads is missing";
        if (!g_reflection.DescribeResources(ps->code, ps->code_size, names, n, infos) ||
            !ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewAllMembers, why))
          return false;
        *l = {infos[0].binding, infos[1].binding, infos[2].binding, infos[3].binding,
              n == 5 ? infos[4].binding : ff7rt::Binding{0xFF, 0}};
        // G-buffer C when it binds it (the sections' albedo is sampled only where it does).
        const char* c_name[1] = {"SceneTexturesStruct_GBufferCTexture"};
        ff7rt::ResourceInfo c_info[1];
        if (g_reflection.DescribeResources(ps->code, ps->code_size, c_name, 1, c_info))
          l->gbuffer_c = c_info[0].binding;
        return true;
      };
      if ((mask & 0xF) == 0x3 && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.sun_projection = true;
        ++g_known_sun_projections;
      } else if (rectangle && ps_has("LightAttenuationTexture") && ps_has("DeferredLightUniforms") &&
                 ps_has("SceneTexturesStruct_GBufferBTexture")) {
        std::string why;
        if (lighting("DeferredLightUniforms", &info.lighting, &why)) {
          info.sun_light = true;
          ++g_known_sun_lights;
        } else {
          ++g_sun_layouts_unknown;
          NoteLayout("The sun's light pipeline", why);
        }
      }
      if (rectangle && ps_has("NakedTexture") && ps_has("BlurredTexture")) {
        info.ao_resolve = true;
        ++g_known_ao_resolves;
      }
      if (ps_has("SceneTexturesStruct_ScreenSpaceAOTexture")) {
        info.ao_reader = true;
        ++g_known_ao_readers;
        std::string why;
        if (info.sun_light) {
          info.ao_layout = true;  // the sun's bindings, read above
        } else if (lighting(nullptr, &info.lighting, &why)) {
          info.ao_layout = true;
        } else {
          ++g_ao_layouts_unknown;
          NoteLayout("An AO reader's pipeline", why);
        }
      }
    } else if (cs != nullptr && ff7rt::ContainsName(cs->code, cs->code_size, "AmbientOcclusionTexture")) {
      info.ao_reader = true;  // our pass cannot run at a dispatch: the game's AO stays when it reads first
      ++g_known_ao_readers;
    }
  }
  if (info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none && !info.shadow_depth && !info.sun_projection &&
      !info.sun_light && !info.ao_resolve && !info.ao_reader)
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
