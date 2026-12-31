// Read lamp uniforms and patterns, track discovered lights and upload the kept list.
// SPDX-License-Identifier: MIT

#include "addon/addon_counters.hpp"
#include "addon/light_pass_internal.hpp"
#include "gpu/compute.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {
LampCounters counters;
}  // namespace
const LampCounters& ReadLampCounters() {
  return counters;
}

namespace {
std::mutex g_lamps_mutex;
ff7rt::lamp_scan::FoundLamps g_found_lamps;  // what glows in the picture and has no lamp of the game's
LampWindow g_lamp_window;
std::vector<ff7rt::lamps::Lamp> g_lamps_logged;
std::vector<uint8_t> g_lamps_recorded;  // (under g_lamps_mutex)
ff7rt::lamps::KeptList g_kept_lamps;
// Guarded by g_lamps_mutex. A pending scan must not survive a device change.
uint32_t shot = 0, places_of = 0;
bool shot_ahead = false;

// What glows in the picture and has no lamp of the game's (found_lamps.hpp): the scans the GPU is done with, and what
// they found among the lamps of this frame. Under g_lamps_mutex.
void GiveFoundLamps(CommandListData& data, bool camera_cut) {
  if (!g_scan_ready) return;
  ff7rt::lamp_scan::FoundLamps::Settings settings;
  if (const int times = g_found_times.load(std::memory_order_relaxed); times >= 0)
    settings.times = static_cast<float>(times) * 0.01f;
  settings.copies = g_found_copies.load(std::memory_order_relaxed);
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

// The light's angular image can change with its draw. Read through its own
// pixel SRV while bound. Only our stamped copy may outlive this command list.
bool CaptureLampPattern(command_list* cmd_list, CommandListData& data, const ff7rt::lamps::GameUniforms& uniforms,
                        ff7rt::lamps::Lamp* lamp) {
  if (!g_manager_ready || !g_screen.Ready() || !data.usable || data.in_render_pass || data.viewport_count == 0 ||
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
  return g_screen.Pattern(*lamp, g_presents.load(std::memory_order_relaxed), [&](screen::Pass& pass, uint32_t key) {
    const auto target = g_manager.WriteLampPattern(list, &data.work, key);
    if (target == 0) return false;
    pass.RecordLampPattern(list, game, source, target, uniforms.direction, uniforms.tangent, key);
    lamp->key = key;
    return true;
  });
}

}  // namespace
// A local light's draw (stage 5's lamps, docs/plan.md "Lamps"): its DeferredLightUniforms read on the CPU from the
// game's upload ring, its lamp kept for this list's SampleGI (and returned for AtLocalLight without a second read).
bool NoteLamp(command_list* cmd_list, CommandListData& data, ff7rt::lamps::GameUniforms* out_uniforms,
              ff7rt::lamps::Lamp* out_lamp) {
  ++counters.lamp_draws;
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
    ++counters.lamp_reads_failed;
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

void ResetLampCollection() {
  std::lock_guard lock(g_lamps_mutex);
  g_kept_lamps.Clear();
  g_found_lamps.Clear();
  g_lamp_window = {};
  g_lamps_logged.clear();
  g_lamps_recorded.clear();
  shot = places_of = 0;
  shot_ahead = false;
}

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

// This list's lamps into the kept list at its SampleGI (the probes' block), against the View's frustum (its
// TranslatedWorldToClip and PreViewTranslation read on the CPU); new lamps logged once each. With ProbesLamps on, the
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
        if (data.direct_ticket && remap_address != nullptr && prev_count != nullptr && !g_kept_lamps.remap().empty()) {
          const uint32_t prev_n = static_cast<uint32_t>(g_kept_lamps.remap().size());
          *remap_address =
              ff7rt::direct_light::UploadRemap(g_kept_lamps.remap().data(), prev_n, g_kept_lamps.before().data(),
                                               static_cast<uint32_t>(g_kept_lamps.before().size()), data.direct_ticket);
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

}  // namespace ff7rt::addon
