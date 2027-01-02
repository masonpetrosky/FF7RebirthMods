// Capture the game bindings, prepare the scene and restore state around a lighting pass.
// SPDX-License-Identifier: MIT

#include "addon/light_pass_internal.hpp"
#include "addon/native_leaf_scope.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu/compute.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

// The buffer bound as the current pixel shader's constant buffer `b`; null when that is no root one we saw set.
const buffer_range* PixelConstants(const CommandListData& data, const ff7r::Layouts* layouts, const ff7r::Binding& b) {
  uint32_t param = 0;
  if (layouts == nullptr || b.reg == 0xFF ||
      !layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, b.reg, b.space, &param) ||
      param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
    return nullptr;
  return &data.graphics.buffers[param].range;
}

// A plain 2D texture (one sample, one layer) behind a render target view, or null.
ID3D12Resource* PlainTarget(device* dev, uint64_t rtv) {
  if (rtv == 0) return nullptr;
  const resource r = dev->get_resource_from_view(resource_view{rtv});
  if (r.handle == 0) return nullptr;
  auto* texture = reinterpret_cast<ID3D12Resource*>(r.handle);
  const D3D12_RESOURCE_DESC desc = texture->GetDesc();
  return desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && desc.SampleDesc.Count == 1 &&
                 desc.DepthOrArraySize == 1
             ? texture
             : nullptr;
}

void SaveLightGraphics(const CommandListData& data, ff7rt::screen::GameState* out_game) {
  // The game's state as it set it in this list.
  ff7rt::screen::GameState& game = *out_game;
  game = {};
  using RootArg = ff7rt::screen::GameState::RootArg;
  game.root_signature = reinterpret_cast<ID3D12RootSignature*>(data.graphics.layout.handle);
  const size_t params =
      std::max({data.graphics.tables.size(), data.graphics.buffers.size(), data.graphics.constants.size()});
  game.args.resize(params);
  for (size_t i = 0; i < params; ++i) {
    RootArg& a = game.args[i];
    if (i < data.graphics.tables.size() && data.graphics.tables[i].handle != 0) {
      a.kind = RootArg::Kind::kTable;
      a.value = data.graphics.tables[i].handle;
    } else if (i < data.graphics.buffers.size() && data.graphics.buffers[i].address != 0) {
      const descriptor_type type = data.graphics.buffers[i].type;
      a.kind = type == descriptor_type::constant_buffer                ? RootArg::Kind::kCbv
               : type == descriptor_type::buffer_shader_resource_view  ? RootArg::Kind::kSrv
               : type == descriptor_type::buffer_unordered_access_view ? RootArg::Kind::kUav
                                                                       : RootArg::Kind::kNone;
      a.value = data.graphics.buffers[i].address;
    } else if (i < data.graphics.constants.size() && !data.graphics.constants[i].empty()) {
      a.kind = RootArg::Kind::kConstants;
      a.constants = data.graphics.constants[i];
    }
  }
  game.pipeline = reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline);
  game.topology = data.topology;
  game.render_target_count = data.rtv_count;
  for (uint32_t i = 0; i < data.rtv_count; ++i) game.render_targets[i].ptr = static_cast<SIZE_T>(data.rtvs[i]);
  game.depth_stencil.ptr = static_cast<SIZE_T>(data.dsv);
  game.viewport_count = data.viewport_count;
  game.scissor_count = data.scissor_count;
  memcpy(game.viewports, data.viewports, sizeof(game.viewports));
  memcpy(game.scissors, data.scissors, sizeof(game.scissors));
}

bool PrepareLightPass(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                      ff7rt::capture::Manager::TimingKind timing, ff7rt::screen::GameState* out_game, std::string* why,
                      bool judge_only) {
  if (data.in_render_pass) {
    *why = "drawn inside a render pass";
    return false;
  }
  if (data.rtv_count == 0) {
    *why = "no render targets known";
    return false;
  }
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) {
    *why = "no descriptor tracking";
    return false;
  }
  if (!CanRestore(*layouts, data.graphics, why, "graphics")) return false;
  const LightLayout& l = data.current.lighting;
  // The game's descriptors of the scene depth and G-buffers A and B in its pixel shader's table.
  const auto table_entry = [&](const ff7r::Binding& b, D3D12_GPU_DESCRIPTOR_HANDLE* handle) {
    ff7r::Layouts::Slot slot;
    if (!layouts->LocateShaderResource(data.graphics.layout, data.graphics.tables, shader_stage::pixel, b.reg, b.space,
                                       &slot) ||
        slot.param >= data.graphics.tables.size() || data.graphics.tables[slot.param].handle == 0)
      return false;
    handle->ptr = data.graphics.tables[slot.param].handle + uint64_t{slot.binding} * g_srv_increment;
    return true;
  };
  if (!table_entry(l.depth, &in.depth) ||
      (!judge_only && (!table_entry(l.gbuffer_a, &in.gbuffer_a) || !table_entry(l.gbuffer_b, &in.gbuffer_b)))) {
    *why = "the scene depth or G-buffers are in no bound table (" + layouts->Describe(data.graphics.layout) + ")";
    return false;
  }
  // Stage 4: G-buffer C for the sections' albedo when the draw binds it (without it the pass samples nothing).
  if (l.gbuffer_c.reg == 0xFF || !table_entry(l.gbuffer_c, &in.gbuffer_c)) in.gbuffer_c = {};
  in.hair_gleam = BouncedOn();
  if (l.gbuffer_d.reg == 0xFF || !table_entry(l.gbuffer_d, &in.gbuffer_d)) in.gbuffer_d = {};
  const buffer_range* view = PixelConstants(data, layouts, l.view);
  const buffer_range* light = PixelConstants(data, layouts, l.light);
  in.view = view != nullptr ? Address(*view) : 0;
  in.light = light != nullptr ? Address(*light) : 0;
  const bool needs_light = !judge_only && in.kind != ff7rt::screen::Kind::kAo;
  if (in.view == 0 || (needs_light && in.light == 0)) {
    *why = "no View or DeferredLightUniforms constant buffer";
    return false;
  }
  ViewIdentityOf(data, *view);  // the view whose scene the rays trace
  const uint64_t view_key = data.view_key;
  in.ao_frame = data.view_frame & 0xFFFFu;  // the AO's rays move on with the game's frame
  in.ao_white = RrForm(kRrAo);              // the RR form: white noise a pixel and frame
  in.sun_frame = data.view_frame;
  in.shadow_pair = Profile().UsesQuality(lighting::kShadows);
  in.local_frame = data.view_frame;
  // Skin's rays, more than the others'; more still after a cut, when Ray Reconstruction has no history to clean with.
  const uint32_t tests = g_pt_debug.load(std::memory_order_relaxed);
  const uint32_t since_cut = data.current.view_cut ? FramesSinceCut(data, *view) : 255u;
  if (since_cut == 0) g_manager.NoteShot(data.view_frame);
  in.skin_rays_shift = in.kind == ff7rt::screen::Kind::kAo ? ff7rt::probes::SubsurfaceAoRaysShift(since_cut, tests)
                       : in.kind == ff7rt::screen::Kind::kSun
                           ? ff7rt::probes::SubsurfaceRaysShift(since_cut, in.shadow_pair ? 1u : 0u, tests)
                           : ff7rt::probes::SubsurfaceLampRaysShift(since_cut, in.shadow_pair, tests);
  in.skin_white = (tests & 256u) != 0;
  in.pairs = in.kind == ff7rt::screen::Kind::kSun ? 0u : PairsOr(1);  // (the sun's disc is too small to need them)
  SaveLightGraphics(data, out_game);
  ff7rt::screen::GameState& game = *out_game;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  // The view's scene is built at its first light draw that asks (a compute pass and the TLAS): the game's compute
  // state, when it set one in this list, goes back after it (none before the light draws in Kalm's lighting list).
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, why)) return false;
  ff7rt::capture::Manager::SceneView scene;
  Mark(list, Marker::kSceneAtLight);
  // (The heap of the draw's own table is the one bound here: the list's own characters and props drawn before this
  // point are staged through it for the scene, capture::Manager::AtLightDraw.)
  if (!g_manager.AtLightDraw(list, &data.work, in.view, view_key, &scene, why, timing,
                             HeapOfCached(dev, data, in.depth.ptr))) {
    // (It may have run passes of ours before it gave up.)
    if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);
    if (compute_set) RestoreCompute(list, data.compute);
    Mark(list, Marker::kBackToGame);
    return false;
  }
  {
    LeafScope leaf_scope(dev, data);
    JudgeFit(list, data, in.depth, in.view, scene);
  }  // our pass discards where our scene does not fit the view
  if (!judge_only) MarkPixels(list, data, in.depth, in.gbuffer_a, in.gbuffer_b, in.gbuffer_c, in.view, scene, timing);
  in.TakeScene(scene);
  in.fit = ff7rt::scene_fit::Address();
  // Sample pre-lamp SceneColor (base-pass emissive only) once per view right before the first light draw (AtAoReader).
  // Unbind RTVs before transitioning SceneColor out of RENDER_TARGET for CopyTextureRegion, then rebind them after so
  // callers that skip screen_pass::Record (e.g. PathTraced AtAoReader) never draw into a decompressed/unbound RTV.
  if (!judge_only && in.kind == ff7rt::screen::Kind::kAo && NeedsProbes() &&
      scene.sample_cell != ff7rt::survey::kNoSampleCell && g_emissive_reflections.load(std::memory_order_relaxed) &&
      data.view_pre_exposure > 0.0f && data.rtv_count > 0) {
    if (ID3D12Resource* scene_color = PlainTarget(dev, data.rtvs[0])) {
      static std::atomic<uint32_t> emissive_samplings{0};
      const uint32_t cell =
          ff7rt::survey::SectionEmissiveCell(emissive_samplings.fetch_add(1, std::memory_order_relaxed));
      list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
      bool sampled = false;
      const auto scan = [&](D3D12_GPU_VIRTUAL_ADDRESS rows, uint32_t pitch, uint32_t width, uint32_t height) {
        ff7rt::lamp_scan::Inputs scan_in;
        scan_in.depth = in.depth;
        scan_in.rows = rows;
        scan_in.rows_pitch = pitch;
        scan_in.width = width;
        scan_in.height = height;
        scan_in.pre_exposure = data.view_pre_exposure;
        scan_in.view = in.view;
        scan_in.tlas = in.tlas;
        scan_in.fit = in.fit;
        scan_in.instances = scene.instances;
        scan_in.instance_count = scene.environment_instances;
        scan_in.places = scene.places;
        ScanForLamps(list, data, scan_in);
      };
      sampled = g_screen.Record([&](screen::Pass& pass) {
        return pass.RecordEmissive(list, in, scene_color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                   1.0f / data.view_pre_exposure, cell, scan);
      });
      if (sampled) ++g_emissive_passes;
      list->OMSetRenderTargets(game.render_target_count, game.render_target_count != 0 ? game.render_targets : nullptr,
                               FALSE, game.depth_stencil.ptr != 0 ? &game.depth_stencil : nullptr);
    }
  }
  if (compute_set) RestoreCompute(list, data.compute);
  return true;
}

// Our pass of `in.kind` at a light draw (AO, sun, or Tier 1 local shadow), with the bindings of the draw's pipeline:
// the view's scene, then our pass into in.target, then the game's state back for its draw.
bool PassAtLightDraw(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                     ff7rt::capture::Manager::TimingKind timing, Marker marker, std::string* why) {
  ff7rt::screen::GameState game;
  if (!PrepareLightPass(cmd_list, data, in, timing, &game, why)) return false;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  bool recorded = false;
  Mark(list, marker);
  {
    LeafScope leaf_scope(cmd_list->get_device(), data);
    recorded = g_screen.Record([&](screen::Pass& pass) { return pass.Record(list, in, game, why); });
  }
  g_manager.AtPassDone(list, &data.work);
  Mark(list, Marker::kBackToGame);
  if (!recorded)
    ff7rt::screen::RestoreGame(list, game, false, false);  // PrepareLightPass changed compute/PSO/RTV state
  return recorded;
}

}  // namespace ff7rt::addon
