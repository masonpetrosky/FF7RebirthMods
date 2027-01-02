// Which of the game's pipelines are which (addon_bindings.hpp): the environment passes by reflection (game_passes.hpp),
// the skinned and GPU scene draws with the layout our passes read (draw_pipelines.hpp), the shadow depth draws, the
// sun's shadow projections and its light draw, the game's AO resolve and the AO texture's readers; a View whose members
// are not at view_layout.h's offsets leaves the pipeline alone. SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <deque>

#include "addon/addon_bindings.hpp"
#include "addon/addon_counters.hpp"
#include "common/background.hpp"
#include "common/pipeline_recipe.hpp"
#include "reconstruction/glare.hpp"
#include "reconstruction/motion_blur.hpp"

namespace ff7rt::addon {

namespace {
PipelineCounters g_pipeline_counters;
PipelineRegistry<PipelineInfo> registry;
std::atomic<uint64_t> g_sample_gi_pipelines[4] = {};
}  // namespace

const PipelineRegistry<PipelineInfo>& Pipelines() {
  return registry;
}

bool IsSampleGiPipeline(uint64_t handle) {
  if (handle == 0) return false;
  for (const auto& p : g_sample_gi_pipelines)
    if (p.load(std::memory_order_relaxed) == handle) return true;
  return false;
}

const PipelineCounters& ReadPipelineCounters() {
  return g_pipeline_counters;
}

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
  // The exact prepass has t0-t6, globals at b0[1] and 28 float4s per primitive.
  // A different mesh shader (including the shadow variant) needs its own verification.
  if (type == pipeline_subobject_type::mesh_shader && has("MeshletIndicesSRV") &&
      ff7r::ContainerDigest(s.code, s.code_size, info.mesh_digest.data()) &&
      mesh_views::ShaderId(info.mesh_digest) == "6405dda7837cccead4270b84a68703a7") {
    info.meshlet_prop = true;
    return info;
  }
  const bool candidate =
      (type == pipeline_subobject_type::mesh_shader &&
       (has("BatchedMeshletsOffset0") || (has("BatchedMeshletsSRV") && has("ShadowDepthPass")))) ||
      (type == pipeline_subobject_type::compute_shader &&
       (has("NumCulledControlPointsSRV") || has("MeshletLODHierarchyNodesSRVs") || has("MeshletGroupIndicesSRVs")));
  if (candidate) {
    std::string why;
    info.pass = ff7rt::ClassifyPass(g_reflection, s.code, s.code_size, &why);
    if ((info.pass == PassKind::kBase || info.pass == PassKind::kShadowMesh) &&
        ff7r::ContainerDigest(s.code, s.code_size, info.mesh_digest.data()))
      info.uv_sets = mesh_views::UvSets(info.pass, mesh_views::ShaderId(info.mesh_digest));
    if (info.pass == ff7rt::PassKind::kShadowMesh &&
        !ff7rt::ShadowMeshLayout(g_reflection, s.code, s.code_size, &info.groups_register, &info.texcoords)) {
      info.pass = ff7rt::PassKind::kNone;
      why = "shadow mesh pass, but its culling groups' buffer not found";
    }
    if (info.pass == ff7rt::PassKind::kNone && !why.empty()) {
      ++g_pipeline_counters.unmatched;
      g_pipeline_counters.unmatched_reason.Set(why);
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

// Deep copy of a game pipeline layout's parameters (for cloning a water root signature with +1 root SRV at t0,
// space99).
struct SavedLayout {
  std::vector<pipeline_layout_param> params;
  std::deque<std::vector<descriptor_range>> ranges;
  std::deque<std::vector<descriptor_range_with_flags>> ranges_flags;
  std::deque<std::vector<sampler_desc>> samplers;
};

struct ClonedWaterLayout {
  uint64_t layout = 0;
  uint32_t param = 0;
};

// A device may never start our lighting (F2 off). The game still creates water pipelines for it.
// Drain that device's jobs before releasing any layouts, independently of the lighting lifetime.
struct __declspec(uuid("6077ea43-c17a-4d61-844d-91612e6e7072")) WaterPipelines {
  ff7r::BackgroundQueue worker;
  ff7r::BlobPool shaders;
  std::mutex mutex;
  std::unordered_map<uint64_t, std::shared_ptr<SavedLayout>> saved;
  std::unordered_map<uint64_t, ClonedWaterLayout> cloned;
  std::vector<uint64_t> retired;
};

bool IsStaticSamplerParam(const pipeline_layout_param& p) {
  return (p.type == pipeline_layout_param_type::descriptor_table_with_flags ||
          p.type == pipeline_layout_param_type::push_descriptors_with_ranges_and_flags) &&
         p.descriptor_table_with_flags.count > 0 && p.descriptor_table_with_flags.ranges != nullptr &&
         p.descriptor_table_with_flags.ranges[0].static_samplers != nullptr;
}

bool CloneWaterLayout(device* dev, pipeline_layout src, ClonedWaterLayout* out, std::string* why) {
  auto* water = dev->get_private_data<WaterPipelines>();
  if (!water) {
    *why = "no water pipeline worker on this device";
    return false;
  }
  std::shared_ptr<SavedLayout> saved;
  {
    std::lock_guard lock(water->mutex);
    if (const auto it = water->cloned.find(src.handle); it != water->cloned.end()) {
      *out = it->second;
      return true;
    }
    if (const auto it = water->saved.find(src.handle); it != water->saved.end()) saved = it->second;
  }
  if (!saved) {
    *why = "source root signature not tracked";
    return false;
  }
  // Never hold the layout mutex across a driver call. A destruction notifier takes it under D3D12's lock.
  std::vector<pipeline_layout_param> params = saved->params;
  // Insert our root SRV (t0, space99) before any trailing static-sampler parameter so all game root param indices
  // match.
  size_t insert_at = params.size();
  while (insert_at > 0 && IsStaticSamplerParam(params[insert_at - 1])) --insert_at;

  descriptor_range extra = {};
  extra.binding = 0;
  extra.dx_register_index = ff7rt::water_patch::kReflectSrvRegister;
  extra.dx_register_space = ff7rt::water_patch::kReflectSrvSpace;
  extra.count = 1;
  extra.visibility = shader_stage::pixel;
  extra.array_size = 1;
  extra.type = descriptor_type::buffer_shader_resource_view;
  params.insert(params.begin() + static_cast<ptrdiff_t>(insert_at), pipeline_layout_param(extra));

  pipeline_layout cloned = {0};
  t_making_clone = true;
  const bool ok = dev->create_pipeline_layout(static_cast<uint32_t>(params.size()), params.data(), &cloned);
  t_making_clone = false;
  if (!ok || cloned.handle == 0) {
    *why = "create_pipeline_layout(+t0,space99) failed";
    return false;
  }
  const ClonedWaterLayout res = {cloned.handle, static_cast<uint32_t>(insert_at)};
  {
    std::lock_guard lock(water->mutex);
    const auto [it, added] = water->cloned.try_emplace(src.handle, res);
    *out = it->second;
    if (added) return true;
  }
  dev->destroy_pipeline_layout(cloned);
  return true;
}

bool MakeWaterClones(device* dev, pipeline_layout layout, uint32_t count, const pipeline_subobject* subobjects,
                     const shader_desc& ps, PipelineInfo* info, std::string* why) {
  ClonedWaterLayout cloned_rs;
  if (!CloneWaterLayout(dev, layout, &cloned_rs, why)) return false;

  std::vector<uint8_t> gbuf_code, refl_code;
  if (!ff7rt::water_patch::PatchPair(g_reflection, ps.code, ps.code_size, &gbuf_code, &refl_code, why)) return false;

  // 1. WaterGbufPS clone: same root signature, 2 RTVs (R16G16B16A16_FLOAT + R32_FLOAT), opaque blend, depth write OFF.
  std::vector<pipeline_subobject> gbuf_subs(subobjects, subobjects + count);
  shader_desc gbuf_ps = ps;
  gbuf_ps.code = gbuf_code.data();
  gbuf_ps.code_size = gbuf_code.size();
  format gbuf_rt_formats[2] = {format::r16g16b16a16_float, format::r32_float};
  blend_desc gbuf_blend = {};
  for (uint32_t i = 0; i < 8; ++i) {
    gbuf_blend.blend_enable[i] = false;
    gbuf_blend.render_target_write_mask[i] = i < 2 ? 0xFu : 0u;
  }
  depth_stencil_desc gbuf_ds = {};
  bool has_ds = false, has_blend = false, has_rt = false;
  for (pipeline_subobject& sub : gbuf_subs) {
    if (sub.type == pipeline_subobject_type::pixel_shader) {
      sub.data = &gbuf_ps;
      sub.count = 1;
    } else if (sub.type == pipeline_subobject_type::render_target_formats) {
      sub.data = gbuf_rt_formats;
      sub.count = 2;
      has_rt = true;
    } else if (sub.type == pipeline_subobject_type::blend_state) {
      sub.data = &gbuf_blend;
      sub.count = 1;
      has_blend = true;
    } else if (sub.type == pipeline_subobject_type::depth_stencil_state && sub.data != nullptr) {
      gbuf_ds = *static_cast<const depth_stencil_desc*>(sub.data);
      gbuf_ds.depth_write_mask = false;
      sub.data = &gbuf_ds;
      has_ds = true;
    }
  }
  if (!has_rt) gbuf_subs.push_back({pipeline_subobject_type::render_target_formats, 2, gbuf_rt_formats});
  if (!has_blend) gbuf_subs.push_back({pipeline_subobject_type::blend_state, 1, &gbuf_blend});
  (void)has_ds;

  pipeline gbuf_pso = {0};
  t_making_clone = true;
  const bool made_gbuf =
      dev->create_pipeline(layout, static_cast<uint32_t>(gbuf_subs.size()), gbuf_subs.data(), &gbuf_pso);
  t_making_clone = false;
  if (!made_gbuf || gbuf_pso.handle == 0) {
    *why = "create_pipeline(water_gbuf) failed";
    return false;
  }

  // 2. WaterPatchPS clone: cloned root signature (+t0, space99), all other state identical to game water PSO.
  std::vector<pipeline_subobject> refl_subs(subobjects, subobjects + count);
  shader_desc refl_ps = ps;
  refl_ps.code = refl_code.data();
  refl_ps.code_size = refl_code.size();
  for (pipeline_subobject& sub : refl_subs) {
    if (sub.type == pipeline_subobject_type::pixel_shader) {
      sub.data = &refl_ps;
      sub.count = 1;
    }
  }

  pipeline refl_pso = {0};
  t_making_clone = true;
  const bool made_refl = dev->create_pipeline(pipeline_layout{cloned_rs.layout},
                                              static_cast<uint32_t>(refl_subs.size()), refl_subs.data(), &refl_pso);
  t_making_clone = false;
  if (!made_refl || refl_pso.handle == 0) {
    dev->destroy_pipeline(gbuf_pso);
    *why = "create_pipeline(water_reflect) failed";
    return false;
  }

  info->water = true;
  info->water_gbuf_pso = gbuf_pso.handle;
  info->water_reflect_pso = refl_pso.handle;
  info->water_reflect_layout = cloned_rs.layout;
  info->water_reflect_param = cloned_rs.param;
  return true;
}

// ReShade owns the callback's subobjects. A job needs its own copy and a live D3D12 root signature.
// An original pipeline can disappear and another can reuse its address while DXC runs. Only the matching
// pending entry may receive the two finished clones, together. Until then, draws use the game's pipeline.
void FinishWater(device* dev, uint64_t handle, PipelineInfo info, pipeline_layout layout, uint32_t count,
                 const pipeline_subobject* subs, const shader_desc& ps) {
  if (!registry.Pending(handle, info.water_pending)) return;
  std::string why;
  const bool made = MakeWaterClones(dev, layout, count, subs, ps, &info, &why);
  if (registry.FinishWater(handle, info) && made) {
    ++g_pipeline_counters.water_clones;
    return;
  }
  if (made) {  // orphaned during compilation, never bound
    dev->destroy_pipeline(pipeline{info.water_gbuf_pso});
    dev->destroy_pipeline(pipeline{info.water_reflect_pso});
  } else {
    ++g_pipeline_counters.water_refused;
    NoteIssue(PassIssue::WaterPipeline, why);
  }
}

void QueueWater(device* dev, uint64_t handle, const PipelineInfo& info, pipeline_layout layout, uint32_t count,
                const pipeline_subobject* subs, const shader_desc& ps) {
  auto* water = dev->get_private_data<WaterPipelines>();
  auto recipe = std::make_shared<ff7r::PipelineRecipe>();
  if (!water || !layout.handle || !recipe->CopyFrom(layout, count, subs, water->shaders)) {
    // An unfamiliar pipeline shape still has the synchronous path while the callback's data is valid.
    FinishWater(dev, handle, info, layout, count, subs, ps);
    return;
  }
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root(reinterpret_cast<ID3D12RootSignature*>(layout.handle));
  water->worker.Post([dev, handle, info, recipe, root] {
    FinishWater(dev, handle, info, recipe->layout(), recipe->count(), recipe->data(), *recipe->pixel_shader());
  });
}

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
  {
    std::string specular_why;
    if (ff7rt::composite::Patch(g_reflection, cs.code, cs.code_size, mode, &patched, &specular_why, true)) {
      *reflects = true;
    } else {
      ++g_pipeline_counters.specular_refused;
      NoteIssue(PassIssue::Specular, specular_why);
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
  ++g_pipeline_counters.composite_refused;
  NoteIssue(PassIssue::Composite, why);
  return 0;
}

// Stage 5: the composite (and its clone) and SampleGI, by the names their compute shaders declare.
void ClassifyAmbient(device* dev, pipeline_layout layout, const shader_desc& cs, PipelineInfo* info) {
  if (ff7rt::composite::IsComposite(cs.code, cs.code_size)) {
    info->composite = true;
    ++g_pipeline_counters.known_composites;
    ff7r::ResourceInfo out_color;
    if (g_reflection.DescribeResource(cs.code, cs.code_size, "OutTextureColor", &out_color))
      info->composite_out = out_color.binding;
    const char* direct_names[8] = {"SceneDepthTexture",       "GBufferATexture",          "GBufferBTexture",
                                   "GBufferCTexture",         "GBufferDTexture",          "GBufferETexture",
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
    // The overlay can enable either renderer after the game's pipeline cache has loaded.
    info->clone = MakeCompositeClone(dev, layout, cs, ff7rt::composite::Mode::kProbes, &info->clone_reflects);
    info->clone_ours = MakeCompositeClone(dev, layout, cs, ff7rt::composite::Mode::kOurs, &info->clone_ours_reflects);
  }
  if (ff7rt::mist::IsMistPass(cs.code, cs.code_size)) {
    std::string why;
    info->mist = ff7rt::mist::Describe(g_reflection, cs.code, cs.code_size, &info->mist_at, &why) &&
                 ff7rt::ViewLayoutMatches(g_reflection, cs.code, cs.code_size,
                                          ff7rt::kViewAllMembers | ff7rt::kViewPreExposure |
                                              ff7rt::kViewTranslatedWorldToClip | ff7rt::kViewMist,
                                          &why);
    if (!info->mist) {
      NoteLayout("The game's mist, for our mirrors", why);
      NoteIssue(PassIssue::Mist, why);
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
      ++g_pipeline_counters.known_sample_gi;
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
        ff7r::ResourceInfo hair;
        if (g_reflection.DescribeResource(cs.code, cs.code_size, "GBufferDTexture", &hair))
          info->gi_gbuffer_d = hair.binding;
        std::string clip_why;
        info->gi_view_clip =
            ff7rt::ViewLayoutMatches(g_reflection, cs.code, cs.code_size, ff7rt::kViewTranslatedWorldToClip, &clip_why);
        if (!info->gi_view_clip) NoteLayout("SampleGI's View, for the lamps' frustum", clip_why);
        std::string cut_why;
        info->view_cut = ff7rt::ViewLayoutMatches(g_reflection, cs.code, cs.code_size, ff7rt::kViewCameraCut, &cut_why);
        if (!info->view_cut) NoteLayout("SampleGI's View, for the camera cuts", cut_why);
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
  g_pipeline_counters.pipelines_made.fetch_add(1, std::memory_order_relaxed);
  // What a shader's bytes decide is remembered (common/dxc.hpp); of a shader not seen yet, this callback's questions
  // share one parse.
  const ff7r::Dxc::Scope shared_parse;
  PipelineInfo info;
  const shader_desc* water_shader = nullptr;
  bool shadow_depth = false;
  for (uint32_t i = 0;
       i < count && !info.meshlet_prop && info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none; ++i)
    if (const shader_desc* s = Shader(subobjects[i])) {
      info = Classify(subobjects[i].type, *s);
      shadow_depth = shadow_depth || info.shadow_depth;
    }
  info.shadow_depth = shadow_depth;
  if (info.meshlet_prop)
    for (uint32_t i = 0; i < count; ++i)
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader && Shader(subobjects[i]))
        info.meshlet_prop = false;  // a masked depth pass cannot be taken as opaque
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
      ++g_pipeline_counters.known_passes[static_cast<int>(ff7rt::PassKind::kAlbedo)];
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
        std::string cut_why;
        info.view_cut =
            ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewCameraCut, &cut_why);
        if (!info.view_cut) NoteLayout("A light's View, for the camera cuts", cut_why);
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
      // A shadow's projection reads fewer of them: what the judgement of our scene's fit asks for.
      const auto projection = [&]() {
        const char* names[2] = {"SceneTexturesStruct_SceneDepthTexture", "View"};
        ff7r::ResourceInfo infos[2];
        std::string why = "no scene depth or View";
        info.judge_layout =
            g_reflection.DescribeResources(ps->code, ps->code_size, names, 2, infos) &&
            ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewAllMembers, &why);
        if (info.judge_layout) {
          info.lighting.depth = infos[0].binding;
          info.lighting.view = infos[1].binding;
        } else {
          NoteLayout("A shadow projection's scene depth and View", why);
        }
      };
      if ((mask & 0xF) == 0x3 && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.sun_projection = true;
        projection();
        ++g_pipeline_counters.known_sun_projections;
        std::string why;
        if (ps_has("StaticShadowDepthTileData")) {
          if (!ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size,
                                        ff7rt::kViewTranslatedWorldToClip | ff7rt::kViewSunScale, &why) ||
              !ff7rt::sun_map::Describe(g_reflection, ps->code, ps->code_size, &info.level_shadow, &why))
            NoteLayout("The level's shadow map", why);
        } else {
          const char* const fade[2] = {"FadePlaneOffset", "InvFadePlaneLength"};
          uint32_t at[2] = {};
          ff7r::Binding globals;
          if (g_reflection.FindConstants(ps->code, ps->code_size, "$Globals", fade, 2, &globals, at) &&
              at[0] == ff7rt::sun_map::kFadeFromAt && at[1] == ff7rt::sun_map::kFadeByAt)
            info.cascade_globals = globals;
        }
      } else if ((mask & 0xF) == 0xC && (ps_has("ShadowDepthTexture") || ps_has("StaticShadowDepthTileData"))) {
        info.local_projection = true;
        projection();
        ++g_pipeline_counters.known_local_projections;
      } else if (!rectangle && vs != nullptr && ps_has("LightAttenuationTexture") && ps_has("DeferredLightUniforms")) {
        // A local light's draw (stage 5's lamps & local-light shadows): its light volume, its uniforms read at the
        // draw.
        std::string why;
        if (ff7rt::MatchesLocalLight(g_reflection, vs->code, vs->code_size, ps->code, ps->code_size,
                                     &info.light_uniforms, &why)) {
          info.local_light = true;
          ff7r::ResourceInfo pattern = {};
          if (g_reflection.DescribeResource(ps->code, ps->code_size, "DeferredLightUniforms_SourceTexture", &pattern))
            info.lamp_pattern = pattern.binding;
          ++g_pipeline_counters.known_local_lights;
          std::string lwhy;
          if (lighting("DeferredLightUniforms", &info.lighting, &lwhy)) info.local_layout = info.judge_layout = true;
          else NoteLayout("A local light's shadow inputs", lwhy);
        } else {
          ++g_pipeline_counters.local_light_layouts_unknown;
          NoteLayout("A local light's pipeline", why);
        }
      } else if (rectangle && ps_has("LightAttenuationTexture") && ps_has("DeferredLightUniforms") &&
                 ps_has("SceneTexturesStruct_GBufferBTexture")) {
        std::string why;
        if (lighting("DeferredLightUniforms", &info.lighting, &why)) {
          info.sun_light = info.judge_layout = true;
          ++g_pipeline_counters.known_sun_lights;
          std::string scale_why;
          info.sun_scaled =
              ff7rt::ViewLayoutMatches(g_reflection, ps->code, ps->code_size, ff7rt::kViewSunScale, &scale_why);
          if (!info.sun_scaled) NoteLayout("The sun's View, for the game's scales of its light", scale_why);
        } else {
          ++g_pipeline_counters.sun_layouts_unknown;
          NoteLayout("The sun's light pipeline", why);
        }
      }
      // The AO chain before the resolve (skip_ao): its main draw by the history and the closest-depth HZB it reads
      // (8760: 30935), the blurs by the one texture each reads (30945, 30952, 30959: SourceTexture), taken for the
      // chain's only between its main draw and its resolve in one list.
      if (rectangle && ps_has("HistoryTexture") && ps_has("CHZBTexture")) {
        info.ao_main = true;
        ++g_pipeline_counters.known_ao_mains;
      }
      if (rectangle && ps_has("SourceTexture")) info.ao_blur = true;
      if (ps_has("SourceTexture") && ff7r::ContainsFunction(ps->code, ps->code_size, "GlareExpansionPS") &&
          (mask & 7) == 7 && (!blend || !blend->blend_enable[0])) {
        const char* names[] = {"Source_ViewportMin", "Source_ViewportSize", "Destination_ViewportMin",
                               "Destination_ViewportSizeInverse", "PrecisionModulator"};
        uint32_t at[5] = {};
        ff7r::Binding globals{0xFF, 0};
        if (g_reflection.FindConstants(ps->code, ps->code_size, "$Globals", names, 5, &globals, at) &&
            at[0] == glare::kSourceMin && at[1] == glare::kSourceSize && at[2] == glare::kDestinationMin &&
            at[3] == glare::kDestinationInverse && at[4] == glare::kScale)
          info.glare_globals = globals;
      }
      if (rectangle && ps_has("NakedTexture") && ps_has("BlurredTexture")) {
        info.ao_resolve = true;
        ++g_pipeline_counters.known_ao_resolves;
      }
      // Stage 6: the game's SSR draw (Kalm 14550: a full-screen triangle into ScreenSpaceReflectionsTexture), by its
      // pixel shader's SSRParams and its textures named HZB and SceneColor exactly (the shader reflection's names; UE's
      // SSR stencil pass reads neither).
      if (ps_has("SSRParams") && ps_has("HZBUvFactorAndInvFactor")) {
        const char* names[2] = {"HZB", "SceneColor"};
        ff7r::ResourceInfo infos[2];
        if (g_reflection.DescribeResources(ps->code, ps->code_size, names, 2, infos)) {
          info.ssr = true;
          ++g_pipeline_counters.known_ssr;
          const char* inputs[4] = {"SceneDepthTexture", "GBufferATexture", "GBufferBTexture", "GBufferVelocityTexture"};
          ff7r::ResourceInfo found[4];
          if (g_reflection.DescribeResources(ps->code, ps->code_size, inputs, 4, found)) {
            info.ssr_inputs = true;
            info.ssr_depth = found[0].binding;
            info.ssr_gbuffer_a = found[1].binding;
            info.ssr_gbuffer_b = found[2].binding;
            info.ssr_velocity = found[3].binding;
          }
        }
      }
      if (ps_has("SceneTexturesStruct_ScreenSpaceAOTexture")) {
        info.ao_reader = true;
        ++g_pipeline_counters.known_ao_readers;
        std::string why;
        if (info.sun_light || info.local_layout) {
          info.ao_layout = true;  // the sun's or local light's bindings, read above
        } else if (lighting(nullptr, &info.lighting, &why)) {
          info.ao_layout = true;
        } else {
          ++g_pipeline_counters.ao_layouts_unknown;
          NoteLayout("An AO reader's pipeline", why);
        }
      }
      // Ray-traced water reflections: TranslucentBasePass water with inline HZB SSR + ReflectionCubemaps.
      if (ff7rt::water_patch::IsWaterReflectionPS(ps->code, ps->code_size)) {
        info.water_pending = ++g_pipeline_counters.known_water;
        water_shader = ps;
      }
      // The game's subsurface pass's recombine draw (8760: 36259): the scene colour before the pass (SubsurfaceInput0)
      // and the blurred half resolution one (SubsurfaceInput1) put together into a new scene colour. Our pass right
      // after it makes Ray Reconstruction's subsurface guide from its inputs and its output (sss_guide.hpp).
      if (ps_has("SubsurfaceInput0_Texture") && ps_has("SubsurfaceInput1_Texture")) {
        const char* names[3] = {"SubsurfaceInput0_Texture", "SceneTexturesStruct_GBufferBTexture",
                                "SceneTexturesStruct_GBufferCTexture"};
        ff7r::ResourceInfo infos[3];
        if (g_reflection.DescribeResources(ps->code, ps->code_size, names, 3, infos)) {
          info.subsurface = true;
          info.subsurface_before = infos[0].binding;
          info.subsurface_gbuffer_b = infos[1].binding;
          info.subsurface_gbuffer_c = infos[2].binding;
          ++g_pipeline_counters.known_subsurface;
        } else {
          NoteLayout("The subsurface recombine's inputs, for Ray Reconstruction's guide", "not all declared");
        }
      }
      // The game's motion blur (20426: 8225 and 8232), whose first draw reads the colour that no blur has touched yet
      // when no depth of field came before it: kept to be blurred after Ray Reconstruction (motion_blur.hpp), or for
      // its guide (blur_guide.hpp).
      if (ps_has("VelocityFlatTexture") && ps_has("VelocityTileTexture")) {
        const char* names[3] = {"ColorTexture", "VelocityFlatTexture", "VelocityTileTexture"};
        ff7r::ResourceInfo infos[3];
        if (g_reflection.DescribeResources(ps->code, ps->code_size, names, 3, infos)) {
          info.blur = Blur::motion;
          info.blur_reads = infos[0].binding;
          info.blur_flat = infos[1].binding;
          info.blur_tile = infos[2].binding;
          const char* context[1] = {"MotionBlurContext"};
          ff7r::Binding globals{0xFF, 0};
          uint32_t at[1] = {};
          if (g_reflection.FindConstants(ps->code, ps->code_size, "$Globals", context, 1, &globals, at) &&
              at[0] == ff7rt::motion_blur::kContextAt)
            info.blur_globals = globals;
          else NoteLayout("The motion blur's constants, for ours after Ray Reconstruction", "not as expected");
          ++g_pipeline_counters.known_blurs[1];
        }
      }
    } else if (cs != nullptr && ff7rt::ContainsName(cs->code, cs->code_size, "AmbientOcclusionTexture")) {
      info.ao_reader = true;  // our pass cannot run at a dispatch: the game's AO stays when it reads first
      ++g_pipeline_counters.known_ao_readers;
    } else if (cs != nullptr && ff7rt::ContainsName(cs->code, cs->code_size, "SourceColor") &&
               ff7rt::ContainsName(cs->code, cs->code_size, "SourceDepth")) {
      // A cutscene's depth of field, its first pass (20426: 8124): the finished scene colour and its depth in, the
      // colour with how far out of focus it is out, whole and at half resolution.
      const char* names[2] = {"SourceColor", "SourceDepth"};
      ff7r::ResourceInfo infos[2];
      if (g_reflection.DescribeResources(cs->code, cs->code_size, names, 2, infos)) {
        info.blur = Blur::depth_of_field;
        info.blur_reads = infos[0].binding;
        ++g_pipeline_counters.known_blurs[0];
      }
    }
    if (cs != nullptr) ClassifyAmbient(dev, layout, *cs, &info);
  }
  if (info.pass == ff7rt::PassKind::kNone && info.draw == Draw::none && !info.meshlet_prop && !info.shadow_depth &&
      !info.sun_projection && !info.local_projection && !info.sun_light && !info.ao_resolve && !info.ao_reader &&
      !info.composite && !info.sample_gi && !info.mist && !info.local_light && !info.ssr && !info.ao_main &&
      !info.ao_blur && !water_shader && !info.subsurface && info.glare_globals.reg == 0xFF && info.blur == Blur::none)
    return;
  if (info.shadow_depth) ++g_pipeline_counters.known_shadow_depth;
  if (info.draw != Draw::none) {
    std::string why;
    info.layout = ff7rt::DrawLayoutOf(g_reflection, info.draw, count, subobjects, &why);
    if (!info.layout.ok) {
      ++g_pipeline_counters.draw_layouts_unknown;
      NoteLayout(info.draw == Draw::skinned ? "A skinned draw's pipeline" : "A GPU scene draw's pipeline", why);
    }
    for (uint32_t i = 0; i < count; ++i)
      if (subobjects[i].type == pipeline_subobject_type::pixel_shader)
        if (const shader_desc* ps = Shader(subobjects[i])) {
          uint64_t digest[2] = {};
          if (ff7r::ContainerDigest(ps->code, ps->code_size, digest)) info.material = digest[0];
        }
  }
  if (info.pass != ff7rt::PassKind::kNone) ++g_pipeline_counters.known_passes[static_cast<int>(info.pass)];
  if (info.draw != Draw::none) ++g_pipeline_counters.known_draws[static_cast<int>(info.draw)];
  if (info.sample_gi) {
    static std::atomic<uint32_t> next{0};
    g_sample_gi_pipelines[next.fetch_add(1, std::memory_order_relaxed) % 4] = pipeline.handle;
  }
  registry.Publish(pipeline.handle, info);
  if (water_shader) QueueWater(dev, pipeline.handle, info, layout, count, subobjects, *water_shader);
}

void InitWaterPipelines(device* dev) {
  dev->create_private_data<WaterPipelines>()->worker.Start();
}

void OnInitPipelineLayout(device* dev, uint32_t count, const pipeline_layout_param* params, pipeline_layout layout) {
  if (t_making_clone || layout.handle == 0 || params == nullptr) return;
  auto* water = dev->get_private_data<WaterPipelines>();
  if (!water) return;
  auto saved = std::make_shared<SavedLayout>();
  saved->params.assign(params, params + count);
  for (pipeline_layout_param& p : saved->params) {
    if ((p.type == pipeline_layout_param_type::descriptor_table ||
         p.type == pipeline_layout_param_type::push_descriptors_with_ranges) &&
        p.descriptor_table.count > 0 && p.descriptor_table.ranges != nullptr) {
      auto& r =
          saved->ranges.emplace_back(p.descriptor_table.ranges, p.descriptor_table.ranges + p.descriptor_table.count);
      p.descriptor_table.ranges = r.data();
    } else if ((p.type == pipeline_layout_param_type::descriptor_table_with_flags ||
                p.type == pipeline_layout_param_type::push_descriptors_with_ranges_and_flags) &&
               p.descriptor_table_with_flags.count > 0 && p.descriptor_table_with_flags.ranges != nullptr) {
      auto& r =
          saved->ranges_flags.emplace_back(p.descriptor_table_with_flags.ranges,
                                           p.descriptor_table_with_flags.ranges + p.descriptor_table_with_flags.count);
      for (descriptor_range_with_flags& range : r) {
        if (range.static_samplers != nullptr && range.count > 0) {
          auto& s = saved->samplers.emplace_back(range.static_samplers, range.static_samplers + range.count);
          range.static_samplers = s.data();
        }
      }
      p.descriptor_table_with_flags.ranges = r.data();
    }
  }
  std::lock_guard lock(water->mutex);
  water->saved[layout.handle] = std::move(saved);
}

void OnDestroyPipelineLayout(device* dev, pipeline_layout layout) {
  // D3D12Core holds its non-recursive root-signature cache lock in a destruction notifier.
  // Retire the cloned signature for device shutdown. Releasing it here could deadlock.
  auto* water = dev->get_private_data<WaterPipelines>();
  if (!water) return;
  std::lock_guard lock(water->mutex);
  water->saved.erase(layout.handle);
  if (const auto it = water->cloned.find(layout.handle); it != water->cloned.end()) {
    water->retired.push_back(it->second.layout);
    water->cloned.erase(it);
  }
}

void ShutdownWaterPipelines(device* dev) {
  auto* water = dev->get_private_data<WaterPipelines>();
  if (!water) return;
  water->worker.Stop();
  std::vector<uint64_t> cloned;
  {
    std::lock_guard lock(water->mutex);
    cloned.swap(water->retired);
    for (const auto& [k, v] : water->cloned) cloned.push_back(v.layout);
    water->cloned.clear();
  }
  for (const uint64_t h : cloned) dev->destroy_pipeline_layout(pipeline_layout{h});
  dev->destroy_private_data<WaterPipelines>();
}

void OnDestroyPipeline(device* dev, pipeline pipeline) {
  for (auto& p : g_sample_gi_pipelines) {
    uint64_t gone = pipeline.handle;
    p.compare_exchange_strong(gone, 0);
  }
  PipelineInfo removed;
  if (!registry.Take(pipeline.handle, removed)) return;
  const uint64_t clones[] = {removed.clone, removed.clone_ours, removed.water_gbuf_pso, removed.water_reflect_pso};
  // The game destroys a pipeline once the GPU is done with it, so with the clones bound in its place too.
  for (const uint64_t clone : clones)
    if (clone != 0) dev->destroy_pipeline(reshade::api::pipeline{clone});
}

}  // namespace ff7rt::addon
