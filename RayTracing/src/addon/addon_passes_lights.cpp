// Route lighting draws, handle sun and ambient occlusion, and suppress replaced draws.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include "addon/addon_counters.hpp"
#include "addon/light_pass_internal.hpp"
#include "addon/pass_history.hpp"
#include "direct/sun_map.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu/compute.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {
CascadeHistory cascades;
std::mutex follower_mutex;
ff7rt::sun_map::Follower follower;
std::mutex g_sun_copy_mutex;
Microsoft::WRL::ComPtr<ID3D12Resource> g_sun_copy;
Microsoft::WRL::ComPtr<ID3D12Device> g_sun_device;
std::mutex g_level_shadow_mutex;
std::string g_level_shadow_why;
float g_level_shadow_along[3] = {};  // the way its light goes
}  // namespace
void ResetLightPasses() {
  cascades.Reset();
  {
    std::lock_guard lock(follower_mutex);
    follower.Forget();
  }
  ResetReconstructionGuides();
  ResetLocalLights();
  ResetLampCollection();
  {
    std::lock_guard lock(g_sun_copy_mutex);
    g_sun_copy.Reset();
    g_sun_device.Reset();
  }
  {
    std::lock_guard lock(g_level_shadow_mutex);
    g_level_shadow_why.clear();
    std::fill_n(g_level_shadow_along, 3, 0.0f);
    g_level_shadow_from = 0;
    g_level_shadow_over = 0;
  }
}

ShadowReport ReadShadowReport() {
  std::lock_guard lock(g_level_shadow_mutex);
  return {{g_level_shadow_along[0], g_level_shadow_along[1], g_level_shadow_along[2]}, g_level_shadow_why};
}

namespace {
LightingCounters counters;
}  // namespace

const LightingCounters& ReadLightingCounters() {
  return counters;
}

namespace {

void SkipSun(const std::string& why) {
  ++counters.sun_skipped;
  counters.sun_skip_reason.Set(why);
}

void SkipAo(const std::string& why) {
  ++counters.ao_skipped;
  counters.ao_skip_reason.Set(why);
}

// A sun shadow projection draw: its render target is the light attenuation texture (B8G8R8A8 in Kalm; any single-sample
// 2D format is taken, in case another add-on such as RenoDX upgraded it: the pass makes a pipeline per format), in
// RENDER_TARGET now.
void NoteAttenuation(command_list* cmd_list, CommandListData& data) {
  ++counters.sun_projection_draws;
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
  ++counters.local_projection_draws;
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
  ++counters.ao_resolves;
  if (data.rtv_count == 0 || data.viewport_count == 0) return;
  ID3D12Resource* texture = PlainTarget(cmd_list->get_device(), data.rtvs[0]);
  if (texture == nullptr) return;
  data.ao = texture;
  data.ao_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
  data.ao_viewport = data.viewports[0];
  data.ao_pending = true;
}

void NoteCascade(CommandListData& data, const buffer_range* globals) {
  if (globals == nullptr) return;
  buffer_range range = *globals;
  range.offset += ff7rt::sun_map::kFadeFromAt;
  CascadeHistory::Fade fade;
  if (ReadUploaded(data, range, sizeof(fade), &fade)) cascades.Observe(fade);
}

// The game's pass over the scene with its shadow map of the whole level, before its draw: into our copy of that map
// (sun_map.hpp) goes what the camera's way has brought within its reach.
void CopyLevelShadow(command_list* cmd_list, CommandListData& data) {
  namespace map = ff7rt::sun_map;
  const auto fade = cascades.Take();
  const int mode = g_level_shadow.load(std::memory_order_relaxed);
  if (!g_level_shadow_ready.load(std::memory_order_relaxed) || mode == 0 || (!SunOn() && !NeedsProbes())) return;
  const auto skip = [](std::string why) {
    ++counters.level_shadow_skipped;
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

  std::lock_guard lock(follower_mutex);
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
  ++counters.level_shadow_copies;
  {
    std::lock_guard whose(g_level_shadow_mutex);
    for (int i = 0; i < 3; ++i) g_level_shadow_along[i] = static_cast<float>(light.to_map[2][i]);
  }
  if (follower.begun() != begun) ++counters.level_shadow_whole;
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

// The sun's light draw: its view's scene, then our visibility into the light attenuation texture, then the game's
// state back for its draw.
void AtSunDraw(command_list* cmd_list, CommandListData& data) {
  ++counters.sun_draws;
  data.sun_drawn_in_list = true;
  data.local_attenuation_pending = false;
  if (!SunOn() || !g_screen.Ready() || !g_manager_ready || !data.usable) return;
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
    ++counters.sun_passes;
    g_activity.Mark(LightingPass::Sun, g_presents.load(std::memory_order_relaxed));
  } else {
    SkipSun(why);
  }
}

// Stage 6: the game's SSR draw: its render target 0 is the SSR texture the composite reads (R16G16B16A16 in Kalm), in
// RENDER_TARGET now.
void NoteSsr(command_list* cmd_list, CommandListData& data) {
  ++counters.ssr_draws;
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
                      float clear, bool direct = false) {
  if (data.in_render_pass || !g_fit_ready.load(std::memory_order_relaxed) || (clear >= 0 && data.rtv_count == 0))
    return false;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  if (direct) ff7rt::scene_fit::BeginDirectDraw(list);
  else ff7rt::scene_fit::BeginPredicate(list, ff7rt::scene_fit::Run::kWhereNotFits);
  if (draw.indexed)
    list->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.vertex_offset,
                               draw.first_instance);
  else list->DrawInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.first_instance);
  if (clear >= 0) {
    ff7rt::scene_fit::Predicate(list, ff7rt::scene_fit::Run::kWhereFits);
    const float color[4] = {clear, clear, clear, clear};
    list->ClearRenderTargetView(D3D12_CPU_DESCRIPTOR_HANDLE{static_cast<SIZE_T>(data.rtvs[0])}, color, 0, nullptr);
  }
  if (direct) ff7rt::scene_fit::EndDirectDraw(list);
  else ff7rt::scene_fit::EndPredicate(list);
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
  ++counters.whole_suns;
  return true;
}

}  // namespace

// The AO texture's first reader after the game's resolve in this list (stage 3; Kalm: the first local light's draw, or
// the sun's draw when no local light comes first): our AO into the texture, over the resolve's viewport, before the
// draw reads it. Once per resolve: the later readers (the other lights, the sun, the ambient composite) read ours. A
// dispatch (the composite) cannot take our pass: the game's AO stays when it reads first.
void AtAoReader(command_list* cmd_list, CommandListData& data, bool dispatch) {
  data.ao_pending = false;
  ++counters.ao_first_readers;
  const bool ao = AoOn();
  // Capture emission before the first light even for reflections alone. PT samples the unlit
  // colour later, at its direct-light pass. Never replace the game's AO just to get at materials.
  if (!g_screen.Ready() || !g_manager_ready || !data.usable || Profile().Path() || (!ao && !NeedsProbes())) return;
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
    ++counters.ao_passes;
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
    ++counters.direct_judged_first;
    return;
  }
  ++counters.direct_judged_late;
  NoteIssue(PassIssue::Judgement, why);
}

// The view's base colour where a light's draw binds it, for the body marks and the first bounce at a cut.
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
  if (lights && data.direct_pending) data.ClearDirectView();
  if (lights && !data.direct_view_asked) {
    data.direct_view_asked = true;
    data.direct_view = g_direct_view.load();
    data.direct_lights = DirectLightsWanted();
    if (data.direct_lights == 0 || !g_direct_ready.load(std::memory_order_relaxed) ||
        (g_capture_test.load(std::memory_order_relaxed) & 128u) ||
        !data.direct_view.Lately(g_presents.load(std::memory_order_relaxed)))
      data.direct_view = {};
    if (data.direct_lights && data.direct_view.Lately(g_presents.load(std::memory_order_relaxed))) {
      data.direct_ticket =
          ff7rt::direct_light::Reserve(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()));
      if (!data.direct_ticket || !data.ReserveProbes()) {
        data.direct_ticket.reset();
        data.direct_view = {};
      }
    }
  }
  // Which of the game's lights our one pass gives in place of its draws, in this view.
  const uint32_t skip = lights && data.direct_ticket && data.viewport_count &&
                                data.direct_view.Covers(data.viewports[0].Width, data.viewports[0].Height)
                            ? data.direct_lights
                            : 0u;
  if (skip != 0 && !data.direct_judge_asked && !data.in_render_pass) JudgeForLights(cmd_list, data);
  static_assert(ff7rt::probes::kUploadViews <= ff7rt::scene_fit::kDirectViews);
  if (skip && !data.in_render_pass && data.direct_bank == UINT32_MAX &&
      ff7rt::scene_fit::PrepareDirect(reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native()),
                                      data.probe_bank.bank))
    data.direct_bank = data.probe_bank.bank;
  const bool armed = data.direct_bank != UINT32_MAX;
  const bool skip_lamps = armed && (skip & kDirectLamps), skip_sun = armed && (skip & kDirectSun);
  if ((data.current.local_light || data.current.sun_light) && (PathTracedActive() || NeedsProbes()))
    NoteColour(cmd_list, data);
  if (data.current.sun_projection) {
    NoteAttenuation(cmd_list, data);
    if (data.current.level_shadow.known) CopyLevelShadow(cmd_list, data);
    else if (data.current.cascade_globals.reg != 0xFF)
      NoteCascade(data, PixelConstants(data, ff7r::Layouts::Of(cmd_list->get_device()), data.current.cascade_globals));
    // Where ours replace it, the texture starts the frame at 1 (docs/recon.md) until ours write it.
    if (((g_skip_sun_projection.load(std::memory_order_relaxed) && SunOn() && OursRanLately(LightingPass::Sun)) ||
         skip_sun) &&
        ReplaceWhereFits(cmd_list, data, draw, -1.0f, skip_sun)) {
      ++counters.skipped_sun_projections;
      suppress = true;
    }
    return true;
  }
  if (data.current.local_projection) {
    NoteLocalProjection(cmd_list, data);
    if (skip_lamps && ReplaceWhereFits(cmd_list, data, draw, -1.0f, true)) {
      ++counters.skipped_local_projections;
      suppress = true;
    }
    return true;
  }
  if (data.current.ssr) {
    NoteSsr(cmd_list, data);
    // Where ours replace it: no reflection of the game's (alpha 0, the composite takes its captures), ours over it.
    if (g_skip_ssr.load(std::memory_order_relaxed) && ReflectionsOn() && OursRanLately(LightingPass::Reflections) &&
        ReplaceWhereFits(cmd_list, data, draw, 0.0f)) {
      ++counters.skipped_ssr;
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
    ++counters.skipped_ao_draws;
    suppress = true;
    return true;
  }
  if (data.ao_chain_skipped && data.current.ao_blur && !data.current.ao_resolve &&
      ReplaceWhereFits(cmd_list, data, draw, -1.0f)) {
    ++counters.skipped_ao_draws;
    suppress = true;
    return true;
  }
  if (data.current.ao_resolve) {
    NoteAoResolve(cmd_list, data);
    if (data.ao_chain_skipped) {
      data.ao_chain_skipped = false;
      if (ReplaceWhereFits(cmd_list, data, draw, 1.0f)) {
        ++counters.skipped_ao_resolves;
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
    if (skip_lamps && have_lamp && ReplaceWhereFits(cmd_list, data, draw, -1.0f, true)) {
      data.direct_skipped_lights = true;
      data.local_attenuation_pending = false;
      ++counters.skipped_local_lights;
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
    if (skip_sun && have_sun && ReplaceWhereFits(cmd_list, data, draw, -1.0f, true)) {
      // A recent sun from another list may light probes, but may never
      // replace a direct draw we did not actually suppress.
      data.direct_has_sun = true;
      memcpy(data.direct_sun_rows, data.list_sun.rows, sizeof(data.direct_sun_rows));
      data.direct_sun_scaled = data.current.sun_scaled;
      data.sun_drawn_in_list = true;
      data.local_attenuation_pending = false;
      data.direct_skipped_lights = true;
      ++counters.skipped_sun_lights;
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
