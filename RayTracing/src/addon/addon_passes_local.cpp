// Selection, scissoring and recording of shadowed and unshadowed local lights.
// SPDX-License-Identifier: MIT

#include "addon/addon_counters.hpp"
#include "addon/light_pass_internal.hpp"
#include "gpu/compute.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {
LocalLightCounters counters;
}  // namespace
const LocalLightCounters& ReadLocalLightCounters() {
  return counters;
}

namespace {
std::mutex g_local_pick_mutex;
ff7rt::lamps::NearestPick g_local_pick;
void SkipLocal(const std::string& why) {
  ++counters.local_skipped;
  counters.local_skip_reason.Set(why);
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

}  // namespace
void ResetLocalLights() {
  std::lock_guard lock(g_local_pick_mutex);
  g_local_pick = {};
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
    ++counters.local_shadowed_draws;
    if (!LocalOn() || !g_screen.Ready() || !g_manager_ready || !data.usable || !have_lamp) return false;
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
      ++counters.local_passes;
      g_activity.Mark(LightingPass::Local, g_presents.load(std::memory_order_relaxed));
    } else SkipLocal(why);
    return false;
  }

  // Tier 2: ray-traced shadows for large nearby unshadowed room lights, beside our bounced light (or in a test).
  const bool ours = BouncedOn();
  if (indexed_draw == nullptr || !have_lamp || !LocalOn() || !(ours || g_local_unshadowed) || !g_screen.Ready() ||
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
  recorded = g_screen.Record([&](screen::Pass& pass) {
    return pass.RecordLocalUnshadowed(list, in, game, scene_color, box, *indexed_draw, &why);
  });
  g_manager.AtPassDone(list, &data.work);
  Mark(list, Marker::kBackToGame);
  if (!recorded) {
    if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);
    SkipLocal(why);
    return false;
  }
  ++counters.local_unshadowed_passes;
  g_activity.Mark(LightingPass::Local, g_presents.load(std::memory_order_relaxed));
  return true;
}

}  // namespace ff7rt::addon
