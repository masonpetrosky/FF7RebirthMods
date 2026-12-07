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
  if (g_layout_notes++ < 8) g_part.Log(reshade::log::level::warning, std::string(what) + " left alone: " + why + ".");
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

// While our clone of a pipeline is being made (its own init_pipeline, if one comes, is not another game pipeline).
thread_local bool t_making_clone = false;

// Stage 5 (docs/plan.md, "Step 1 in game"): the game's ambient composite, its shader patched (composite_patch.hpp)
// into a clone of its pipeline with the game's root signature (the game makes its pipelines from a pipeline library,
// which create_pipeline cannot change); 0 when refused, with the reason kept for the log. Stage 6: with our reflections
// in the ini and the probes' modes, the specular path patched too (`reflects` set); where that is refused, the clone
// without it (the reason logged) and our reflections never written for it.
uint64_t MakeCompositeClone(device* dev, pipeline_layout layout, const shader_desc& cs, ff7rt::composite::Mode mode,
                            bool* reflects) {
  std::vector<uint8_t> patched;
  std::string why;
  *reflects = false;
  if (g_reflections_enabled && ProbesMode()) {
    std::string specular_why;
    if (ff7rt::composite::Patch(g_reflection, cs.code, cs.code_size, mode, &patched, &specular_why, true)) {
      *reflects = true;
    } else {
      ++g_specular_refused;
      std::lock_guard lock(g_reflections_mutex);
      g_specular_why = specular_why;
    }
  }
  if (*reflects || ff7rt::composite::Patch(g_reflection, cs.code, cs.code_size, mode, &patched, &why)) {
    shader_desc desc = cs;
    desc.code = patched.data();
    desc.code_size = patched.size();
    const pipeline_subobject subobject = {pipeline_subobject_type::compute_shader, 1, &desc};
    pipeline clone = {0};
    t_making_clone = true;
    const bool made = dev->create_pipeline(layout, 1, &subobject, &clone);
    t_making_clone = false;
    if (made && clone.handle != 0) {
      ++g_composite_clones;
      if (*reflects) ++g_specular_clones;
      return clone.handle;
    }
    why = "its patched pipeline was not made";
    *reflects = false;
  }
  ++g_composite_refused;
  std::lock_guard lock(g_gi_mutex);
  g_composite_why = why;
  return 0;
}

// Stage 5: the composite (and its clone) and SampleGI, by the names their compute shaders declare.
void ClassifyAmbient(device* dev, pipeline_layout layout, const shader_desc& cs, PipelineInfo* info) {
  if (ff7rt::composite::IsComposite(cs.code, cs.code_size)) {
    info->composite = true;
    ++g_known_composites;
    ff7r::ResourceInfo out_color;
    if (g_reflection.DescribeResource(cs.code, cs.code_size, "OutTextureColor", &out_color))
      info->composite_out = out_color.binding;
    const char* direct_names[8] = {"SceneDepthTexture",   "GBufferATexture",        "GBufferBTexture",
                                   "GBufferCTexture",     "GBufferDTexture",        "GBufferETexture",
                                   "AmbientOcclusionTexture", "View_ThinFilmTableTexture"};
    ff7r::ResourceInfo direct_infos[8];
    if (g_reflection.DescribeResources(cs.code, cs.code_size, direct_names, 8, direct_infos)) {
      info->composite_direct.depth = direct_infos[0].binding;
      info->composite_direct.gbuffer_a = direct_infos[1].binding;
      info->composite_direct.gbuffer_b = direct_infos[2].binding;
      info->composite_direct.gbuffer_c = direct_infos[3].binding;
      info->composite_direct.gbuffer_d = direct_infos[4].binding;
      info->composite_direct.gbuffer_e = direct_infos[5].binding;
      info->composite_direct.ao = direct_infos[6].binding;
      info->composite_direct.thin_film = direct_infos[7].binding;
    }
    // The probes' light takes the place of the game's probe light alone (its AO and steering kept); the others' the
    // diffuse irradiance whole. GiMode=4 both: the screen probes' as it is (their rays see the occlusion: stage C), the
    // probes' alone for the A/B.
    if (g_gi_enabled) {
      info->clone = MakeCompositeClone(dev, layout, cs,
                                       ProbesMode() ? ff7rt::composite::Mode::kProbes : ff7rt::composite::Mode::kOurs,
                                       &info->clone_reflects);
      if (g_gi_mode == ff7rt::gi::Mode::kScreenProbes)
        info->clone_ours =
            MakeCompositeClone(dev, layout, cs, ff7rt::composite::Mode::kOurs, &info->clone_ours_reflects);
    }
  }
  if (ff7rt::ContainsName(cs.code, cs.code_size, "RWEnvironmentIrradianceBTexture") &&
      ff7rt::ContainsName(cs.code, cs.code_size, "PrecomputedLightProbeSRVs")) {
    ff7r::ResourceInfo b;
    uint32_t group[3] = {};
    if (!g_reflection.DescribeResource(cs.code, cs.code_size, "RWEnvironmentIrradianceBTexture", &b)) {
      NoteLayout("SampleGI's pipeline", "its RWEnvironmentIrradianceBTexture not described");
    } else if (!g_reflection.ThreadGroupSize(cs.code, cs.code_size, group) || group[2] != 1) {
      NoteLayout("SampleGI's pipeline", "its thread groups are not one deep");
    } else {
      info->sample_gi = true;
      info->gi_b = b.binding;
      info->gi_group[0] = group[0];
      info->gi_group[1] = group[1];
      ++g_known_sample_gi;
      // Step 2a: what our first light reads of SampleGI's bindings, its View with every member it reads.
      const char* names[4] = {"SceneDepthTexture", "GBufferATexture", "GBufferBTexture", "View"};
      ff7r::ResourceInfo infos[4];
      std::string why = "its scene depth, G-buffers or View not described";
      if (g_reflection.DescribeResources(cs.code, cs.code_size, names, 4, infos) &&
          ff7rt::ViewLayoutMatches(g_reflection, cs.code, cs.code_size,
                                   ff7rt::kViewAllMembers | ff7rt::kViewPreExposure, &why)) {
        info->gi_depth = infos[0].binding;
        info->gi_gbuffer_a = infos[1].binding;
        info->gi_gbuffer_b = infos[2].binding;
        info->gi_view = infos[3].binding;
        info->gi_light = true;
        std::string clip_why;
        info->gi_view_clip = ff7rt::ViewLayoutMatches(g_reflection, cs.code, cs.code_size,
                                                      ff7rt::kViewTranslatedWorldToClip, &clip_why);
        if (!info->gi_view_clip) NoteLayout("SampleGI's View, for the lamps' frustum", clip_why);
      } else {
        NoteLayout("SampleGI's pipeline, for our first light", why);
      }
    }
  }
}

}  // namespace

void OnInitPipeline(device* dev, pipeline_layout layout, uint32_t count, const pipeline_subobject* subobjects,
                    pipeline pipeline) {
  if (t_making_clone) return;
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
        ff7r::ResourceInfo infos[5];
        *why = "a binding our pass reads is missing";
        if (!g_reflection.DescribeResources(ps->code, ps->code_size, names, n, infos) ||
            !ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewAllMembers, why))
          return false;
        *l = {infos[0].binding, infos[1].binding, infos[2].binding, infos[3].binding,
              n == 5 ? infos[4].binding : ff7r::Binding{0xFF, 0}};
        // G-buffer C/D/E, ScreenSpaceAO and View_ThinFilmTableTexture when bound (section albedo + stage 7 direct).
        const char* extra_names[5] = {"SceneTexturesStruct_GBufferCTexture", "SceneTexturesStruct_GBufferDTexture",
                                      "SceneTexturesStruct_GBufferETexture", "SceneTexturesStruct_ScreenSpaceAOTexture",
                                      "View_ThinFilmTableTexture"};
        ff7r::ResourceInfo extra_info[5];
        if (g_reflection.DescribeResource(ps->code, ps->code_size, extra_names[0], &extra_info[0]))
          l->gbuffer_c = extra_info[0].binding;
        if (g_reflection.DescribeResource(ps->code, ps->code_size, extra_names[1], &extra_info[1]))
          l->gbuffer_d = extra_info[1].binding;
        if (g_reflection.DescribeResource(ps->code, ps->code_size, extra_names[2], &extra_info[2]))
          l->gbuffer_e = extra_info[2].binding;
        if (g_reflection.DescribeResource(ps->code, ps->code_size, extra_names[3], &extra_info[3]))
          l->ao = extra_info[3].binding;
        if (g_reflection.DescribeResource(ps->code, ps->code_size, extra_names[4], &extra_info[4]))
          l->thin_film = extra_info[4].binding;
        return true;
      };
      if ((mask & 0xF) == 0x3 && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.sun_projection = true;
        ++g_known_sun_projections;
      } else if ((mask & 0xF) == 0xC && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.local_projection = true;
        ++g_known_local_projections;
      } else if (!rectangle && vs != nullptr && ps_has("LightAttenuationTexture") &&
                 ps_has("DeferredLightUniforms")) {
        // A local light's draw (stage 5's lamps & local-light shadows): its light volume, its uniforms read at the draw.
        std::string why;
        if (ff7rt::MatchesLocalLight(g_reflection, vs->code, vs->code_size, ps->code, ps->code_size,
                                     &info.light_uniforms, &why)) {
          info.local_light = true;
          ++g_known_local_lights;
          std::string lwhy;
          if (lighting("DeferredLightUniforms", &info.lighting, &lwhy))
            info.local_layout = true;
          else
            NoteLayout("A local light's shadow inputs", lwhy);
        } else {
          ++g_local_light_layouts_unknown;
          NoteLayout("A local light's pipeline", why);
        }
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
      // The AO chain before the resolve (skip_ao): its main draw by the history and the closest-depth HZB it reads (8760:
      // 30935), the blurs by the one texture each reads (30945, 30952, 30959: SourceTexture), taken for the chain's only
      // between its main draw and its resolve in one list.
      if (rectangle && ps_has("HistoryTexture") && ps_has("CHZBTexture")) {
        info.ao_main = true;
        ++g_known_ao_mains;
      }
      if (rectangle && ps_has("SourceTexture")) info.ao_blur = true;
      if (rectangle && ps_has("NakedTexture") && ps_has("BlurredTexture")) {
        info.ao_resolve = true;
        ++g_known_ao_resolves;
      }
      // Stage 6: the game's SSR draw (Kalm 14550: a full-screen triangle into ScreenSpaceReflectionsTexture), by its
      // pixel shader's SSRParams and its textures named HZB and SceneColor exactly (the shader reflection's names; UE's
      // SSR stencil pass reads neither).
      if (ps_has("SSRParams") && ps_has("HZBUvFactorAndInvFactor")) {
        const char* names[2] = {"HZB", "SceneColor"};
        ff7r::ResourceInfo infos[2];
        if (g_reflection.DescribeResources(ps->code, ps->code_size, names, 2, infos)) {
          info.ssr = true;
          ++g_known_ssr;
          const char* inputs[4] = {"SceneDepthTexture", "GBufferATexture", "GBufferBTexture", "GBufferVelocityTexture"};
          ff7r::ResourceInfo found[4];
          if (g_reflection.DescribeResources(ps->code, ps->code_size, inputs, 4, found)) {
            info.ssr_inputs = true;
            info.ssr_depth = found[0].binding;
            info.ssr_gbuffer_a = found[1].binding;
            info.ssr_gbuffer_b = found[2].binding;
            info.ssr_velocity = found[3].binding;
          } else {
            NoteLayout("The SSR draw's inputs, for our reflections' motion vectors", "not all declared");
          }
        }
      }
      if (ps_has("SceneTexturesStruct_ScreenSpaceAOTexture")) {
        info.ao_reader = true;
        ++g_known_ao_readers;
        std::string why;
        if (info.sun_light || info.local_layout) {
          info.ao_layout = true;  // the sun's or local light's bindings, read above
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
    if (cs != nullptr) ClassifyAmbient(dev, layout, *cs, &info);
  }
  if (info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none && !info.shadow_depth && !info.sun_projection &&
      !info.local_projection && !info.sun_light && !info.ao_resolve && !info.ao_reader && !info.composite &&
      !info.sample_gi && !info.local_light && !info.ssr && !info.ao_main && !info.ao_blur)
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
  g_pipelines_generation.fetch_add(1, std::memory_order_release);
}

void OnDestroyPipeline(device* dev, pipeline pipeline) {
  uint64_t clones[2] = {};
  {
    std::unique_lock lock(g_pipelines_mutex);
    const auto it = g_pipelines.find(pipeline.handle);
    if (it == g_pipelines.end()) return;
    clones[0] = it->second.clone;
    clones[1] = it->second.clone_ours;
    g_pipelines.erase(it);
    g_pipelines_generation.fetch_add(1, std::memory_order_release);
  }
  // The game destroys a pipeline once the GPU is done with it, so with the clones bound in its place too.
  for (const uint64_t clone : clones)
    if (clone != 0) dev->destroy_pipeline(reshade::api::pipeline{clone});
}

}  // namespace ff7rt::addon
