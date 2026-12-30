// Sun shadow, local-light shadow, lamp collection, RT AO, SSR, and shadow-skip lighting hooks; the subsurface
// recombine's (Ray Reconstruction's subsurface guide).
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include "addon_counters.hpp"
#include "addon_passes_internal.hpp"
#include "blur_guide.hpp"
#include "compute.hpp"
#include "gpu_crash.hpp"
#include "motion_blur.hpp"
#include "pass_history.hpp"
#include "scene_fit.hpp"
#include "sss_guide.hpp"
#include "sun_map.hpp"

namespace ff7rt::addon {

namespace {
GuideDemand subsurface;
std::mutex g_lamps_mutex;
ff7rt::lamp_scan::FoundLamps g_found_lamps;  // what glows in the picture and has no lamp of the game's
LampWindow g_lamp_window;
std::vector<ff7rt::lamps::Lamp> g_lamps_logged;
std::vector<uint8_t> g_lamps_recorded;  // (under g_lamps_mutex)

std::mutex g_local_pick_mutex;
ff7rt::lamps::NearestPick g_local_pick;
std::mutex g_sun_copy_mutex;
Microsoft::WRL::ComPtr<ID3D12Resource> g_sun_copy;
Microsoft::WRL::ComPtr<ID3D12Device> g_sun_device;
ff7rt::lamps::KeptList g_kept_lamps;
std::mutex g_level_shadow_mutex;
std::string g_level_shadow_why;
float g_level_shadow_along[3] = {};  // the way its light goes
}  // namespace
void RequestSubsurface() {
  subsurface.Request();
}
uint64_t SubsurfaceDraws() {
  return subsurface.Draws();
}

LampWindow TakeLampWindow(size_t& logged) {
  std::lock_guard lock(g_lamps_mutex);
  logged = g_lamps_logged.size();
  return std::exchange(g_lamp_window, LampWindow{});
}

std::vector<uint8_t> TakeRecordedLamps() {
  std::lock_guard lock(g_lamps_mutex);
  std::vector<uint8_t> result;
  result.swap(g_lamps_recorded);
  return result;
}

void ResetLightPasses() {
  subsurface.Reset();
  {
    std::lock_guard lock(g_sun_copy_mutex);
    g_sun_copy.Reset();
    g_sun_device.Reset();
  }
  {
    std::lock_guard lock(g_local_pick_mutex);
    g_local_pick = {};
  }
  {
    std::lock_guard lock(g_level_shadow_mutex);
    g_level_shadow_why.clear();
    std::fill_n(g_level_shadow_along, 3, 0.0f);
    g_level_shadow_from = 0;
    g_level_shadow_over = 0;
  }
  {
    std::lock_guard lock(g_lamps_mutex);
    g_kept_lamps.Clear();
    g_found_lamps.Clear();
    g_lamp_window = {};
    g_lamps_logged.clear();
    g_lamps_recorded.clear();
  }
}

ShadowReport ReadShadowReport() {
  std::lock_guard lock(g_level_shadow_mutex);
  return {{g_level_shadow_along[0], g_level_shadow_along[1], g_level_shadow_along[2]}, g_level_shadow_why};
}

namespace {
LightingCounters g_lighting_counters;
}  // namespace

const LightingCounters& ReadLightingCounters() {
  return g_lighting_counters;
}

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {

void SkipSun(const std::string& why) {
  ++g_lighting_counters.sun_skipped;
  g_lighting_counters.sun_skip_reason.Set(why);
}

void SkipAo(const std::string& why) {
  ++g_lighting_counters.ao_skipped;
  g_lighting_counters.ao_skip_reason.Set(why);
}

void SkipLocal(const std::string& why) {
  ++g_lighting_counters.local_skipped;
  g_lighting_counters.local_skip_reason.Set(why);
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

// A sun shadow projection draw: its render target is the light attenuation texture (B8G8R8A8 in Kalm; any single-sample
// 2D format is taken, in case another add-on such as RenoDX upgraded it: the pass makes a pipeline per format), in
// RENDER_TARGET now.
void NoteAttenuation(command_list* cmd_list, CommandListData& data) {
  ++g_lighting_counters.sun_projection_draws;
  if (data.rtv_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.attenuation = texture;
  data.attenuation_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  if (data.sun_drawn_in_list) data.local_attenuation_pending = true;
}

// A local-light shadow projection draw (mask 0xC writing .z/.w of LightAttenuationTexture right before a shadowed
// local-light draw): captures the attenuation texture and marks the very next local-light draw as shadowed (Tier 1).
void NoteLocalProjection(command_list* cmd_list, CommandListData& data) {
  ++g_lighting_counters.local_projection_draws;
  if (data.rtv_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.attenuation = texture;
  data.attenuation_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  data.local_attenuation_pending = true;
}

// The game's AO resolve (stage 3): its render target 0 is the AO texture (R8 in Kalm; any single-sample 2D format is
// taken), in RENDER_TARGET now, written over the resolve's viewport. Our AO pass is due at the next reader.
void NoteAoResolve(command_list* cmd_list, CommandListData& data) {
  ++g_lighting_counters.ao_resolves;
  if (data.rtv_count == 0 || data.viewport_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.ao = texture;
  data.ao_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  data.ao_viewport = data.viewports[0];
  data.ao_pending = true;
}

// The buffer bound as the current pixel shader's constant buffer `b`; null when that is no root one we saw set.
const buffer_range* PixelConstants(const CommandListData& data, const ff7r::Layouts* layouts, const ff7r::Binding& b) {
  uint32_t param = 0;
  if (layouts == nullptr || b.reg == 0xFF ||
      !layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, b.reg, b.space, &param) ||
      param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer)
    return nullptr;
  return &data.graphics.buffers[param].range;
}

// How deep in the view (cm) the sun's cascades fade out, and over what way: the farthest of them, of the last frame
// that had one (the game draws them after its map of the whole level).
struct CascadesFade {
  float from = 0, by = 0;
};
std::mutex g_cascades_mutex;
CascadesFade g_cascades_now, g_cascades_last{3650, 1.0f / 1350};  // (every frame looked at had these)

void NoteCascade(CommandListData& data, const buffer_range* globals) {
  if (globals == nullptr) return;
  buffer_range range = *globals;
  range.offset += ff7rt::sun_map::kFadeFromAt;
  CascadesFade fade;
  if (!ReadUploaded(data, range, sizeof(fade), &fade) || !(fade.from > 0) || !(fade.from < 1e6f) || !(fade.by > 0) ||
      !(fade.by <= 1))
    return;
  std::lock_guard lock(g_cascades_mutex);
  if (fade.from > g_cascades_now.from) g_cascades_now = fade;
}

CascadesFade TakeCascades() {
  std::lock_guard lock(g_cascades_mutex);
  if (g_cascades_now.from > 0) g_cascades_last = g_cascades_now;
  g_cascades_now = {};
  return g_cascades_last;
}

// The game's pass over the scene with its shadow map of the whole level, before its draw: into our copy of that map
// (sun_map.hpp) goes what the camera's way has brought within its reach.
void CopyLevelShadow(command_list* cmd_list, CommandListData& data) {
  namespace map = ff7rt::sun_map;
  const CascadesFade fade = TakeCascades();
  const int mode = g_level_shadow.load(std::memory_order_relaxed);
  if (!g_level_shadow_ready.load(std::memory_order_relaxed) || mode == 0 || (!SunOn() && !NeedsProbes())) return;
  const auto skip = [](std::string why) {
    ++g_lighting_counters.level_shadow_skipped;
    std::lock_guard lock(g_level_shadow_mutex);
    g_level_shadow_why = std::move(why);
  };
  if (!data.usable || data.in_render_pass) return skip("the list's state is not known, or it is in a render pass");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no descriptor tracking");
  std::string why;
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, &why)) return skip(why);
  const map::Bindings& bound = data.current.level_shadow;
  map::Inputs in;
  for (uint32_t i = 0; i < map::kBuffers; ++i)
    if (!BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, bound.buffers[i], false, &in.buffers[i]))
      return skip("one of its buffers is in no bound table (" + layouts->Describe(data.graphics.layout) + ")");
  const buffer_range* globals = PixelConstants(data, layouts, bound.globals);
  const buffer_range* view = PixelConstants(data, layouts, data.current.lighting.view);
  uint8_t globals_bytes[map::kGlobalsBytes], view_bytes[FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12];
  if (globals == nullptr || view == nullptr || !ReadUploaded(data, *globals, sizeof(globals_bytes), globals_bytes) ||
      !ReadUploaded(data, *view, sizeof(view_bytes), view_bytes))
    return skip("its constants could not be read");
  map::Light light;
  if (!map::FromGame(globals_bytes, view_bytes, &light)) return skip("its constants make no map we know");
  float camera[3];
  static_assert(FF7RT_VIEW_WORLD_CAMERA_ORIGIN < FF7RT_VIEW_PRE_VIEW_TRANSLATION);
  memcpy(camera, view_bytes + FF7RT_VIEW_WORLD_CAMERA_ORIGIN, sizeof(camera));
  ID3D12Resource* const buffer = ff7rt::gi::LevelBuffer();
  if (buffer == nullptr) return skip("no buffer for it");
  in.map = buffer->GetGPUVirtualAddress();
  // (The test's: from the camera on, whole.)
  in.fade_from = mode == 2 ? -1 : fade.from;
  in.fade_by = mode == 2 ? 1 : fade.by;

  static std::mutex mutex;
  static map::Follower follower;
  std::lock_guard lock(mutex);
  if (!OursRanLately(LightingPass::LevelShadow)) follower.Forget();
  const uint64_t begun = follower.begun();
  const std::vector<map::Part>& parts = follower.Move(light, camera);
  if (parts.empty()) return skip("the camera is at no place in it");
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kLevelShadow);
  ff7rt::compute::Transition(list, buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  map::Record(list, in, follower, parts);
  ff7rt::compute::Transition(list, buffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (compute_set) RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  g_activity.Mark(LightingPass::LevelShadow, g_presents.load(std::memory_order_relaxed));
  g_level_shadow_from.store(fade.from, std::memory_order_relaxed);
  g_level_shadow_over.store(1 / fade.by, std::memory_order_relaxed);
  ++g_lighting_counters.level_shadow_copies;
  {
    std::lock_guard whose(g_level_shadow_mutex);
    for (int i = 0; i < 3; ++i) g_level_shadow_along[i] = static_cast<float>(light.to_map[2][i]);
  }
  if (follower.begun() != begun) ++g_lighting_counters.level_shadow_whole;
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
    } else if (i < data.graphics.buffers.size() && Address(data.graphics.buffers[i].range) != 0) {
      const descriptor_type type = data.graphics.buffers[i].type;
      a.kind = type == descriptor_type::constant_buffer                ? RootArg::Kind::kCbv
               : type == descriptor_type::buffer_shader_resource_view  ? RootArg::Kind::kSrv
               : type == descriptor_type::buffer_unordered_access_view ? RootArg::Kind::kUav
                                                                       : RootArg::Kind::kNone;
      a.value = Address(data.graphics.buffers[i].range);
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

// Prepares inputs, game state, TLAS scene and SceneFit verdict at a light draw (shared by AO, sun, Tier 1 local shadow
// and Tier 2 unshadowed local shadow). On true, AtLightDraw has started pass timing (caller must finish with
// g_manager.AtPassDone and Mark(kBackToGame)). `judge_only`: the scene and its verdict alone, which ask the draw for
// its scene depth and View and no more (a shadow's projection has no G-buffers).
bool PrepareLightPass(command_list* cmd_list, CommandListData& data, ff7rt::screen::Inputs& in,
                      ff7rt::capture::Manager::TimingKind timing, ff7rt::screen::GameState* out_game, std::string* why,
                      bool judge_only = false) {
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
  JudgeFit(list, data, in.depth, in.view, scene);  // our pass discards where our scene does not fit the view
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
      {
        std::lock_guard lock(g_screen_mutex);
        sampled = g_screen_pass.RecordEmissive(list, in, scene_color, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                               1.0f / data.view_pre_exposure, cell, scan);
      }
      if (sampled) ++g_emissive_passes;
      list->OMSetRenderTargets(game.render_target_count, game.render_target_count != 0 ? game.render_targets : nullptr,
                               FALSE, game.depth_stencil.ptr != 0 ? &game.depth_stencil : nullptr);
    }
  }
  if (compute_set) RestoreCompute(list, data.compute);
  return true;
}

// What glows in the picture and has no lamp of the game's (found_lamps.hpp): the scans the GPU is done with, and what
// they found among the lamps of this frame. Under g_lamps_mutex.
void GiveFoundLamps(CommandListData& data, bool camera_cut) {
  if (!g_scan_ready) return;
  ff7rt::lamp_scan::FoundLamps::Settings settings;
  if (const int times = g_found_times.load(std::memory_order_relaxed); times >= 0)
    settings.times = static_cast<float>(times) * 0.01f;
  settings.copies = g_found_copies.load(std::memory_order_relaxed);
  static uint32_t shot = 0;        // (both under the mutex)
  static bool shot_ahead = false;  // the first scan of the last cut's picture is still to come
  if (camera_cut) shot = data.view_frame, shot_ahead = true;
  ff7rt::lamp_scan::Scan scan;
  LampWindow& w = g_lamp_window;
  while (ff7rt::lamp_scan::Read(data.view_frame, &scan)) {
    scan.cut = shot_ahead && static_cast<int32_t>(scan.frame - shot) >= 0;
    if (scan.cut) shot_ahead = false;
    g_found_lamps.Take(scan, settings);
    ++w.scans;
    w.most_cells = std::max(w.most_cells, static_cast<uint32_t>(scan.cells.size()));
    w.asked += scan.asked != 0;
    w.environments += scan.named && !scan.prop;
    w.props += scan.named && scan.prop;
    w.with_copies += scan.all_copies != 0;
  }
  // The game's table of its props has to be there when a lamp's copies are asked for: anew with every shot, and twice a
  // second while there are lamps.
  static uint32_t places_of = 0;
  if (settings.copies && (camera_cut || (g_found_lamps.size() != 0 && data.view_frame - places_of >= 30))) {
    places_of = data.view_frame;
    g_manager.WantPlaces();
  }
  std::vector<ff7rt::lamp_scan::Look> looks;
  std::vector<uint32_t> ids;
  g_found_lamps.Looks(&looks, &ids);
  ff7rt::lamp_scan::LookAt(looks, ids, g_found_lamps.Asks(settings));
  const size_t before = data.drawn_lamps.size();
  g_found_lamps.Give(settings, &data.drawn_lamps);
  w.most_found = std::max(w.most_found, static_cast<uint32_t>(data.drawn_lamps.size() - before));
  w.most_copies = std::max(w.most_copies, static_cast<uint32_t>(g_found_lamps.copies()));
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
    std::lock_guard lock(g_screen_mutex);
    recorded = g_screen_pass.Record(list, in, game, why);
  }
  g_manager.AtPassDone(list, &data.work);
  Mark(list, Marker::kBackToGame);
  if (!recorded)
    ff7rt::screen::RestoreGame(list, game, false, false);  // PrepareLightPass changed compute/PSO/RTV state
  return recorded;
}

// What the game scales its sun by in this view (sun_scale.hpp), from the View bound at the sun's light draw. With
// LampLog, a line when it changes by a twentieth.
ff7rt::SunScale ReadSunScale(CommandListData& data, const ff7r::Layouts* layouts) {
  ff7rt::SunScale scale;
  const buffer_range* view =
      data.current.sun_scaled ? PixelConstants(data, layouts, data.current.lighting.view) : nullptr;
  if (view == nullptr) return scale;
  const auto read = [&](uint32_t offset, size_t size, void* out) {
    buffer_range part = *view;
    part.offset += offset;
    return ReadUploaded(data, part, size, out);
  };
  static_assert(FF7RT_VIEW_FOG_LIGHTS == FF7RT_VIEW_FOG_REGIONS + 64, "the regions' lights follow their places");
  float camera[4], modifier = 1, rows[8][4] = {};
  int count = 0;
  if (!read(FF7RT_VIEW_WORLD_CAMERA_ORIGIN, sizeof(camera), camera) ||
      !read(FF7RT_VIEW_SUN_MODIFIER, sizeof(modifier), &modifier) ||
      !read(FF7RT_VIEW_FOG_CONTEXTS, sizeof(count), &count) || !read(FF7RT_VIEW_FOG_REGIONS, sizeof(rows), rows))
    return scale;
  scale.Read(camera, modifier, count, rows);
  if (g_lamp_log != 0) {
    const auto step = [](float v) { return static_cast<uint64_t>(std::clamp(v, 0.0f, 1000.0f) * 20 + 0.5f); };
    static std::atomic<uint64_t> last{0};
    const uint64_t now = 1 | step(modifier) << 1 | step(scale.Mean()) << 24 | static_cast<uint64_t>(count & 15) << 48;
    if (last.exchange(now, std::memory_order_relaxed) != now)
      g_part.Log(reshade::log::level::info, SunScaleLine(scale));
  }
  return scale;
}

// The sun's light draw, for our ambient light (stage 5 step 2a): its DeferredLightUniforms' Color (+32, lux) and
// Direction (+48, toward the sun), read on the CPU from the game's upload buffer, whether our sun pass runs or not.
bool NoteSunLight(command_list* cmd_list, CommandListData& data) {
  const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
  const buffer_range* light = PixelConstants(data, layouts, data.current.lighting.light);
  float uniforms[28];  // full 112-byte DeferredLightUniforms (stage 7: GameSunRadiance + SourceRadius)
  if (light == nullptr || !ReadUploaded(data, *light, sizeof(uniforms), uniforms)) return false;
  SunLight sun;
  memcpy(sun.rows, uniforms, sizeof(sun.rows));
  memcpy(sun.color, uniforms + 8, 12);
  const float* d = uniforms + 12;
  const float length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (!(length > 0) || !std::isfinite(length)) return false;
  for (int i = 0; i < 3; ++i) sun.to_sun[i] = d[i] / length;
  sun.scale = ReadSunScale(data, layouts);
  if (const buffer_range* view = PixelConstants(data, layouts, data.current.lighting.view); view != nullptr) {
    ViewIdentityOf(data, *view);
    sun.view_frame = data.view_frame;
  }
  sun.last_present = g_presents.load(std::memory_order_relaxed);
  sun.seen = true;
  data.list_sun = sun;
  data.sun_noted_in_list = true;
  g_activity.RecordSun(sun);
  return true;
}

// The light's angular image can change with its draw. Read through its own
// pixel SRV while bound. Only our stamped copy may outlive this command list.
bool CaptureLampPattern(command_list* cmd_list, CommandListData& data, const ff7rt::lamps::GameUniforms& uniforms,
                        ff7rt::lamps::Lamp* lamp) {
  if (!g_manager_ready || !g_screen_ready || !data.usable || data.in_render_pass || data.viewport_count == 0 ||
      data.scissor_count == 0 || !data.current_pipeline || data.topology == D3D_PRIMITIVE_TOPOLOGY_UNDEFINED)
    return false;
  for (float x : uniforms.tangent)
    if (!std::isfinite(x)) return false;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  std::string why;
  D3D12_GPU_DESCRIPTOR_HANDLE source = {};
  if (!layouts || !CanRestore(*layouts, data.graphics, &why, "graphics") ||
      !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, data.current.lamp_pattern, false, &source))
    return false;
  ff7rt::screen::GameState game;
  SaveLightGraphics(data, &game);
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  std::lock_guard lock(g_screen_mutex);
  const uint32_t key = g_lamp_patterns.Take(*lamp, g_presents.load(std::memory_order_relaxed));
  const auto target = g_manager.WriteLampPattern(list, &data.work, key);
  if (target == 0) return false;
  g_screen_pass.RecordLampPattern(list, game, source, target, uniforms.direction, uniforms.tangent, key);
  lamp->key = key;
  return true;
}

// A local light's draw (stage 5's lamps, docs/plan.md "Lamps"): its DeferredLightUniforms read on the CPU from the
// game's upload ring, its lamp kept for this list's SampleGI (and returned for AtLocalLight without a second read).
bool NoteLamp(command_list* cmd_list, CommandListData& data, ff7rt::lamps::GameUniforms* out_uniforms,
              ff7rt::lamps::Lamp* out_lamp) {
  ++g_lighting_counters.lamp_draws;
  const ff7r::Binding& u = data.current.light_uniforms;
  uint32_t param = data.lamp_bind_param;
  if (data.lamp_bind_pipeline != data.current_pipeline || data.lamp_bind_layout != data.graphics.layout.handle) {
    const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
    param = 0xFFFFFFFFu;
    if (layouts != nullptr && u.reg != 0xFF)
      layouts->LocateRootConstantBuffer(data.graphics.layout, shader_stage::pixel, u.reg, u.space, &param);
    data.lamp_bind_pipeline = data.current_pipeline;
    data.lamp_bind_layout = data.graphics.layout.handle;
    data.lamp_bind_param = param;
  }
  ff7rt::lamps::GameUniforms uniforms;
  ff7rt::lamps::Lamp lamp;
  if (param >= data.graphics.buffers.size() || data.graphics.buffers[param].type != descriptor_type::constant_buffer ||
      !ReadUploaded(data, data.graphics.buffers[param].range, sizeof(uniforms), &uniforms)) {
    ++g_lighting_counters.lamp_reads_failed;
    return false;
  }
  if (!ff7rt::lamps::FromUniforms(uniforms, &lamp)) return false;
  if (data.drawn_lamps.size() >= ff7rt::lamps::kMaxGiven) return false;
  if (data.current.lamp_pattern.reg != 0xFF && NeedsProbes() && g_probes_lamps) {
    if (!CaptureLampPattern(cmd_list, data, uniforms, &lamp)) {
      ++g_patterns_failed;
      return false;  // Keep the game's light instead of sampling an unshaped lamp.
    }
    ++g_patterns_saved;
  }
  data.drawn_lamps.push_back(lamp);
  if (out_uniforms != nullptr) *out_uniforms = uniforms;
  if (out_lamp != nullptr) *out_lamp = lamp;
  return true;
}

// This list's lamps into the kept list at its SampleGI (the probes' block), against the View's frustum (its
// TranslatedWorldToClip and PreViewTranslation read on the CPU); new lamps logged once each. With ProbesLamps on, the
// state back for its draw.
void AtSunDraw(command_list* cmd_list, CommandListData& data) {
  ++g_lighting_counters.sun_draws;
  data.sun_drawn_in_list = true;
  data.local_attenuation_pending = false;
  if (!SunOn() || !g_screen_ready || !g_manager_ready || !data.usable) return;
  const Timer timer(kCbLight, kLightSun);
  if (data.attenuation == nullptr) return SkipSun("no sun shadow projection before it in its command list");
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kSun;
  in.target = data.attenuation;
  in.target_state = data.attenuation_state;
  in.normal_bias = g_normal_bias;
  in.normal_scale = g_normal_scale;
  in.light_bias = g_light_bias;
  in.hair_bias = g_hair_bias.load(std::memory_order_relaxed);
  in.hair_lets = g_hair_lets.load(std::memory_order_relaxed);
  // The RR form: each pixel's ray at a random point of the sun's disc a frame (sun_shadow.hlsl).
  in.sun_disc = RrForm(kRrSun);
  in.sun_frame = data.view_frame;
  in.sun_scaled = data.current.sun_scaled && g_sun_scaled.load(std::memory_order_relaxed);
  in.shadow_pair = Profile().UsesQuality(lighting::kShadows);
  in.level_map = LevelShadowMap();
  in.level_alone = g_show_level_shadow.load(std::memory_order_relaxed);
  std::string why;
  if (PassAtLightDraw(cmd_list, data, in, ff7rt::capture::Manager::kSunPass, Marker::kSunPass, &why)) {
    ++g_lighting_counters.sun_passes;
    g_activity.Mark(LightingPass::Sun, g_presents.load(std::memory_order_relaxed));
  } else {
    SkipSun(why);
  }
}

bool LocalSoftEnabled() {
  const int ov = g_local_soft_override.load(std::memory_order_relaxed);
  return ov >= 0 ? ov != 0 : RrForm(kRrSun);
}

// Ensures data.view_clip / data.view_camera are populated from the current draw's pixel View CBV (no-op once read).
void EnsureLightView(command_list* cmd_list, CommandListData& data) {
  if (data.view_clip_valid || !data.current.local_layout) return;
  const buffer_range* view =
      PixelConstants(data, ff7r::Layouts::Of(cmd_list->get_device()), data.current.lighting.view);
  if (view != nullptr) ViewIdentityOf(data, *view);
}

// Projects a local light's CullSphere conservatively to a pixel scissor rectangle inside the render target (and active
// viewport/scissor), plus distance from camera to sphere surface (`edge_dist`, cm). False if behind camera or
// offscreen.
bool ProjectCullSphereToScissor(const CommandListData& data, const ff7rt::lamps::Lamp& lamp, uint32_t rt_w,
                                uint32_t rt_h, D3D12_RECT* out_rect, float* out_edge_dist) {
  const float viewport[4] = {data.viewport_count > 0 ? data.viewports[0].TopLeftX : 0.0f,
                             data.viewport_count > 0 ? data.viewports[0].TopLeftY : 0.0f,
                             data.viewport_count > 0 ? data.viewports[0].Width : static_cast<float>(rt_w),
                             data.viewport_count > 0 ? data.viewports[0].Height : static_cast<float>(rt_h)};
  ff7rt::lamps::Box bounds;
  bounds.left = std::clamp<LONG>(static_cast<LONG>(std::floor(viewport[0])), 0, static_cast<LONG>(rt_w));
  bounds.top = std::clamp<LONG>(static_cast<LONG>(std::floor(viewport[1])), 0, static_cast<LONG>(rt_h));
  bounds.right =
      std::clamp<LONG>(static_cast<LONG>(std::ceil(viewport[0] + viewport[2])), bounds.left, static_cast<LONG>(rt_w));
  bounds.bottom =
      std::clamp<LONG>(static_cast<LONG>(std::ceil(viewport[1] + viewport[3])), bounds.top, static_cast<LONG>(rt_h));
  if (data.scissor_count > 0) {
    bounds.left = std::max<LONG>(bounds.left, data.scissors[0].left);
    bounds.top = std::max<LONG>(bounds.top, data.scissors[0].top);
    bounds.right = std::min<LONG>(bounds.right, data.scissors[0].right);
    bounds.bottom = std::min<LONG>(bounds.bottom, data.scissors[0].bottom);
  }
  ff7rt::lamps::Box box;
  if (!ff7rt::lamps::ScreenBox(lamp, data.view_clip_valid ? data.view_clip : nullptr, data.view_pre_translation,
                               data.view_camera, viewport, bounds, &box, out_edge_dist))
    return false;
  *out_rect = {box.left, box.top, box.right, box.bottom};
  return true;
}

// Local-light shadow pass:
//   - Tier 1 (`data.local_attenuation_pending`): replaces the game's shadow-mapped LightAttenuationTexture directly
//     right before the game's shadowed local-light draw; returns false so the game executes its draw normally.
//   - Tier 2 (a local light without the game's shadow, beside our bounced light or with `g_local_unshadowed`, within
//     the limits of radius, distance and count): the game's draw goes to our scratch target, is copied from there to a
//     buffer and added to SceneColor where the light is seen; returns true to suppress the game's own draw.
bool AtLocalLight(command_list* cmd_list, CommandListData& data, bool have_lamp,
                  const ff7rt::lamps::GameUniforms& uniforms, const ff7rt::lamps::Lamp& lamp,
                  const ff7rt::screen::DrawCall* indexed_draw) {
  const bool is_shadowed = data.local_attenuation_pending;
  data.local_attenuation_pending = false;
  if (is_shadowed) {
    ++g_lighting_counters.local_shadowed_draws;
    if (!LocalOn() || !g_screen_ready || !g_manager_ready || !data.usable || !have_lamp) return false;
    if ((uniforms.context_bits & 0x20000) == 0) return false;
    const Timer timer(kCbLight, kLightLocal);
    if (data.attenuation == nullptr) {
      SkipLocal("no local shadow attenuation texture");
      return false;
    }
    if (!data.current.local_layout) {
      SkipLocal("local light shadow inputs not known");
      return false;
    }
    EnsureLightView(cmd_list, data);
    const D3D12_RESOURCE_DESC desc = data.attenuation->GetDesc();
    D3D12_RECT scissor = {};
    float edge_dist = 0.0f;
    if (!ProjectCullSphereToScissor(data, lamp, static_cast<uint32_t>(desc.Width), desc.Height, &scissor, &edge_dist))
      return false;
    ff7rt::screen::Inputs in;
    in.kind = ff7rt::screen::Kind::kLocal;
    in.target = data.attenuation;
    in.target_state = data.attenuation_state;
    in.normal_bias = g_normal_bias;
    in.normal_scale = g_normal_scale;
    in.light_bias = g_light_bias;
    in.hair_bias = g_hair_bias.load(std::memory_order_relaxed);
    in.hair_lets = g_hair_lets.load(std::memory_order_relaxed);
    in.local_soft = LocalSoftEnabled();
    in.local_frame = data.view_frame;
    in.local_clearance = g_local_clearance;
    in.local_sure_light = in.local_soft ? g_local_sure_light : 0.0f;  // (its noise is Ray Reconstruction's to gather)
    in.own_scissor = true;
    in.scissor = scissor;
    std::string why;
    if (PassAtLightDraw(cmd_list, data, in, ff7rt::capture::Manager::kLocalPass, Marker::kLocalPass, &why)) {
      ++g_lighting_counters.local_passes;
      g_activity.Mark(LightingPass::Local, g_presents.load(std::memory_order_relaxed));
    } else SkipLocal(why);
    return false;
  }

  // Tier 2: ray-traced shadows for large nearby unshadowed room lights, beside our bounced light (or in a test).
  const bool ours = BouncedOn();
  if (indexed_draw == nullptr || !have_lamp || !LocalOn() || !(ours || g_local_unshadowed) || !g_screen_ready ||
      !g_manager_ready || !data.usable || !data.current.local_layout)
    return false;
  const float radius = lamp.inv_radius > 0.0f ? 1.0f / lamp.inv_radius : 0.0f;
  if (radius < g_local_unshadowed_min_radius) return false;
  if (data.rtv_count == 0) return false;
  ID3D12Resource* scene_color = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (scene_color == nullptr) return false;
  EnsureLightView(cmd_list, data);
  const D3D12_RESOURCE_DESC sc_desc = scene_color->GetDesc();
  D3D12_RECT box = {};
  float edge_dist = 0.0f;
  if (!ProjectCullSphereToScissor(data, lamp, static_cast<uint32_t>(sc_desc.Width), sc_desc.Height, &box, &edge_dist))
    return false;
  if (edge_dist > g_local_unshadowed_max_dist) return false;
  const buffer_range* view =
      PixelConstants(data, ff7r::Layouts::Of(cmd_list->get_device()), data.current.lighting.view);
  const bool cut = view != nullptr && data.current.view_cut && FramesSinceCut(data, *view) == 0;
  {
    std::lock_guard lock(g_local_pick_mutex);
    const float screens =
        float(box.right - box.left) * float(box.bottom - box.top) / (float(sc_desc.Width) * float(sc_desc.Height));
    if (!g_local_pick.Take(data.view_frame, cut, edge_dist, screens, g_local_unshadowed_max_count,
                           g_local_unshadowed_max_screens))
      return false;
  }

  const Timer timer(kCbLight, kLightLocal);
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kLocalComposite;
  in.normal_bias = g_normal_bias;
  in.normal_scale = g_normal_scale;
  in.light_bias = g_light_bias;
  in.hair_bias = g_hair_bias.load(std::memory_order_relaxed);
  in.hair_lets = g_hair_lets.load(std::memory_order_relaxed);
  in.local_soft = LocalSoftEnabled();
  in.local_frame = data.view_frame;
  in.local_clearance = g_local_unshadowed_clearance;
  in.local_sure_light = in.local_soft ? g_local_sure_light : 0.0f;
  ff7rt::screen::GameState game;
  std::string why;
  if (!PrepareLightPass(cmd_list, data, in, ff7rt::capture::Manager::kLocalPass, &game, &why)) {
    SkipLocal(why);
    return false;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  bool recorded = false;
  Mark(list, Marker::kLocalPass);
  {
    std::lock_guard lock(g_screen_mutex);
    recorded = g_screen_pass.RecordLocalUnshadowed(list, in, game, scene_color, box, *indexed_draw, &why);
  }
  g_manager.AtPassDone(list, &data.work);
  Mark(list, Marker::kBackToGame);
  if (!recorded) {
    if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);
    SkipLocal(why);
    return false;
  }
  ++g_lighting_counters.local_unshadowed_passes;
  g_activity.Mark(LightingPass::Local, g_presents.load(std::memory_order_relaxed));
  return true;
}

// Stage 6: the game's SSR draw: its render target 0 is the SSR texture the composite reads (R16G16B16A16 in Kalm), in
// RENDER_TARGET now.
void NoteSsr(command_list* cmd_list, CommandListData& data) {
  ++g_lighting_counters.ssr_draws;
  if (data.rtv_count == 0) return;
  device* dev = cmd_list->get_device();
  ID3D12Resource* texture = PlainTarget(dev, data.rtvs[0]);
  if (texture == nullptr) return;
  data.ssr_texture = texture;
  data.ssr_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  // Its scene depth, G-buffers and motion vectors for our reflections' passes at the composite (all or none).
  data.ssr_depth = data.ssr_gbuffer_a = data.ssr_gbuffer_b = data.ssr_velocity = {};
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (!data.current.ssr_inputs) ++g_ssr_unmoved;
  if (!data.current.ssr_inputs || layouts == nullptr) return;
  D3D12_GPU_DESCRIPTOR_HANDLE handles[4] = {};
  const ff7r::Binding bindings[4] = {data.current.ssr_depth, data.current.ssr_gbuffer_a, data.current.ssr_gbuffer_b,
                                     data.current.ssr_velocity};
  for (int i = 0; i < 4; ++i)
    if (!BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, bindings[i], false, &handles[i])) return;
  data.ssr_depth = handles[0];
  data.ssr_gbuffer_a = handles[1];
  data.ssr_gbuffer_b = handles[2];
  data.ssr_velocity = handles[3];
}

// A pass of the game's that ours replace (docs/plan.md, "The game's passes ours replace, as the default"): its draw
// recorded by us under our scene's fit predicate, so that it runs only where our scene does not fit the view, and, with
// `clear` 0 or more, its render target 0 cleared to that in its place where the scene fits; the original then
// suppressed. False, nothing recorded, in a render pass (the predicate's barriers) or without the scene's fit.
bool ReplaceWhereFits(command_list* cmd_list, const CommandListData& data, const ff7rt::screen::DrawCall& draw,
                      float clear) {
  if (data.in_render_pass || !g_fit_ready.load(std::memory_order_relaxed) || (clear >= 0 && data.rtv_count == 0))
    return false;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  ff7rt::scene_fit::BeginPredicate(list, ff7rt::scene_fit::Run::kWhereNotFits);
  if (draw.indexed)
    list->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.vertex_offset,
                               draw.first_instance);
  else list->DrawInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.first_instance);
  if (clear >= 0) {
    ff7rt::scene_fit::Predicate(list, ff7rt::scene_fit::Run::kWhereFits);
    const float color[4] = {clear, clear, clear, clear};
    list->ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(data.rtvs[0])}, color, 0, nullptr);
  }
  ff7rt::scene_fit::EndPredicate(list);
  return true;
}

// The game's sun drawn by it with ours for its shadow, on their cast too. The artists take the sun off it for some
// shots (sun_scale.hlsli), and the game's own shader follows that by a number in the View. So where our scene fits the
// view the draw is recorded with a copy of the View in which the number is 1. True: the original is to be suppressed.
bool DrawWholeSun(command_list* cmd_list, const CommandListData& data, const ff7rt::screen::DrawCall& draw) {
  constexpr uint64_t kBytes = 16384, kFrom = FF7RT_VIEW_SUN_MODIFIER;
  static_assert(kFrom + 4 < kBytes);
  const float dimmer = data.list_sun.scale.marked;
  if (!data.list_sun.scale.known || dimmer == 1 || data.in_render_pass || !g_fit_ready.load(std::memory_order_relaxed))
    return false;
  const buffer_range* view =
      PixelConstants(data, ff7r::Layouts::Of(cmd_list->get_device()), data.current.lighting.view);
  if (view == nullptr || view->buffer.handle == 0) return false;
  UINT param = 0;
  while (&data.graphics.buffers[param].range != view) ++param;
  auto* from = reinterpret_cast<ID3D12Resource*>(view->buffer.handle);
  const uint64_t width = from->GetDesc().Width;
  if (view->offset + kFrom + 4 >= width) return false;
  const uint64_t bytes = std::min(kBytes, width - view->offset) & ~uint64_t{15};
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList2> list2;
  if (FAILED(list->QueryInterface(IID_PPV_ARGS(&list2)))) return false;
  // Retain a local reference while recording. Device teardown releases the cached reference.
  Microsoft::WRL::ComPtr<ID3D12Resource> copy;
  {
    Microsoft::WRL::ComPtr<ID3D12Device> now;
    if (FAILED(from->GetDevice(IID_PPV_ARGS(&now)))) return false;
    std::lock_guard lock(g_sun_copy_mutex);
    if (g_sun_device != now) {
      g_sun_copy.Attach(ff7rt::compute::MakeBuffer(now.Get(), D3D12_HEAP_TYPE_DEFAULT, kBytes, D3D12_RESOURCE_FLAG_NONE,
                                                   D3D12_RESOURCE_STATE_COMMON));
      g_sun_device = g_sun_copy ? now : nullptr;
    }
    copy = g_sun_copy;
    if (!copy) return false;
  }
  const auto turn = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b = {};
    b.Transition = {copy.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list->ResourceBarrier(1, &b);
  };
  turn(D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyBufferRegion(copy.Get(), 0, from, view->offset, kFrom);
  list->CopyBufferRegion(copy.Get(), kFrom + 4, from, view->offset + kFrom + 4, bytes - kFrom - 4);
  const D3D12_WRITEBUFFERIMMEDIATE_PARAMETER whole = {copy->GetGPUVirtualAddress() + kFrom, 0x3F800000u};  // 1.0f
  list2->WriteBufferImmediate(1, &whole, nullptr);
  turn(D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
  const auto record = [&] {
    if (draw.indexed)
      list->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.vertex_offset,
                                 draw.first_instance);
    else list->DrawInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.first_instance);
  };
  ff7rt::scene_fit::BeginPredicate(list, ff7rt::scene_fit::Run::kWhereNotFits);
  record();
  ff7rt::scene_fit::Predicate(list, ff7rt::scene_fit::Run::kWhereFits);
  list->SetGraphicsRootConstantBufferView(param, copy->GetGPUVirtualAddress());
  record();
  ff7rt::scene_fit::EndPredicate(list);
  list->SetGraphicsRootConstantBufferView(param, from->GetGPUVirtualAddress() + view->offset);
  turn(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER, D3D12_RESOURCE_STATE_COMMON);
  ++g_lighting_counters.whole_suns;
  return true;
}

}  // namespace

void ScanForLamps(ID3D12GraphicsCommandList* list, const CommandListData& data, ff7rt::lamp_scan::Inputs in) {
  if (!g_scan_ready || !g_probes_lamps) return;
  LARGE_INTEGER now = {}, frequency = {};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&frequency);
  in.frame = data.view_frame;
  memcpy(in.camera, data.view_camera, sizeof(in.camera));
  in.seconds = static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
  (void)ff7rt::lamp_scan::Record(list, in);
}

bool AtSubsurfaceDrawImpl(command_list* cmd_list, CommandListData& data, void (*issue_draw)(void*), void* ctx) {
  if (!subsurface.NextDraw() || !g_sss_ready.load(std::memory_order_relaxed) ||
      !g_sss_guide.load(std::memory_order_relaxed))
    return false;
  const auto skip = [&](std::string why) {
    ++g_lighting_counters.sss_skipped;
    NoteIssue(PassIssue::Subsurface, std::move(why));
    return false;
  };
  if (!data.usable || data.in_render_pass || data.rtv_count == 0)
    return skip("no render target known, or drawn inside a render pass");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no descriptor tracking");
  // Our pass is a compute pass: the game's compute state, when it set one in this list (its blurs' dispatches come
  // right before this draw), goes back after it.
  std::string why;
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, &why)) return skip(why);
  const PipelineInfo& p = data.current;
  ff7rt::sss_guide::Inputs in;
  if (!BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.subsurface_before, false, &in.before) ||
      !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.subsurface_gbuffer_b, false, &in.gbuffer_b) ||
      !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.subsurface_gbuffer_c, false, &in.gbuffer_c))
    return skip("the recombine's textures are in no bound table (" + layouts->Describe(data.graphics.layout) + ")");
  in.after = PlainTarget(dev, data.rtvs[0]);
  if (in.after == nullptr) return skip("the recombine's render target is not a plain 2D texture");
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  issue_draw(ctx);
  Mark(list, Marker::kSubsurfaceGuide);
  if (ff7rt::sss_guide::Record(list, in, &why)) {
    if (compute_set) RestoreCompute(list, data.compute);
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
    ++g_lighting_counters.sss_passes;
  } else {
    skip(why);  // (nothing of ours was recorded)
  }
  Mark(list, Marker::kBackToGame);
  return true;
}

void AtBlur(command_list* cmd_list, CommandListData& data) {
  const uint64_t present = g_presents.load(std::memory_order_relaxed);
  const PipelineInfo& p = data.current;
  const bool draw = p.blur == Blur::motion;
  // The motion blur comes after Ray Reconstruction where it can: its colour is then not one that a blur has touched.
  const bool after = draw && g_motion_blur_ready.load(std::memory_order_relaxed) &&
                     g_blur_after.load(std::memory_order_relaxed) && p.blur_globals.reg != 0xFF &&
                     ff7rt::motion_blur::Asked(present);
  if (after) {
    ff7rt::motion_blur::DrawnInto(data.rtv_count == 0 ? nullptr : PlainTarget(cmd_list->get_device(), data.rtvs[0]));
    if (!ff7rt::motion_blur::Wanted(present)) return;
  } else if (!g_blur_ready.load(std::memory_order_relaxed) || !g_blur_guide.load(std::memory_order_relaxed) ||
             !ff7rt::blur_guide::Wanted(present)) {
    return;
  }
  const auto skip = [&](std::string why) {
    ++g_blur_skipped;
    NoteIssue(PassIssue::Blur, std::move(why));
  };
  if (!data.usable || data.in_render_pass) return skip("its list's state is not known");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no descriptor tracking");
  std::string why;
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, &why)) return skip(why);
  D3D12_GPU_DESCRIPTOR_HANDLE sharp = {};
  if (!BoundEntry(dev, *layouts, draw ? data.graphics : data.compute,
                  draw ? shader_stage::pixel : shader_stage::compute, p.blur_reads, false, &sharp))
    return skip("its colour is in no bound table (" +
                layouts->Describe(draw ? data.graphics.layout : data.compute.layout) + ")");
  ff7rt::motion_blur::Inputs in;
  if (after) {
    in.color = sharp;
    const buffer_range* globals = PixelConstants(data, layouts, p.blur_globals);
    if (globals == nullptr ||
        !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.blur_flat, false, &in.velocity_flat) ||
        !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.blur_tile, false, &in.velocity_tile))
      return skip("the motion blur's velocities or constants are not bound as expected (" +
                  layouts->Describe(data.graphics.layout) + ")");
    in.globals = reinterpret_cast<ID3D12Resource*>(globals->buffer.handle)->GetGPUVirtualAddress() + globals->offset;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, after ? Marker::kMotionBlur : Marker::kBlurGuide);
  if (after ? ff7rt::motion_blur::Keep(list, in, present, &why) : ff7rt::blur_guide::Keep(list, sharp, present, &why)) {
    if (compute_set) RestoreCompute(list, data.compute);
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
    ++g_lighting_counters.blurs_kept[draw ? 1 : 0];
  } else {
    skip(why);  // (nothing of ours was recorded)
  }
  Mark(list, Marker::kBackToGame);
}

// kept lamps for the probes' rays (*address, *count), else none. `camera_cut`: this frame's view is another shot's,
// so the lamps it brings were not switched on, and come at once (lamps::KeptList::NewView). Whether it brought or took
// any: the caches' light of the last shot goes then (probes::NewShot).
bool UpdateLamps(CommandListData& data, const buffer_range& view, D3D12_GPU_VIRTUAL_ADDRESS* address, uint32_t* count,
                 D3D12_GPU_VIRTUAL_ADDRESS* remap_address, uint32_t* prev_count, bool camera_cut) {
  *address = 0;
  *count = 0;
  if (remap_address != nullptr) *remap_address = 0;
  if (prev_count != nullptr) *prev_count = 0;
  static_assert(FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP == 0, "the View is read from its start");
  uint8_t bytes[FF7RT_VIEW_PRE_VIEW_TRANSLATION + 12];
  float clip[16], pre[3];
  const bool frustum = data.current.gi_view_clip && ReadUploaded(data, view, sizeof(bytes), bytes);
  if (frustum) {
    memcpy(clip, bytes, sizeof(clip));
    memcpy(pre, bytes + FF7RT_VIEW_PRE_VIEW_TRANSLATION, sizeof(pre));
  }
  LARGE_INTEGER now = {}, frequency = {};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&frequency);
  const double seconds = static_cast<double>(now.QuadPart) / static_cast<double>(frequency.QuadPart);
  std::vector<std::string> lines;
  bool other_lamps = false;
  {
    std::lock_guard lock(g_lamps_mutex);
    if (frustum) GiveFoundLamps(data, camera_cut);
    const bool keep = (g_bounce_test.load(std::memory_order_relaxed) & kKeepLastShot) != 0;
    ff7rt::lamps::Settings settings;
    settings.next_shot = keep ? -1 : ff7rt::probes::NextShot();
    settings.white = data.view_pre_exposure > 0 ? 1 / data.view_pre_exposure : 0.0f;
    if (const int times = g_lamp_times.load(std::memory_order_relaxed); times >= 0)
      settings.lift.times = static_cast<float>(times) * 0.01f;
    if (const int most = g_lamp_most.load(std::memory_order_relaxed); most >= 0)
      settings.lift.most = static_cast<float>(most);
    if (const int nit = g_lamp_nit.load(std::memory_order_relaxed); nit >= 0)
      settings.lift.a_nit = static_cast<float>(nit) * 0.01f;
    if (const int gleam = g_lamp_gleam.load(std::memory_order_relaxed); gleam >= 0)
      settings.lift.gleam = static_cast<float>(gleam) * 0.01f;
    if (const int fire = g_fire_times.load(std::memory_order_relaxed); fire >= 0)
      settings.lift.fire = static_cast<float>(fire) * 0.01f;
    if (const int candle = g_candle_share.load(std::memory_order_relaxed); candle > 0)
      settings.lift.candle = static_cast<float>(candle) * 0.001f;
    if (camera_cut) g_kept_lamps.NewView(settings.next_shot);
    if (frustum && g_lamp_log > 2 && g_lamps_recorded.size() < kLampsRecordedMost) {
      ff7rt::lamps::Recorded r{seconds, {}, {}, {}, camera_cut, static_cast<uint32_t>(data.drawn_lamps.size())};
      memcpy(r.clip, clip, sizeof(r.clip));
      memcpy(r.pre, pre, sizeof(r.pre));
      memcpy(r.camera, data.view_camera, sizeof(r.camera));
      const auto* head = reinterpret_cast<const uint8_t*>(&r);
      const auto* lamps = reinterpret_cast<const uint8_t*>(data.drawn_lamps.data());
      g_lamps_recorded.insert(g_lamps_recorded.end(), head, head + sizeof(r));
      g_lamps_recorded.insert(g_lamps_recorded.end(), lamps, lamps + r.count * sizeof(ff7rt::lamps::Lamp));
    }
    if (frustum) {
      g_kept_lamps.Update(data.drawn_lamps, clip, pre, data.view_camera, seconds, settings);
    } else {
      // No frustum to keep lamps out of view by: this frame's alone, at once (no fades: the list starts anew).
      const float none[16] = {};
      const float zero[3] = {};
      settings.fade_seconds = 0;
      g_kept_lamps.Clear();
      g_kept_lamps.Update(data.drawn_lamps, none, zero, data.view_camera, seconds, settings);
      g_kept_lamps.NewView();  // (no view to tell the next frame's lamps from the ones a turn brings)
      ++g_lamp_window.no_frustum;
    }
    const ff7rt::lamps::Stats& s = g_kept_lamps.stats();
    other_lamps = s.cut != 0;
    if (other_lamps) ff7rt::probes::NewShot(s.cut_low, s.cut_high);
    LampWindow& w = g_lamp_window;
    ++w.updates;
    w.most_drawn = std::max(w.most_drawn, s.drawn);
    w.most_kept = std::max(w.most_kept, s.kept);
    w.most_marked = std::max(w.most_marked, s.marked);
    w.most_gone = std::max(w.most_gone, s.gone);
    w.most_fading_in = std::max(w.most_fading_in, s.fading_in);
    w.most_fading_out = std::max(w.most_fading_out, s.fading_out);
    w.came += s.came;
    w.came_at_once += s.came_at_once;
    w.new_views += s.new_view;
    w.dropped_in_view += s.dropped_in_view;
    w.dropped_far += s.dropped_far;
    w.dropped_old += s.dropped_old;
    w.dropped_shot += s.dropped_shot;
    w.moved += s.moved;
    w.over += s.over;
    w.most_lifted = std::max(w.most_lifted, s.lifted);
    w.strongest = std::max(w.strongest, s.strongest);
    w.white = s.white;
    const auto log_lamp = [&](const std::string& what, const ff7rt::lamps::Lamp& l) {
      double d = 0;
      for (int a = 0; a < 3; ++a) d += (l.position[a] - data.view_camera[a]) * (l.position[a] - data.view_camera[a]);
      const int cone = static_cast<int>(std::acos(std::clamp(l.spot_cos, -1.0f, 1.0f)) * 57.29578f);
      char line[448];
      snprintf(line, sizeof(line),
               "%s: %s at %.0f %.0f %.0f cm (world), %.1f m from the camera, radius %.0f cm, colour %.0f %.0f %.0f, "
               "source %.0f cm%s.%s%s",
               what.c_str(),
               l.spot_cos > -2     ? "a spot"
               : l.FoundKey() != 0 ? "found in the picture"
                                   : "a point light",
               l.position[0], l.position[1], l.position[2], std::sqrt(d) / 100, 1 / l.inv_radius, l.color[0],
               l.color[1], l.color[2], l.source_radius,
               l.spot_cos > -2 ? (", cone " + std::to_string(cone) + " degrees").c_str() : "",
               l.extra > 0   ? " Broad, unshadowed."
               : l.extra < 0 ? " Shadowed."
                             : "",
               l.spot_cos > -2 || !(l.spot_scale > 0) ? ""
               : l.direction[0] == 0
                   ? (" Given " + std::to_string(l.spot_scale) + " times its light as soft light only.").c_str()
                   : (" Given " + std::to_string(l.spot_scale) + " times its light beside it, its own ending after " +
                      std::to_string(static_cast<int>(1 / l.direction[0])) + " cm.")
                         .c_str());
      lines.push_back(line);
    };
    for (const ff7rt::lamps::Lamp& l : data.drawn_lamps) {
      if (g_lamps_logged.size() >= kLampsLogged) break;
      if (std::any_of(g_lamps_logged.begin(), g_lamps_logged.end(),
                      [&](const ff7rt::lamps::Lamp& k) { return ff7rt::lamps::SameLight(k, l); }))
        continue;
      g_lamps_logged.push_back(l);
      // (Without LampLog counted for the window's "lamps seen" alone.)
      if (g_lamp_log != 0) log_lamp("A lamp (" + std::to_string(g_lamps_logged.size()) + ")", l);
    }
    if (g_lamp_log > 1 && NewShot()) {
      lines.push_back("A new shot: " + std::to_string(s.drawn) + " lamps drawn, " + std::to_string(s.kept) + " kept, " +
                      std::to_string(s.dropped_in_view + s.dropped_shot) + " of the last shot's let go. View frame " +
                      std::to_string(data.view_frame) + ", " + std::to_string(s.cut) + " lamps changed.");
      for (const ff7rt::lamps::Lamp& l : g_kept_lamps.lamps())
        log_lamp((l.marked & FF7RT_LAMP_NOT_DRAWN) != 0 ? "  kept" : "  drawn", l);
    }
    // The kept lamps and those lately gone (lamps build 4: their marks let the probes follow a lamp's coming and
    // going).
    if (g_probes_lamps && !g_kept_lamps.given().empty()) {
      *count = static_cast<uint32_t>(g_kept_lamps.given().size());
      ff7rt::lamps::GridStats grid;
      *address = ff7rt::probes::UploadLamps(g_kept_lamps.given().data(), *count, true, &grid, data.view_camera);
      if (*address == 0) *count = 0;
      if (*count != 0) {  // under g_lamps_mutex, in the window above
        w.grid_entries = std::max(w.grid_entries, grid.entries);
        w.grid_most = std::max(w.grid_most, grid.most);
        w.grid_near = std::max(w.grid_near, grid.near_entries);
        w.grid_near_side = std::min(w.grid_near_side, grid.near_side);
        w.grid_near_lifted = std::max(w.grid_near_lifted, grid.near_lifted);
        w.grid_most_own = std::max(w.grid_most_own, grid.most_own);
        w.grid_most_lifted = std::max(w.grid_most_lifted, grid.most_lifted);
        w.grid_coarsened += grid.coarsened != 0;
        w.grid_none += grid.dims[0] == 0;
        w.grid_cell = std::max(w.grid_cell, grid.cell);
        if (remap_address != nullptr && prev_count != nullptr && !g_kept_lamps.remap().empty()) {
          const uint32_t prev_n = static_cast<uint32_t>(g_kept_lamps.remap().size());
          *remap_address =
              ff7rt::direct_light::UploadRemap(g_kept_lamps.remap().data(), prev_n, g_kept_lamps.before().data(),
                                               static_cast<uint32_t>(g_kept_lamps.before().size()));
          *prev_count = *remap_address != 0 ? prev_n : 0u;
        }
      }
    }
  }
  data.drawn_lamps.clear();
  // (Their lines: written by the add-on's background thread. In this callback each took 5-15 ms of the frame while
  // the game streamed: the frame spikes of the first seconds of a run, 2026-12-09.)
  for (const std::string& line : lines) g_part.Log(reshade::log::level::info, line);
  return other_lamps;
}

// The sun's light draw: its view's scene, then our visibility into the light attenuation texture, then the game's
// The AO texture's first reader after the game's resolve in this list (stage 3; Kalm: the first local light's draw, or
// the sun's draw when no local light comes first): our AO into the texture, over the resolve's viewport, before the
// draw reads it. Once per resolve: the later readers (the other lights, the sun, the ambient composite) read ours. A
// dispatch (the composite) cannot take our pass: the game's AO stays when it reads first.
void AtAoReader(command_list* cmd_list, CommandListData& data, bool dispatch) {
  data.ao_pending = false;
  ++g_lighting_counters.ao_first_readers;
  const bool ao = AoOn();
  // Capture emission before the first light even for reflections alone. PT samples the unlit
  // colour later, at its direct-light pass. Never replace the game's AO just to get at materials.
  if (!g_screen_ready || !g_manager_ready || !data.usable || Profile().Path() || (!ao && !NeedsProbes())) return;
  const Timer timer(kCbLight, kLightAo);
  if (dispatch) return SkipAo("its first reader is a dispatch");
  if (!data.current.ao_layout) return SkipAo("its first reader's bindings are not the known ones");
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kAo;
  in.target = data.ao;
  in.target_state = data.ao_state;
  in.ao_rays = AoRayCount();
  in.ao_radius = g_ao_radius.load(std::memory_order_relaxed);
  if (ProbesLight()) {  // the probes hold the larger enclosures: the AO the occlusion finer than they are at each point
    in.ao_probe_spacing_factor = g_probes_ao_spacing;
    ff7rt::probes::CascadesForAo(in.ao_probe_spacings, in.ao_probe_reach, in.ao_probe_z_shift);
  }
  in.ao_normal_bias = g_ao_normal_bias;
  in.ao_normal_scale = g_ao_normal_scale;
  in.ao_strength = g_ao_strength.load(std::memory_order_relaxed);
  in.ao_power = g_ao_power;
  in.hair_lets = g_hair_lets.load(std::memory_order_relaxed);
  in.own_rect = true;
  in.viewport = data.ao_viewport;
  std::string why;
  if (!ao) {
    ff7rt::screen::GameState game;
    if (PrepareLightPass(cmd_list, data, in, ff7rt::capture::Manager::kAoPass, &game, &why)) {
      auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
      g_manager.AtPassDone(list, &data.work);
      ff7rt::screen::RestoreGame(list, game, false, false);
      Mark(list, Marker::kBackToGame);
    } else {
      SkipAo(why);
    }
    return;
  }
  if (PassAtLightDraw(cmd_list, data, in, ff7rt::capture::Manager::kAoPass, Marker::kAoPass, &why)) {
    ++g_lighting_counters.ao_passes;
    g_activity.Mark(LightingPass::Ao, g_presents.load(std::memory_order_relaxed));
  } else {
    SkipAo(why);
  }
}

// Path tracing takes the game's lights away by the verdict on our scene, so it judges the view before the first of
// them, as ray tracing's passes do at theirs. (Until 2026-12-24 it judged at SampleGI, after the lights: they had gone
// by the frame before's verdict, and the first frame of a cut to a place our scene did not have yet was lit by its
// lamps without a shadow, one bright flash. DirectLightPT keeps that way for a draw whose bindings are not known.)
void JudgeForLights(command_list* cmd_list, CommandListData& data) {
  data.direct_judge_asked = true;
  std::string why = "the first draw's bindings are not the known ones";
  ff7rt::screen::Inputs in;
  in.kind = ff7rt::screen::Kind::kAo;
  ff7rt::screen::GameState game;
  if (data.current.judge_layout &&
      PrepareLightPass(cmd_list, data, in, ff7rt::capture::Manager::kAoPass, &game, &why, true)) {
    auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    g_manager.AtPassDone(list, &data.work);
    ff7rt::screen::RestoreGame(list, game, false, false);
    Mark(list, Marker::kBackToGame);
    data.direct_judged = true;
    ++g_lighting_counters.direct_judged_first;
    return;
  }
  ++g_lighting_counters.direct_judged_late;
  NoteIssue(PassIssue::Judgement, why);
}

// The view's base colour where a light's draw binds it, for the marks made at SampleGI (MarkPixels).
void NoteColour(command_list* cmd_list, CommandListData& data) {
  const LightLayout& l = data.current.lighting;
  if (l.gbuffer_c.reg == 0xFF || l.view.reg == 0xFF || !data.usable) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  const buffer_range* view = layouts != nullptr ? PixelConstants(data, layouts, l.view) : nullptr;
  if (view == nullptr) return;
  ViewIdentityOf(data, *view);
  if (data.view_key == 0 || (data.colour_view_key == data.view_key && data.colour_frame == data.view_frame)) return;
  if (!BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, l.gbuffer_c, false, &data.colour)) return;
  data.colour_view_key = data.view_key;
  data.colour_frame = data.view_frame;
}

// At a draw (`draw` its arguments): the sun's, local lights', and AO's notes and passes, and SSR's note. Returns true
// when the draw is a lighting/projection draw (not a character/prop caster draw). `*suppress_draw` is set true when
// Tier 2 local shadows already executed the game's draw into our scratch RT and composited it onto SceneColor, and for
// the game's passes ours replace, recorded under our scene's fit predicate (ReplaceWhereFits).
bool AtLightingDraw(command_list* cmd_list, CommandListData& data, const ff7rt::screen::DrawCall& draw,
                    bool* suppress_draw) {
  bool scratch = false;
  bool& suppress = suppress_draw != nullptr ? *suppress_draw : scratch;
  const bool lights = data.current.sun_projection || data.current.local_projection || data.current.local_light ||
                      data.current.sun_light;
  if (lights && !data.direct_view_asked) {
    data.direct_view_asked = true;
    data.direct_view = g_direct_view.load();
    data.direct_lights = DirectLightsWanted();
    if (data.direct_lights == 0 || !g_direct_ready.load(std::memory_order_relaxed) ||
        (g_capture_test.load(std::memory_order_relaxed) & 128u) ||
        !data.direct_view.Lately(g_presents.load(std::memory_order_relaxed)))
      data.direct_view = {};
  }
  // Which of the game's lights our one pass gives in place of its draws, in this view.
  const uint32_t skip =
      lights && data.viewport_count && data.direct_view.Covers(data.viewports[0].Width, data.viewports[0].Height)
          ? data.direct_lights
          : 0u;
  const bool skip_lamps = (skip & kDirectLamps) != 0, skip_sun = (skip & kDirectSun) != 0;
  if (skip != 0 && !data.direct_judge_asked && !data.in_render_pass) JudgeForLights(cmd_list, data);
  if ((data.current.local_light || data.current.sun_light) && PathTracedActive()) NoteColour(cmd_list, data);
  if (data.current.sun_projection) {
    NoteAttenuation(cmd_list, data);
    if (data.current.level_shadow.known) CopyLevelShadow(cmd_list, data);
    else if (data.current.cascade_globals.reg != 0xFF)
      NoteCascade(data, PixelConstants(data, ff7r::Layouts::Of(cmd_list->get_device()), data.current.cascade_globals));
    // Where ours replace it, the texture starts the frame at 1 (docs/recon.md) until ours write it.
    if (((g_skip_sun_projection.load(std::memory_order_relaxed) && SunOn() && OursRanLately(LightingPass::Sun)) ||
         skip_sun) &&
        ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      ++g_lighting_counters.skipped_sun_projections;
      suppress = true;
    }
    return true;
  }
  if (data.current.local_projection) {
    NoteLocalProjection(cmd_list, data);
    if (skip_lamps && ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      ++g_lighting_counters.skipped_local_projections;
      suppress = true;
    }
    return true;
  }
  if (data.current.ssr) {
    NoteSsr(cmd_list, data);
    // Where ours replace it: no reflection of the game's (alpha 0, the composite takes its captures), ours over it.
    if (g_skip_ssr.load(std::memory_order_relaxed) && ReflectionsOn() && OursRanLately(LightingPass::Reflections) &&
        ReplaceWhereFits(cmd_list, data, draw, 0.0f)) {
      ++g_lighting_counters.skipped_ssr;
      suppress = true;
      return true;
    }
  }
  // The AO chain goes under the predicate from its main draw (the judgement it meets is the frame before's: ours judge
  // at the first light pass, after the chain), its blurs with it; its resolve's place, where the scene fits, the AO
  // texture unoccluded (1), ours over it at the first reader. The resolve's second target, the history the next frame's
  // main draw reads, keeps what it had there.
  if (data.current.ao_main && g_skip_ao.load(std::memory_order_relaxed) && AoOn() && OursRanLately(LightingPass::Ao) &&
      ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
    data.ao_chain_skipped = true;
    ++g_lighting_counters.skipped_ao_draws;
    suppress = true;
    return true;
  }
  if (data.ao_chain_skipped && data.current.ao_blur && !data.current.ao_resolve &&
      ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
    ++g_lighting_counters.skipped_ao_draws;
    suppress = true;
    return true;
  }
  if (data.current.ao_resolve) {
    NoteAoResolve(cmd_list, data);
    if (data.ao_chain_skipped) {
      data.ao_chain_skipped = false;
      if (ReplaceWhereFits(cmd_list, data, draw, 1.0f)) {
        ++g_lighting_counters.skipped_ao_resolves;
        suppress = true;
        return true;
      }
    }
  }
  ff7rt::lamps::GameUniforms lamp_uniforms = {};
  ff7rt::lamps::Lamp lamp = {};
  bool have_lamp = false;
  if (data.current.local_light) have_lamp = NoteLamp(cmd_list, data, &lamp_uniforms, &lamp);
  if (data.current.ao_reader && data.ao_pending) AtAoReader(cmd_list, data, false);
  if (data.current.local_light) {
    if (have_lamp && lamp.FromNowhere() && BouncedOn()) {
      data.drawn_lamps.pop_back();
      suppress = ReplaceWhereFits(cmd_list, data, draw, -1.0f);
      return true;
    }
    // An unreadable light is absent from our sampling list. Keep the game draw.
    if (skip_lamps && have_lamp && ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      data.direct_skipped_lights = true;
      data.local_attenuation_pending = false;
      ++g_lighting_counters.skipped_local_lights;
      suppress = true;
      return true;
    }
    if (AtLocalLight(cmd_list, data, have_lamp, lamp_uniforms, lamp, draw.indexed ? &draw : nullptr) &&
        suppress_draw != nullptr)
      *suppress_draw = true;
    return true;
  }
  if (data.current.sun_light) {
    const bool have_sun = NeedsProbes() && NoteSunLight(cmd_list, data);
    if (skip_sun && have_sun && ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
      // A recent sun from another list may light probes, but may never
      // replace a direct draw we did not actually suppress.
      data.direct_has_sun = true;
      memcpy(data.direct_sun_rows, data.list_sun.rows, sizeof(data.direct_sun_rows));
      data.direct_sun_scaled = data.current.sun_scaled;
      data.sun_drawn_in_list = true;
      data.local_attenuation_pending = false;
      data.direct_skipped_lights = true;
      ++g_lighting_counters.skipped_sun_lights;
      suppress = true;
      return true;
    }
    AtSunDraw(cmd_list, data);
    if (have_sun && BouncedOn() && DrawWholeSun(cmd_list, data, draw)) suppress = true;
  }
  return data.current.sun_light;
}

// skip_shadows: a shadow map's depth draw or dispatch skipped after our scene has recorded it (1 every map, 2 the sun's
// atlas, 3 the lamps'). Whose map it is by its shape: the sun's cascades share one atlas wider than tall (8760: 4096 x
// 2048), a lamp's map is square (2048).
bool SkipShadow(command_list* cmd_list, CommandListData& data) {
  if (!LightingOn()) return false;
  const uint32_t mode = g_skip_shadows.load(std::memory_order_relaxed);
  if (mode == 0) return false;
  if (mode == 1) return true;
  if (data.dsv == 0) return false;
  if (data.shadow_dsv != data.dsv) {
    device* dev = cmd_list->get_device();
    const resource texture = dev->get_resource_from_view(resource_view{data.dsv});
    data.shadow_dsv = data.dsv;
    data.shadow_dsv_kind = 0;
    if (texture.handle != 0) {
      const resource_desc desc = dev->get_resource_desc(texture);
      data.shadow_dsv_kind = desc.texture.width > desc.texture.height ? 1 : 2;
    }
  }
  return data.shadow_dsv_kind == (mode == 2 ? 1 : 2);
}

}  // namespace ff7rt::addon
