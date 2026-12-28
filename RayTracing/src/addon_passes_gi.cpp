// SampleGI, PathIndirect, DDGI probes, Reflections, and PathTraced DirectLightPT composite hooks.
// SPDX-License-Identifier: MIT

#include <bit>

#include "addon_passes_internal.hpp"
#include "common/links.hpp"
#include "compute.hpp"
#include "gpu_crash.hpp"
#include "scene_fit.hpp"
#include "whereabouts.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {

// The bounce cache's health (probes::Health; 2026-12-11, a hall run whose environment rose 1.17x a frame to the
// display's peak): each frame the GPU finished into the log's window, and a line a frame from kHealthBefore frames
// before one whose light at the sampled pixels is past 2.5x the frames' before, by itself and by its bake (and 1.5x
// its bake), to kHealthAfter frames after the last such, so the lines show which term rose first: at most kHealthRuns
// runs a game start, each at most kHealthLines lines (posted: Part::Log). After a cut kHealthLearns frames say what is
// usual there: another place has another light, and some hardly any bake.
constexpr uint32_t kHealthBefore = 60, kHealthAfter = 120, kHealthRuns = 8, kHealthLines = 900, kHealthLearns = 32;

std::string HealthLine(const ff7rt::probes::Health& h, const char* when) {
  char line[768];
  const double n = h.pixels > 0 ? h.pixels : 1;
  snprintf(line, sizeof(line),
           "Health, %s: frame %u (+%u); at %u sampled pixels ours %.2f a pixel, the bake %.2f, the glow pass's %.2f; "
           "ours past 16x the bake %u, the bake ours %u; the brightest ours %.0f, bake %.0f, glow %.0f; cells %u, past "
           "8x their last %u, not finite %u, the brightest %.0f (an update's own %.0f: lamps %.0f, glow lights %.0f; "
           "its ray's %.0f); emission read %u, past 80 %u, the brightest %.0f; pre-exposure %.3g.",
           when, h.frame, h.frames, h.pixels, h.pixel_sum / n, h.bake_sum / n, h.glow_sum / n, h.pixels_bright,
           h.pixels_ours, h.pixel_most, h.bake_most, h.glow_most, h.cells, h.cells_jumped, h.unfinite, h.cell_most,
           h.direct_most, h.lamps_most, h.glows_most, h.bounced_most, h.injected, h.injected_capped, h.emission_most,
           h.pre_exposure);
  return line;
}

void NoteHealth() {
  static ff7rt::probes::Health before[kHealthBefore];
  static uint32_t before_count = 0, before_next = 0, after = 0, runs = 0, lines = 0, learnt = 0;
  // The frames' ratio of ours to the bake and ours a pixel, blended over ~32 frames outside a run.
  static double usual = 0, usual_ours = 0;
  if (g_since_cut.load(std::memory_order_relaxed) < kHealthLearns) learnt = 0;
  ff7rt::probes::Health h;
  while (ff7rt::probes::ReadHealth(&h)) {
    const double ratio = h.bake_sum > 0 ? h.pixel_sum / h.bake_sum : 0;
    const double ours = h.pixels > 0 ? h.pixel_sum / h.pixels : 0;
    const bool jumped =
        h.pixels >= 256 && learnt >= kHealthLearns && ratio > 1.5 && ratio > 2.5 * usual && ours > 2.5 * usual_ours;
    const bool begins = jumped && after == 0 && runs < kHealthRuns;
    {
      std::lock_guard lock(g_health_mutex);
      HealthWindow& w = g_health_window;
      ++w.frames;
      w.runs += begins ? 1 : 0;
      w.pixels += h.pixels;
      w.pixels_bright += h.pixels_bright;
      w.pixels_ours += h.pixels_ours;
      w.cells_jumped += h.cells_jumped;
      w.unfinite += h.unfinite;
      w.injected_capped += h.injected_capped;
      w.pixel_sum += h.pixel_sum;
      w.bake_sum += h.bake_sum;
      w.glow_sum += h.glow_sum;
      if (h.pixels >= 256) w.ratio_most = std::max(w.ratio_most, ratio);
      w.pixel_most = std::max(w.pixel_most, h.pixel_most);
      w.bake_most = std::max(w.bake_most, h.bake_most);
      w.glow_most = std::max(w.glow_most, h.glow_most);
      w.cell_most = std::max(w.cell_most, h.cell_most);
      w.direct_most = std::max(w.direct_most, h.direct_most);
      w.bounced_most = std::max(w.bounced_most, h.bounced_most);
      w.lamps_most = std::max(w.lamps_most, h.lamps_most);
      w.glows_most = std::max(w.glows_most, h.glows_most);
      w.emission_most = std::max(w.emission_most, h.emission_most);
    }
    if (begins) {
      ++runs;
      lines = 0;
      char line[256];
      snprintf(line, sizeof(line),
               "Health: our light at the sampled pixels %.2fx the bake, against %.2fx in the frames before: a line a "
               "frame from %u frames before (run %u of at most %u).",
               ratio, usual, before_count, runs, kHealthRuns);
      g_part.Log(reshade::log::level::warning, line);
      for (uint32_t i = 0; i < before_count; ++i)
        g_part.Log(reshade::log::level::info,
                   HealthLine(before[(before_next + kHealthBefore - before_count + i) % kHealthBefore], "before"));
      before_count = 0;
    }
    if (jumped && (begins || after > 0)) after = kHealthAfter;
    if (after > 0) {
      g_part.Log(reshade::log::level::info, HealthLine(h, jumped ? "jumped" : "after"));
      --after;
      if (++lines >= kHealthLines) after = 0;
    } else {
      before[before_next] = h;
      before_next = (before_next + 1) % kHealthBefore;
      before_count = std::min(before_count + 1, kHealthBefore);
      if (h.pixels >= 256) {
        const double part = 1.0 / std::min(++learnt, 32u);
        usual += (ratio - usual) * part;
        usual_ours += (ours - usual_ours) * part;
      }
    }
  }
}

void NoteGiSkip(const std::string& why) {
  ++g_gi_skipped;
  std::lock_guard lock(g_gi_mutex);
  g_gi_skip_why = why;
}

bool ComputeEntry(device* dev, const ff7r::Layouts& layouts, const CommandListData& data, const ff7r::Binding& b,
                  bool unordered_access, D3D12_GPU_DESCRIPTOR_HANDLE* handle) {
  return BoundEntry(dev, layouts, data.compute, shader_stage::compute, b, unordered_access, handle);
}

// The game's bakes as the shader about to run (`whose`) has them bound, for a pass of ours (bake_grid.hpp): the tables
// and the two constant buffers (`ranges`). False, with why, when one of them is not where we can bind it.
bool BoundBakes(device* dev, const ff7r::Layouts& layouts, const CommandListData& data,
                const ff7rt::bake_grid::Bindings& bakes, const char* whose, ff7rt::bake_grid::Inputs* in,
                const buffer_range* ranges[2], std::string* why) {
  namespace grid = ff7rt::bake_grid;
  if (!grid::ready() || !bakes.known) {
    *why = grid::ready() ? std::string(whose) + "'s bakes are not as we know them" : "its pass was not made";
    return false;
  }
  for (uint32_t t = 0; t < grid::kTables; ++t)
    if (!ComputeEntry(dev, layouts, data, bakes.tables[t], false, &in->tables[t])) {
      *why = "table " + std::to_string(t) + " of " + whose + "'s bakes is in no bound table";
      return false;
    }
  const ff7r::Binding* const constants[2] = {&bakes.globals, &bakes.scene_info};
  for (int i = 0; i < 2; ++i) {
    uint32_t param = 0;
    if (!layouts.LocateRootConstantBuffer(data.compute.layout, shader_stage::compute, constants[i]->reg,
                                          constants[i]->space, &param) ||
        param >= data.compute.buffers.size() || data.compute.buffers[param].type != descriptor_type::constant_buffer) {
      *why = std::string(whose) + (i == 0 ? "'s $Globals" : "'s PLESceneInfo") + " is no root constant buffer seen";
      return false;
    }
    ranges[i] = &data.compute.buffers[param].range;
  }
  in->globals = Address(*ranges[0]);
  in->scene_info = Address(*ranges[1]);
  return true;
}

// SampleGI's, for our grid of them, and what of the grid this frame fills: a part of it; all of it at first, at a cut
// and after a while without our light; and all of it afresh when the game's bakes are others than those it was made
// from (a level streamed in or out). False, with why: the daylight then goes by the view's bake alone (gi.hlsl, Level).
bool BakesAt(device* dev, const ff7r::Layouts& layouts, CommandListData& data, uint32_t since_cut,
             ff7rt::bake_grid::Inputs* in, std::string* why) {
  namespace grid = ff7rt::bake_grid;
  const buffer_range* ranges[2] = {};
  if (!BoundBakes(dev, layouts, data, data.current.gi_bakes, "SampleGI", in, ranges, why)) return false;
  // Which bakes there are: how many, the cubes of each and where it stands. Where the game keeps them out of our reach
  // the cells still have their turn every kGridTurns * kGridRefresh frames.
  uint64_t bakes_now = 0;
  int32_t environments = 0;
  buffer_range range = *ranges[0];
  range.offset += grid::kEnvironmentsAt;
  if (ReadUploaded(data, range, sizeof(environments), &environments)) {
    const auto count =
        static_cast<uint32_t>(std::clamp(environments, 0, static_cast<int32_t>(grid::kMostEnvironments)));
    std::vector<uint32_t> words(size_t{count} * 4);
    bakes_now = 0xCBF29CE484222325ull ^ count;
    for (const uint32_t at : {grid::kCubesAt, grid::kPlacesAt}) {
      range = *ranges[1];
      range.offset += at;
      if (count == 0 || !ReadUploaded(data, range, words.size() * 4, words.data())) continue;
      for (const uint32_t word : words) bakes_now = (bakes_now ^ word) * 0x100000001B3ull;
    }
  }
  struct Filled {
    uint64_t present = 0, bakes = 0;
    uint32_t frame = 0;
    bool any = false;
  };
  static Filled last;
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  const uint64_t present = g_presents.load(std::memory_order_relaxed);
  in->flags = 0;
  if (!last.any || since_cut == 0 || present - last.present > lighting::kPresentsLately)
    in->flags |= grid::kGridWholeGrid;
  if (last.any && bakes_now != last.bakes) {
    in->flags |= grid::kGridWholeGrid | grid::kGridAfresh;
    g_bake_grid_afresh.fetch_add(1, std::memory_order_relaxed);
  }
  in->frame = last.frame++;
  last.present = present;
  last.bakes = bakes_now;
  last.any = true;
  g_bake_grid_fills.fetch_add(1, std::memory_order_relaxed);
  return true;
}

// Where the game's mist was bound last, for which view and frame.
struct MistSeen {
  D3D12_GPU_DESCRIPTOR_HANDLE light{}, takes{};
  ID3D12DescriptorHeap* heap = nullptr;
  uint64_t view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
};
std::mutex g_mist_mutex;
MistSeen g_mist_seen;

// This frame's mist for our mirrors, `depth` a descriptor of the heap that is bound. False, with why, without it.
bool MistAt(device* dev, CommandListData& data, D3D12_GPU_DESCRIPTOR_HANDLE depth, ff7rt::mist::Inputs* in,
            std::string* why) {
  if (!g_mist.load(std::memory_order_relaxed) || !ff7rt::mist::ready()) {
    *why = ff7rt::mist::ready() ? "it is left out" : "our pass was not made";
    return false;
  }
  std::lock_guard lock(g_mist_mutex);
  const MistSeen& seen = g_mist_seen;
  if (seen.view_key == 0 || seen.view_key != data.view_key || seen.view_frame != data.view_frame) {
    *why = "the game made none for this view and frame";
    return false;
  }
  if (seen.heap == nullptr || seen.heap != HeapOfCached(dev, data, depth.ptr)) {
    *why = "it is in another heap than the one bound";
    return false;
  }
  static std::atomic<uint32_t> frame{0};
  in->light = seen.light;
  in->takes = seen.takes;
  in->frame = frame.fetch_add(1, std::memory_order_relaxed);
  g_mist_fills.fetch_add(1, std::memory_order_relaxed);
  return true;
}

// The water, drawn after our light, takes its scene from it (AtWaterDraw): in a frame without ours, none.
void ForgetWaterInputs() {
  std::lock_guard lock(g_water_mutex);
  g_water_last_in = {};
}

// Daylight by the bake at each place, or as a test asks for it (g_day and beside it).
void SetDaylight(ff7rt::gi::LevelSettings* level) {
  level->ByTheGrid();
  if (const int cap = g_day_cap.load(std::memory_order_relaxed); cap > 0) level->day_cap = static_cast<float>(cap);
  if (const int shut = g_day_shut.load(std::memory_order_relaxed); shut > 0)
    level->day_shut = static_cast<float>(shut) * 1e-5f;
  if (const int day = g_day.load(std::memory_order_relaxed); day == 0 || day == 1)
    level->day_shut = day == 0 ? 1e9f : 1e-30f;
  level->day_open = level->day_shut * 10;
  if (const int raise = g_day_raise.load(std::memory_order_relaxed); raise >= 0)
    level->day_raise = static_cast<float>(raise) * 0.01f;
  if (const int up_to = g_day_up_to.load(std::memory_order_relaxed); up_to >= 0)
    level->day_up_to = static_cast<float>(up_to) * 0.01f;
}

// What the artists leave of the game's ambient light on the surfaces marked for it, by SampleGI's View; 1 where it is
// not known.
float AmbientLeft(CommandListData& data, const buffer_range& view) {
  float left = 1;
  buffer_range at = view;
  at.offset += FF7RT_VIEW_AMBIENT_MODIFIER;
  if (!data.current.ambient_scaled || !ReadUploaded(data, at, sizeof(left), &left) || !std::isfinite(left)) return 1;
  return std::clamp(left, 0.0f, 1.0f);
}

// What this frame of ours has come to since the last one, `pause` seconds ago (whereabouts.hpp). A load leads to
// another place after a pause. (In a menu the camera stays.) The title's scene stands at its level's origin, lit by
// 1,000 lux: until 2026-12-24 its sky and its cells' light went over into the game that was loaded.
ff7rt::Arrival Arrived(const float camera[3], double pause, const float sun_color[3]) {
  using Way = ff7rt::Arrival::Way;
  static std::mutex mutex;
  static ff7rt::Whereabouts whereabouts;
  ff7rt::Arrival arrival;
  {
    std::lock_guard lock(mutex);
    arrival = whereabouts.Step(camera, pause, sun_color[0] * 0.2126f + sun_color[1] * 0.7152f + sun_color[2] * 0.0722f);
  }
  char line[160];
  if (arrival.way == Way::kLoad)
    snprintf(line, sizeof(line), "Another place after %.1f s, %.0f m from the last: its light is learned anew.", pause,
             arrival.metres);
  else if (arrival.way == Way::kCut)
    snprintf(line, sizeof(line), "Another place by a cut, %.0f m from the last.", arrival.metres);
  else if (arrival.other_sun) snprintf(line, sizeof(line), "Another sun at the same place: its light is learned anew.");
  else return arrival;
  g_part.Log(reshade::log::level::info, line);
  return arrival;
}

// Whether this view frame's camera is not the last one's moved on: further than anything travels in a frame, turned
// further than a hand turns it, moved and turned at once, or with another field of view. A cut by the picture alone:
// the game's own flag does not tell of every one (session 109: none at the load into the world). A fast flick of the
// mouse can pass for one, at no harm (a frame or two of more rays on skin). Called once a view frame.
bool CameraJumped(const CommandListData& data) {
  struct Camera {
    bool known = false;
    float position[3] = {}, forward[3] = {};
    float scale = 0;  // the projection's, across
  };
  static Camera last;
  static std::mutex mutex;
  if (!data.view_clip_valid) return false;
  const float* m = data.view_clip;  // row vectors: clip = world * m, so .w's column is the camera's forward
  Camera now;
  now.known = true;
  for (int a = 0; a < 3; ++a) {
    now.position[a] = data.view_camera[a];
    now.forward[a] = m[a * 4 + 3];
    g_view_camera[a].store(now.position[a], std::memory_order_relaxed);
    g_view_camera[a + 3].store(now.forward[a], std::memory_order_relaxed);
  }
  now.scale = std::sqrt(m[0] * m[0] + m[4] * m[4] + m[8] * m[8]);
  Camera before;
  {
    std::lock_guard lock(mutex);
    before = last;
    last = now;
  }
  if (!before.known) return true;
  float d2 = 0, dot = 0, n2 = 0, b2 = 0;
  for (int a = 0; a < 3; ++a) {
    const float d = now.position[a] - before.position[a];
    d2 += d * d;
    dot += now.forward[a] * before.forward[a];
    n2 += now.forward[a] * now.forward[a];
    b2 += before.forward[a] * before.forward[a];
  }
  if (!std::isfinite(d2) || !std::isfinite(dot) || !(n2 > 0.0f) || !(b2 > 0.0f) || !(before.scale > 0.0f)) return false;
  const float distance = std::sqrt(d2), cosine = dot / std::sqrt(n2 * b2), zoom = now.scale / before.scale;
  constexpr float kCos45 = 0.70711f, kCos15 = 0.96593f;
  return distance > 250.0f || cosine < kCos45 || (distance > 100.0f && cosine < kCos15) || zoom > 1.12f || zoom < 0.89f;
}

}  // namespace

// The frames since the last camera cut, 0 in a cut's first frame (g_since_cut, addon_state.hpp): counted once a view
// frame, by the first that asks: a light pass of ours (PrepareLightPass) or SampleGI's dispatch. A cut's first frame is
// one the View's View_CameraCut calls so (where the pipeline's reflection has it: view_cut), one whose camera jumped
// (CameraJumped), or one on demand (tests). The game's reset of its DLSS, which is Ray Reconstruction's, is known only
// after the frame (NPC Motion's FF7NM_InCameraCut): a frame that follows one unseen here counts as a cut's second. 255
// while the View cannot be read.
uint32_t FramesSinceCut(CommandListData& data, const buffer_range& view) {
  const uint32_t frame = data.view_frame;
  if (frame == 0xFFFFFFFFu) return 255;
  // The count is there once the frame is (command lists of one frame are recorded on several threads).
  if (g_cut_frame.load(std::memory_order_acquire) == frame) return g_since_cut.load(std::memory_order_relaxed);
  static std::mutex mutex;
  std::lock_guard lock(mutex);
  if (g_cut_frame.load(std::memory_order_relaxed) == frame) return g_since_cut.load(std::memory_order_relaxed);
  bool cut = g_test_cut_ambient.exchange(false, std::memory_order_relaxed);
  if (data.current.view_cut) {
    uint8_t bytes[FF7RT_VIEW_CAMERA_CUT + 4];
    float flag = 0;
    if (ReadUploaded(data, view, sizeof(bytes), bytes)) memcpy(&flag, bytes + FF7RT_VIEW_CAMERA_CUT, 4);
    if (flag != 0.0f) {
      cut = true;
      ++g_view_cut_frames;
    }
  }
  if (CameraJumped(data) && !cut) {  // (called every frame: it keeps the last camera)
    cut = true;
    ++g_jump_cut_frames;
  }
  uint32_t since = cut ? 0u : std::min(g_since_cut.load(std::memory_order_relaxed) + 1u, 255u);
  if (since > 1) {
    auto& reset = ff7r::links::InCameraCut();
    if (reset.Find() == ff7r::links::Found::kYes && reset.fn()) {
      since = 1;
      cut = true;
      ++g_late_cut_frames;
    }
  }
  g_since_cut.store(since, std::memory_order_relaxed);
  g_new_shot.store(cut, std::memory_order_relaxed);
  g_cut_frame.store(frame, std::memory_order_release);
  return since;
}

namespace {

// Stage 5 (docs/plan.md, "Step 1 in game", "Step 2"): at SampleGI's dispatch, while our ambient light is on, the
// game's dispatch, then ours writing EnvironmentIrradianceB through the game's own UAV descriptor of it (still in
// that state; no resource of ours needed): step 1's marker, our first light, or the probes (the view's scene from the
// manager, then the parts, each timed: the sky's calibration from the bake in B and its level; our rays and the reuse
// into B, or the probes' rays, their blend and each pixel's light from them into B); then the game's compute state
// back. True: the original call is skipped, issued here first.
// Passes made at the first SampleGI's dispatch, for its view rect (after the probes: their root signature): GiMode=4's
// screen probes, stage 6's reflections. A view larger than that later, or a failure, leaves them off for good (logged
// once, with what the picture keeps without them).
struct MadeAtSampleGi {
  const char* name;     // "our reflections"
  const char* without;  // "the game's reflections stay"
  bool (*initialize)(ID3D12Device*, uint32_t, uint32_t, std::string*);
  bool (*ensure_size)(ID3D12Device*, uint32_t, uint32_t, std::string*);
  std::atomic<bool>* ready;
  std::atomic<bool>* failed;
  uint32_t* size;  // high-water-mark view rect they were made/resized for
  uint32_t failed_resize[2] = {};
  std::mutex mutex;
};

bool Made(MadeAtSampleGi& m, device* dev, uint32_t width, uint32_t height) {
  std::lock_guard lock(m.mutex);
  if (m.failed->load()) return false;
  std::string name = m.name;
  name[0] = static_cast<char>(toupper(name[0]));
  auto* d3d = reinterpret_cast<ID3D12Device*>(dev->get_native());
  if (!m.ready->load()) {
    std::string error;
    if (!m.initialize(d3d, width, height, &error)) {
      *m.failed = true;
      g_part.Log(reshade::log::level::warning, name + " not made, " + m.without + ": " + error + ".");
      return false;
    }
    m.size[0] = width;
    m.size[1] = height;
    *m.ready = true;
    g_part.Log(reshade::log::level::info,
               name + " made for a view of " + std::to_string(width) + " x " + std::to_string(height) + ".");
    return true;
  }
  if (uint64_t{width} * height > uint64_t{m.size[0]} * m.size[1]) {
    std::string error;
    if (m.ensure_size != nullptr && m.ensure_size(d3d, width, height, &error)) {
      m.size[0] = width;
      m.size[1] = height;
      m.failed_resize[0] = m.failed_resize[1] = 0;
      g_part.Log(reshade::log::level::info,
                 name + " resized for a view of " + std::to_string(width) + " x " + std::to_string(height) + ".");
      return true;
    }
    if (m.failed_resize[0] != width || m.failed_resize[1] != height) {
      m.failed_resize[0] = width;
      m.failed_resize[1] = height;
      g_part.Log(reshade::log::level::warning,
                 "A view of " + std::to_string(width) + " x " + std::to_string(height) + " could not resize " + m.name +
                     (error.empty() ? "" : " (" + error + ")") + ": " + m.without + " at this size.");
    }
    return false;
  }
  return true;
}

MadeAtSampleGi g_reflections_made = {"our reflections",
                                     "the game's reflections stay",
                                     ff7rt::reflections::Initialize,
                                     ff7rt::reflections::EnsureSize,
                                     &g_reflections_ready,
                                     &g_reflections_failed,
                                     g_reflections_size,
                                     {},
                                     {}};
MadeAtSampleGi g_direct_made = {"our direct light",
                                "the game's light draws stay",
                                ff7rt::direct_light::Initialize,
                                ff7rt::direct_light::EnsureSize,
                                &g_direct_ready,
                                &g_direct_failed,
                                g_direct_size,
                                {},
                                {}};

}  // namespace

// At ours' start (StartOurs, on their thread where Ray Reconstruction starts them): the two made ahead for a view of
// 1 x 1, their pipelines the part that takes long (137 and 52 ms in the game's frame at the first SampleGI after a
// start in play, session 113); that SampleGI then only sizes their buffers (EnsureSize). One not made here is made
// there, as before.
void MakeAheadOfSampleGi(ID3D12Device* d3d, std::string& text) {
  for (MadeAtSampleGi* m : {&g_reflections_made, &g_direct_made}) {
    std::lock_guard lock(m->mutex);
    if (m->ready->load() || m->failed->load()) continue;
    std::string error;
    if (!m->initialize(d3d, 1, 1, &error)) {
      text += std::string("; ") + m->name + " not made ahead (" + error + ")";
      continue;
    }
    m->size[0] = m->size[1] = 1;
    *m->ready = true;
  }
}

namespace {

// RecordPixelLight's `details` (probes.hpp): on with the characters' treatment, the view key's view, detail rays
// (bits 2-5), each ray its own white noise (bit 6, g_rr_white), the threshold (bits 8-15), bits 16-21
// term-isolation diagnostics (g_rr_diag), the characters' far field's lookups over 4 (bits 22-25, g_rr_far_lookups)
// and their open directions' tests over 4 (bits 28-31, g_rr_open_tests),
// and the first hop meeting the characters and props, the environment's (bit 26) and the characters' (bit 27,
// g_rr_contact's bits 1 and 2).
uint32_t DetailBits(bool characters) {
  uint32_t bits = (g_rr_diag.load(std::memory_order_relaxed) & 0x3Fu) << 16;
  if (g_rr_white.load(std::memory_order_relaxed)) bits |= 0x40u;
  if (g_rr_hair_kind.load(std::memory_order_relaxed)) bits |= 0x80u;
  bits |= (g_rr_contact.load(std::memory_order_relaxed) & 3u) << 26;
  if (!characters) return bits;
  if (g_rr_far_on.load(std::memory_order_relaxed)) {
    if (!g_diagnostics && !Profile().UsesQuality(lighting::kGi)) {
      // One set of four far-field samples and eight visibility tests per character pixel.
      bits |= (1u << 22) | (2u << 28);
    } else
      bits |= (std::min(g_rr_far_lookups.load(std::memory_order_relaxed) / 4u, 15u)) << 22 |
              (std::min(g_rr_open_tests.load(std::memory_order_relaxed) / 4u, 15u)) << 28;
  }
  if (g_rr_detail.load(std::memory_order_relaxed)) bits |= 1u;
  if (g_rr_detail_view.load(std::memory_order_relaxed)) bits |= 2u;
  bits |= (g_rr_detail_rays.load(std::memory_order_relaxed) & 15u) << 2;
  const uint32_t code = static_cast<uint32_t>(std::clamp(g_rr_detail_normal * 255.0f + 0.5f, 1.0f, 255.0f));
  return bits | (code << 8);
}

void NoteReflectionSkip(const std::string& why) {
  ++g_reflections_skipped;
  std::lock_guard lock(g_reflections_mutex);
  g_reflections_skip_why = why;
}

void NoteDirectSkip(const std::string& why) {
  ++g_direct_skipped;
  std::lock_guard lock(g_direct_mutex);
  g_direct_skip_why = why;
}

}  // namespace

void NoteMist(command_list* cmd_list, CommandListData& data) {
  if (!data.usable || !g_mist.load(std::memory_order_relaxed) || ActiveAmbientEngine() == AmbientEngine::kOff) return;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return;
  const ff7rt::mist::Bindings& at = data.current.mist_at;
  MistSeen seen;
  uint32_t param = 0;
  if (!ComputeEntry(dev, *layouts, data, at.light, false, &seen.light) ||
      !ComputeEntry(dev, *layouts, data, at.takes, false, &seen.takes) ||
      !layouts->LocateRootConstantBuffer(data.compute.layout, shader_stage::compute, at.view.reg, at.view.space,
                                         &param) ||
      param >= data.compute.buffers.size() || data.compute.buffers[param].type != descriptor_type::constant_buffer)
    return;
  ViewIdentityOf(data, data.compute.buffers[param].range);
  seen.heap = HeapOfCached(dev, data, seen.light.ptr);
  seen.view_key = data.view_key;
  seen.view_frame = data.view_frame;
  std::lock_guard lock(g_mist_mutex);
  g_mist_seen = seen;
}

bool AtSampleGi(command_list* cmd_list, CommandListData& data, uint32_t x, uint32_t y, uint32_t z) {
  ++g_sample_gi_dispatches;
  if (ActiveAmbientEngine() == AmbientEngine::kOff || !data.usable) return false;
  const Timer timer(kCbLight, kLightSampleGi);
  GiStepClock steps;
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  std::string why;
  D3D12_GPU_DESCRIPTOR_HANDLE b = {}, depth = {}, gbuffer_a = {}, gbuffer_b = {};
  uint64_t view = 0;
  buffer_range view_range = {};
  uint32_t since_cut = 255;  // FramesSinceCut
  SunLight sun;
  if (g_composite_clones.load(std::memory_order_relaxed) == 0) {
    why = "no composite patched, so nothing would take what our pass writes";
  } else if (layouts == nullptr) {
    why = "no descriptor tracking";
  } else if (CanRestore(*layouts, data.compute, &why)) {
    if (!ComputeEntry(dev, *layouts, data, data.current.gi_b, true, &b))
      why = "B's UAV is in no bound table or known heap (" + layouts->Describe(data.compute.layout) + ")";
  }
  if (why.empty()) {
    uint32_t param = 0;
    const ff7r::Binding& v = data.current.gi_view;
    if (!data.current.gi_light) {
      why = "SampleGI's bindings for our light are not the known ones";
    } else if (!g_probes_ready) {
      why = "the probes' buffers were not made";
    } else if (!g_fit_ready) {
      why = "no verdict on whether our scene fits the view (its pass was not made)";
    } else if (!g_manager_ready) {
      why = "no scene (the capture is off)";
    } else if (!ComputeEntry(dev, *layouts, data, data.current.gi_depth, false, &depth) ||
               !ComputeEntry(dev, *layouts, data, data.current.gi_gbuffer_a, false, &gbuffer_a) ||
               !ComputeEntry(dev, *layouts, data, data.current.gi_gbuffer_b, false, &gbuffer_b)) {
      why = "SampleGI's scene depth or G-buffers are in no bound table";
    } else if (!layouts->LocateRootConstantBuffer(data.compute.layout, shader_stage::compute, v.reg, v.space, &param) ||
               param >= data.compute.buffers.size() ||
               data.compute.buffers[param].type != descriptor_type::constant_buffer) {
      why = "SampleGI's View is no root constant buffer seen";
    } else {
      ViewIdentityOf(data, data.compute.buffers[param].range);
      since_cut = FramesSinceCut(data, data.compute.buffers[param].range);
      if (since_cut == 0) g_manager.NoteShot(data.view_frame);
      view_range = data.compute.buffers[param].range;
      view = Address(data.compute.buffers[param].range);
      if (data.sun_noted_in_list) {
        sun = data.list_sun;
      } else {
        // Drawn in another list, or lately; but never the one from before a cut (into a night, or a room without it).
        std::lock_guard lock(g_sun_light_mutex);
        const uint64_t now_present = g_presents.load(std::memory_order_relaxed);
        const bool before_cut = since_cut < 255 && g_sun_light.view_frame != 0xFFFFFFFFu &&
                                data.view_frame - g_sun_light.view_frame > since_cut;
        if (g_sun_light.seen && now_present - g_sun_light.last_present <= lighting::kPresentsLately && !before_cut)
          sun = g_sun_light;
      }
      if (data.view_key == 0 || !(data.view_pre_exposure > 0)) why = "SampleGI's View could not be read";
    }
  }
  if (!why.empty()) {
    g_direct_view.store({});
    ForgetWaterInputs();
    NoteGiSkip(why);
    return false;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  cmd_list->dispatch(x, y, z);  // the game's SampleGI
  Mark(list, Marker::kAmbientPass);
  ff7rt::compute::UavBarrier(list);
  const uint32_t width = x * data.current.gi_group[0], height = y * data.current.gi_group[1];
  // The view's scene (usually the sun's draw built it in this list already), then our block.
  ff7rt::capture::Manager::SceneView scene;
  Mark(list, Marker::kSceneAtLight);
  steps.Done(kGiSetup);
  const bool ours =
      g_manager.AtGiPass(list, &data.work, view, data.view_key, &scene, &why, HeapOfCached(dev, data, depth.ptr));
  steps.Done(kGiScene);
  if (ours) {
    JudgeFit(list, data, depth, view, scene);  // where our scene does not fit the view, the game's light stays
    // SampleGI binds no base colour. Path tracing, which marks here, takes the one its lights' draws had, where the
    // heap they had it from is still the one bound.
    D3D12_GPU_DESCRIPTOR_HANDLE colour = {};
    if (data.colour.ptr != 0 && data.colour_view_key == data.view_key && data.colour_frame == data.view_frame &&
        HeapOfCached(dev, data, data.colour.ptr) == HeapOfCached(dev, data, depth.ptr))
      colour = data.colour;
    MarkPixels(list, data, depth, gbuffer_a, gbuffer_b, colour, view, scene, ff7rt::capture::Manager::kGiSky);
    steps.Done(kGiFit);
    ff7rt::gi::LightInputs in;
    in.fit = ff7rt::scene_fit::Address();
    in.depth = depth;
    in.gbuffer_a = gbuffer_a;
    in.gbuffer_b = gbuffer_b;
    if (data.current.gi_gbuffer_d.reg != 0xFF)
      ComputeEntry(dev, *layouts, data, data.current.gi_gbuffer_d, false, &in.gbuffer_d);
    in.b = b;
    in.view = view;
    in.tlas = scene.tlas;
    in.records = scene.records;
    in.uv_soup = scene.uv_soup;
    in.masks = scene.masks;
    in.albedo_records = scene.albedo_records;
    in.albedo_tiles = scene.albedo_tiles;
    in.section_albedo = scene.sections;
    in.soup = scene.soup;
    memcpy(in.alpha_limits, scene.alpha_limits, sizeof(in.alpha_limits));
    in.albedo_tile_count = g_albedo_off.load(std::memory_order_relaxed) ? 0 : scene.albedo_tile_count;
    in.section_slots = scene.section_slots;
    in.environment_instances = scene.environment_instances;
    in.soup_triangles = scene.alpha_limits[1];
    // GI keeps LightInputs' full bias even with the shorter AO offset.
    in.rays = 1;
    in.frame = data.view_frame & 0xFFFFu;
    in.pre_exposure = data.view_pre_exposure;
    g_view_exposure.store(data.view_pre_exposure, std::memory_order_relaxed);
    // Diagnostic control. Leave the primary light and its own shadows alone.
    if ((g_bake_test.load(std::memory_order_relaxed) & 256u) == 0)
      memcpy(in.sun_color, sun.color, sizeof(in.sun_color));
    memcpy(in.to_sun, sun.to_sun, sizeof(in.to_sun));
    in.width = width;
    in.height = height;
    // The seconds since the last block (the sky's blend), at most a quarter (a pause or a load is not an hour).
    static std::atomic<int64_t> last_block{0};
    LARGE_INTEGER now = {}, frequency = {};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    const int64_t before = last_block.exchange(now.QuadPart);
    const double since =
        before == 0 ? 1.0 / 60 : static_cast<double>(now.QuadPart - before) / static_cast<double>(frequency.QuadPart);
    const ff7rt::Arrival arrival = Arrived(data.view_camera, since, in.sun_color);
    const bool loaded = arrival.way == ff7rt::Arrival::Way::kLoad;
    in.dt = static_cast<float>(std::clamp(since, 0.0, 0.25));
    // Our block in its parts, each timed (the manager's pass timing began as kGiSky in AtGiPass).
    Mark(list, Marker::kAmbientPass);
    ff7rt::gi::LevelSettings level;
    level.room_bake = !g_diagnostics;
    level.forget = loaded;
    level.arriving = arrival.arriving;
    // What of the sun the artists leave on their cast, and what within the region where the camera stands (none in the
    // Mythril Mine).
    const bool scaled = g_sun_scaled.load(std::memory_order_relaxed);
    const float sun_within = scaled ? sun.scale.Mean() : 1.0f;
    level.sun_taken = scaled ? 1 - std::max(sun.scale.marked, 0.0f) : 0.0f;
    level.sun_region = 1 - sun_within;
    const int fill = g_fill.load(std::memory_order_relaxed);
    level.fill = fill >= 0 ? static_cast<float>(fill) * 0.01f : g_diagnostics ? 0.0f : bake_grid::kFill;
    level.fill_dim = AmbientLeft(data, view_range);
    level.votes_at_composite = ff7rt::bake_grid::ready() && g_votes_known.load(std::memory_order_relaxed) &&
                               g_votes_missed.load(std::memory_order_relaxed) < kVotesTried;
    data.votes_pending = level.votes_at_composite;
    ff7rt::bake_grid::Inputs bakes;
    std::string no_bakes;
    const bool by_place = level.room_bake && BakesAt(dev, *layouts, data, since_cut, &bakes, &no_bakes);
    if (by_place) {
      SetDaylight(&level);
    } else {
      std::lock_guard lock(g_gi_mutex);
      g_bake_grid_why = no_bakes;
    }
    ff7rt::mist::Inputs mist;
    std::string no_mist;
    level.mist = MistAt(dev, data, depth, &mist, &no_mist);
    if (level.mist) {
      if (since_cut == 0) mist.flags |= ff7rt::mist::kMistAtOnce;
      if (loaded || arrival.other_sun) mist.flags |= ff7rt::mist::kMistAtOnce | ff7rt::mist::kMistAfresh;
    } else {
      std::lock_guard lock(g_gi_mutex);
      g_mist_why = no_mist;
    }
    // Another rule for the daylight is another light for the probes, whose memory is long, and for the bounce cache,
    // whose cells keep how much of theirs is the day's.
    const uint64_t rule =
        !by_place ? 1
                  : (uint64_t{std::bit_cast<uint32_t>(level.day_cap)} << 32 | std::bit_cast<uint32_t>(level.day_shut)) +
                        static_cast<uint64_t>(g_day.load(std::memory_order_relaxed) + 1);
    static std::atomic<uint64_t> rule_before{0};
    static std::atomic<bool> cache_stale{false};
    if (rule_before.exchange(rule, std::memory_order_relaxed) != rule || loaded) {
      ff7rt::probes::LightChanged();
      cache_stale.store(true, std::memory_order_relaxed);
    }
    // Another time of day at the same place (a fade to the evening): the probes see that by their sun, but the cache's
    // cells would take seconds to lose the light of the last. (At another place they are others, and those left behind
    // are right still when a flashback is over.)
    if (arrival.other_sun) cache_stale.store(true, std::memory_order_relaxed);
    static std::atomic<uint32_t> changes_before{0};
    if (changes_before.exchange(scene.changes, std::memory_order_relaxed) != scene.changes) ff7rt::probes::SceneGrew();
    ff7rt::gi::RecordSky(list, in, level, by_place ? &bakes : nullptr, level.mist ? &mist : nullptr);
    g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiRays);
    ff7rt::probes::RecordBegin(list);
    ff7rt::probes::Settings settings = g_probe_settings;
    const uint32_t tests = g_bake_test.load(std::memory_order_relaxed);
    settings.bounced_level = g_bounced_light.load(std::memory_order_relaxed);
    settings.sun_within = sun_within;
    settings.hair_lets = g_hair_lets.load(std::memory_order_relaxed);
    settings.capture_tests = tests & 63u;
    settings.day_part = static_cast<uint32_t>(std::max(g_day.load(std::memory_order_relaxed) - 1, 0));
    settings.level_map = LevelShadowMap() != nullptr;
    const auto profile = Profile();
    const bool gi_quality = !profile.Path() && profile.UsesQuality(lighting::kGi);
    D3D12_GPU_VIRTUAL_ADDRESS lamps = 0, lamp_remap = 0;
    uint32_t lamp_count = 0, prev_lamp_count = 0;
    steps.Done(kGiProbes);
    const AmbientEngine engine = ActiveAmbientEngine();
    // Stage 7 item 6: glowing props as lights, in the path-traced mode: an earlier find given with the lamps, and
    // every glow::kFindFrames-th frame's (a camera cut's at once) recorded, read once the GPU has done it, with its
    // frame's view.
    GlowFrame glow;
    glow.on = g_glow_ready && engine == AmbientEngine::kPathIndirect && g_glow_lights.load(std::memory_order_relaxed) &&
              scene.instances != 0;
    const bool other_lamps =
        UpdateLamps(data, view_range, &lamps, &lamp_count, &lamp_remap, &prev_lamp_count, since_cut <= 1, &glow);
    static std::atomic<uint32_t> frames_since_find{ff7rt::glow::kFindFrames};  // (SampleGI's thread alone)
    uint32_t since_find = std::min(frames_since_find.load(std::memory_order_relaxed) + 1, ff7rt::glow::kFindFrames);
    const bool find_now = glow.on && (glow.view.cut || since_find >= ff7rt::glow::kFindFrames);
    if (find_now) since_find = 0;
    frames_since_find.store(since_find, std::memory_order_relaxed);
    if (find_now) {
      ff7rt::glow::FindInputs find;
      find.instances = scene.instances;
      find.environment = scene.environment_instances;
      find.records = scene.records;
      find.albedo_records = scene.albedo_records;
      find.sections = scene.sections;
      find.soup = scene.soup;
      find.view = view;
      find.tlas = scene.tlas;
      find.alpha_records = scene.alpha_limits[0];
      find.section_slots = scene.section_slots;
      find.soup_triangles = scene.alpha_limits[1];
      ff7rt::glow::RecordFind(list, find, data.view_frame, ff7rt::glow::Settings{}, glow.view);
    }
    steps.Done(kGiLamps);
    const uint32_t quality = ActiveQuality();
    const bool bounce = g_bounce_cache.load(std::memory_order_relaxed) &&
                        (engine == AmbientEngine::kPathIndirect || engine == AmbientEngine::kHybridRr ||
                         (quality >= kQualityMedium && RrForm(kRrReflections) && ReflectionsWanted()));
    ff7rt::probes::SetBounceTest(g_bounce_test.load(std::memory_order_relaxed));
    ff7rt::probes::SetPathRays(g_path_rays.load(std::memory_order_relaxed));
    ff7rt::probes::SetSceneryPairs(g_scenery_pairs.load(std::memory_order_relaxed));
    ff7rt::probes::SetBounceCache(bounce);
    // SHaRC carries distant bounces. Keep the close probes moving quickly
    // during camera changes and after re-enabling. On settled views spread
    // the same updates over twice as many frames (PT and RT Performance).
    static std::atomic<uint32_t> last_update{0xFFFFFFFFu}, probe_updates{0};
    const uint32_t prev = last_update.exchange(data.view_frame, std::memory_order_relaxed);
    if (data.view_frame - prev > 1u || since_cut == 0) probe_updates.store(0, std::memory_order_relaxed);
    const uint32_t pu = probe_updates.fetch_add(1, std::memory_order_relaxed);
    const bool reduce = PathTracedActive() || (!g_diagnostics && !gi_quality && !(tests & 2048u));
    if (reduce && bounce && pu >= 16u) {
      for (uint32_t c = 0; c < ff7rt::probes::kCascades; ++c) settings.periods[c] *= 2u;
    }
    // A camera cut: the probes that hold nothing of the new view, or the light of the last shot's lamps, in its first
    // frame. Ray Reconstruction begins its history with that picture.
    const bool new_shot = since_cut <= 1 && g_new_shot.load(std::memory_order_relaxed);
    const bool at_once = (other_lamps || (new_shot && ff7rt::probes::Elsewhere(data.view_camera))) &&
                         (g_bounce_test.load(std::memory_order_relaxed) & (kKeepLastShot | kNoUpdateAtOnce)) == 0;
    if (at_once) {
      ++g_updates_at_once;
      ff7rt::probes::RecordUpdateAtOnce(list, in, data.view_camera, data.view_frame, settings, lamps, lamp_count,
                                        glow.count);
    } else {
      ff7rt::probes::RecordTrace(list, in, data.view_camera, data.view_frame, settings, lamps, lamp_count, glow.count);
      g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiBlend);
      ff7rt::probes::RecordBlend(list, in);
    }
    if ((g_bounce_test.load(std::memory_order_relaxed) & kNoUpdateAsked) == 0)
      ff7rt::probes::RecordUpdateAsked(list, in);
    if (bounce) {
      g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiCache);
      ff7rt::probes::RecordBounceCache(list, in, cache_stale.exchange(false, std::memory_order_relaxed));
    }
    NoteHealth();
    g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kGiSample);
    steps.Done(kGiProbes);
    bool diffuse = false;
    const uint32_t rr_hits = gi_quality || quality >= kQualityUltra ? 2u : g_rr_hits.load(std::memory_order_relaxed);
    const bool reflections_ready = ReflectionsWanted() && Made(g_reflections_made, dev, width, height);
    ID3D12Resource* const reflection = reflections_ready ? ff7rt::reflections::Buffer() : nullptr;
    // Count compacted character and glossy queues as detail work in either renderer.
    struct Between {
      ID3D12GraphicsCommandList* list;
      CommandListData* data;
    } between = {list, &data};
    const auto before_extra = [](void* c) {
      auto* b = static_cast<Between*>(c);
      g_manager.NextPassTiming(b->list, &b->data->work, ff7rt::capture::Manager::kGiExtra);
    };
    bool shared_depth = false;
    // Both RT switches on. Use the same samples for diffuse and broad specular lobes
    // on each surface. Keep the independent passes available for either switch
    // alone, for the reference captures and if the joint queues cannot be allocated.
    const bool joint =
        engine == AmbientEngine::kHybridRr && !g_diagnostics && reflection && !(tests & (512u | 1024u | 4096u));
    if ((engine == AmbientEngine::kPathIndirect || joint) && reflection != nullptr) {
      using ff7rt::probes::IndirectMode;
      const auto mode = !joint                                        ? IndirectMode::kPath
                        : profile.UsesQuality(lighting::kReflections) ? IndirectMode::kRtGlossyQuality
                                                                      : IndirectMode::kRt;
      Mark(list, Marker::kPathIndirectPass);
      ff7rt::gi::LightInputs pixel_in = in;
      pixel_in.frame = data.view_frame & 0xFFFFu;
      const bool recorded = ff7rt::probes::RecordPathIndirect(
          list, pixel_in, rr_hits, reflection->GetGPUVirtualAddress(),
          (g_rr_contact.load(std::memory_order_relaxed) & 1u) != 0,
          g_emissive_reflections.load(std::memory_order_relaxed), g_emissive_k.load(std::memory_order_relaxed), true,
          joint ? (gi_quality ? kQualityHigh : kQualityMedium) : quality, g_pt_debug.load(std::memory_order_relaxed),
          since_cut, mode, before_extra, &between);
      if (recorded && joint) {
        ++g_joint_passes;
        ++g_reflection_rays;
      }
      // R4: what its glow samples met, for the walk's learned visibility (UpdateLamps reads it frames on).
      if (recorded && glow.count != 0)
        ff7rt::glow::RecordSeen(list, ff7rt::probes::ListBuffer(), ff7rt::probes::GlowSeenAt(), data.view_frame,
                                glow.generation);
      data.reflections_skip_rays = diffuse = recorded;
    }
    if (!diffuse && (engine == AmbientEngine::kPathIndirect || engine == AmbientEngine::kHybridRr)) {
      ff7rt::gi::LightInputs pixel_in = in;
      pixel_in.frame = data.view_frame & 0xFFFFu;
      const bool characters = g_rr_character_on.load(std::memory_order_relaxed);
      const uint32_t base_char_rays = g_rr_far_on.load(std::memory_order_relaxed) ? g_rr_character_rays : 4u;
      const uint32_t character_rays = gi_quality ? 4u : std::min(base_char_rays, 2u);
      const bool share = !g_diagnostics && reflection && !(tests & (512u | 1024u));
      diffuse = ff7rt::probes::RecordPixelLight(
          list, pixel_in, gi_quality ? 2u : 1u, rr_hits, 0, characters && character_rays > 1 ? character_rays : 0,
          characters ? g_rr_character_reach : 0, DetailBits(characters), before_extra, &between,
          g_rr_character_hits.load(std::memory_order_relaxed), g_props_as_environment.load(std::memory_order_relaxed),
          g_rr_diag_pass.load(std::memory_order_relaxed), !g_diagnostics && bounce && !(tests & 64u),
          share ? reflection->GetGPUVirtualAddress() : 0, since_cut);
      shared_depth = share && diffuse;
    } else if (engine == AmbientEngine::kProbesOnly) {
      ff7rt::probes::RecordSample(list, in);
      diffuse = true;
    }
    if (diffuse) g_gi_ran_at = g_presents.load(std::memory_order_relaxed);
    else if (GiOn()) NoteGiSkip("insufficient resources for this view, keeping the game's diffuse light");
    // Learn albedo with either RT effect alone. In PT the first composite checks
    // the bindings with the game still drawing its lamps.
    data.material_pending = true;
    data.direct_in = in;
    steps.Done(kGiPixels);
    // Stage 6: our reflections' inputs kept for the composite's dispatch (AtComposite), where their passes run after
    // the game's SSR draw, whose bindings give the game's motion vectors.
    if (reflections_ready) {
      static std::atomic<uint32_t> last_frame{0xFFFFFFFFu};
      static std::atomic<bool> last_path{false};
      ff7rt::reflections::Settings reflect;
      reflect.shared_depth = shared_depth;
      // Afresh too where path tracing took over the samples or gave them back: it keeps its characters' glossy samples
      // where the game form keeps a history (reflections.hlsl, TracedAt).
      const bool path = data.reflections_skip_rays;
      reflect.fresh = last_frame.exchange(data.view_frame) + 1 != data.view_frame;
      if (last_path.exchange(path) != path) reflect.fresh = true;
      // And at a camera cut, for the hold on path tracing's glossy parts (ReflectHold): the means it keeps are the
      // last shot's.
      if (g_new_shot.load(std::memory_order_relaxed)) reflect.fresh = true;
      data.reflections_pending = true;
      data.reflections_in = in;
      data.reflections_settings = reflect;
      {
        std::lock_guard lock(g_water_mutex);
        g_water_last_in = in;
        g_water_present = g_presents.load(std::memory_order_relaxed);
      }
    }
    // Stage 7 (PathTraced): initialize direct_light at SampleGI's view size; if we skipped the game's light draws in
    // this list, schedule DirectLightPT for AtComposite (after SSR provides motion vectors).
    data.direct_sized = PathTracedActive() && Made(g_direct_made, dev, width, height);
    if (data.direct_sized && data.direct_skipped_lights) {
      data.direct_pending = true;
      data.direct_remap = lamp_remap;
      data.direct_prev_lamps = prev_lamp_count;
      data.direct_frame = data.view_frame;
      data.direct_cut = g_new_shot.load(std::memory_order_relaxed);
    }
    ff7rt::probes::RecordEnd(list);
    ff7rt::gi::RecordEnd(list, in);
    g_manager.AtPassDone(list, &data.work);
  }
  ff7rt::compute::UavBarrier(list);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  steps.Done(kGiRest);
  if (ours) ++g_gi_passes;
  else {
    g_direct_view.store({});
    ForgetWaterInputs();
    NoteGiSkip(why);  // the game's dispatch issued, ours not
  }
  return true;
}

// The sky's votes of this list's SampleGI (gi.hpp, RecordVotes), cast here: the game has the pictures bound that give
// its baked light the colour it is shown in.
void AtCompositeVotes(command_list* cmd_list, CommandListData& data) {
  data.votes_pending = false;
  const Timer timer(kCbLight, kLightComposite);
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  const LightLayout& from = data.current.composite_direct;
  ff7rt::bake_grid::VoteInputs in;
  const buffer_range* ranges[2] = {};
  std::string why;
  if (layouts == nullptr) why = "no descriptor tracking";
  else if (!CanRestore(*layouts, data.compute, &why))
    ;
  else if (!ComputeEntry(dev, *layouts, data, from.depth, false, &in.depth) ||
           !ComputeEntry(dev, *layouts, data, from.gbuffer_a, false, &in.gbuffer_a) ||
           !ComputeEntry(dev, *layouts, data, from.gbuffer_b, false, &in.gbuffer_b) ||
           !ComputeEntry(dev, *layouts, data, from.gbuffer_d, false, &in.gbuffer_d))
    why = "the composite's scene depth or G-buffers are in no bound table";
  else BoundBakes(dev, *layouts, data, data.current.composite_bakes, "the composite", &in.bakes, ranges, &why);
  if (!why.empty()) {
    g_votes_missed.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(g_gi_mutex);
    g_votes_why = why;
    return;
  }
  g_votes_missed.store(0, std::memory_order_relaxed);
  in.bakes.view = data.direct_in.view;
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kAmbientPass);
  ff7rt::gi::RecordVotes(list, in, data.direct_in.width, data.direct_in.height);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
}

// Stage 7 item 3 (PathTraced): runs DirectLightPT + DirectLightFinish at the composite's dispatch, writing our
// ReSTIR DI lamps + soft-disc sun additively into OutTextureColor UAV (where Fit == 0) before the composite runs.
void AtCompositeDirect(command_list* cmd_list, CommandListData& data) {
  const bool trace_direct = data.direct_pending, judged_first = data.direct_judged;
  data.direct_pending = data.material_pending = false;
  data.direct_view_asked = data.direct_judge_asked = data.direct_judged =
      false;  // (another view in this list asks again)
  const Timer timer(kCbLight, kLightComposite);
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  std::string why;
  D3D12_GPU_DESCRIPTOR_HANDLE scene_color = {};
  D3D12_GPU_DESCRIPTOR_HANDLE srvs[8] = {};
  const LightLayout& dl = data.current.composite_direct;
  if (!dl.has_direct_inputs()) why = "composite G-buffer/AO/ThinFilm bindings not known";
  else if (data.current.composite_out.reg == 0xFF) why = "composite OutTextureColor UAV binding not known";
  else if (layouts == nullptr) why = "no descriptor tracking";
  else if (!CanRestore(*layouts, data.compute, &why))
    ;
  else if (!ComputeEntry(dev, *layouts, data, data.current.composite_out, true, &scene_color))
    why = "composite OutTextureColor UAV not in bound table";
  else {
    const ff7r::Binding bindings[8] = {dl.depth,     dl.gbuffer_a, dl.gbuffer_b, dl.gbuffer_c,
                                       dl.gbuffer_d, dl.gbuffer_e, dl.ao,        dl.thin_film};
    for (int i = 0; i < 8; ++i) {
      if (!ComputeEntry(dev, *layouts, data, bindings[i], false, &srvs[i])) {
        why = "composite G-buffer/AO/ThinFilm SRV not in bound table";
        break;
      }
    }
  }
  if (!why.empty()) {
    g_direct_view.store({});
    return NoteDirectSkip(why);
  }

  ff7rt::direct_light::Inputs din;
  din.depth = srvs[0];
  din.gbuffer_a = srvs[1];
  din.gbuffer_b = srvs[2];
  din.gbuffer_c = srvs[3];
  din.gbuffer_d = srvs[4];
  din.gbuffer_e = srvs[5];
  din.ao = srvs[6];
  din.thin_film = srvs[7];
  if (data.ssr_velocity.ptr != 0 && HeapOf(dev, data.ssr_velocity.ptr) == HeapOf(dev, scene_color.ptr))
    din.velocity = data.ssr_velocity;
  din.scene_color = scene_color;
  din.view = data.direct_in.view;
  din.tlas = data.direct_in.tlas;
  din.records = data.direct_in.records;
  din.uv_soup = data.direct_in.uv_soup;
  din.masks = data.direct_in.masks;
  memcpy(din.alpha_limits, data.direct_in.alpha_limits, sizeof(din.alpha_limits));
  din.fit = data.direct_in.fit;
  din.first_mover = data.direct_in.environment_instances;
  din.lamps = ff7rt::probes::LastLamps(&din.lamp_count);
  din.lamp_remap = data.direct_remap;
  din.prev_lamp_count = data.direct_prev_lamps;
  din.has_sun = data.direct_has_sun;
  if (din.has_sun) memcpy(din.sun_rows, data.direct_sun_rows, sizeof(din.sun_rows));
  din.sun_scaled = data.direct_sun_scaled && g_sun_scaled.load(std::memory_order_relaxed);
  // (rr_diag: the light without its sun or its lamps, as the bounced light's passes leave them out.)
  const uint32_t left_out = g_rr_diag.load(std::memory_order_relaxed);
  if ((left_out & 1u) != 0) din.has_sun = false;
  if ((left_out & 2u) != 0) din.lamp_count = 0;
  din.level_map = LevelShadowMap();
  din.width = data.direct_in.width;
  din.height = data.direct_in.height;
  din.frame = data.direct_frame;
  din.pre_exposure = data.direct_in.pre_exposure;
  din.normal_bias = g_normal_bias;
  din.normal_scale = g_normal_scale;
  din.light_bias = g_light_bias;
  din.hair_bias = g_hair_bias.load(std::memory_order_relaxed);
  din.hair_lets = g_hair_lets.load(std::memory_order_relaxed);
  din.pairs = PairsOr(2);
  din.lamp_clearance = g_local_unshadowed_clearance;
  din.soft_lamp = true;
  din.soft_sun = RrForm(kRrSun);
  din.no_ssao = true;  // PathTraced traces exact ray visibility for lamps & sun; material AO (GBufferC.a) is kept
  din.no_glossy_ris = ActiveQuality() <= kQualityMedium;
  // The game's lights went by this frame's verdict, or by the one before it where that came too late for them.
  din.check_prev_fit = !judged_first;
  din.cut = trace_direct && (g_test_cut.exchange(false, std::memory_order_relaxed) || data.direct_cut);
  din.fills_cast = !g_diagnostics;
  const uint32_t blockers = g_show_blockers.load(std::memory_order_relaxed);
  static constexpr uint32_t kBlockerBits[] = {0, 64, 32, 96};
  const uint32_t tests = g_pt_debug.load(std::memory_order_relaxed);
  din.test_bits = (tests & 128u) | (((tests >> 24) & 15u) > 1 ? 1u : 0u) | kBlockerBits[std::min(blockers, 3u)];
  static std::atomic<uint32_t> last_direct_frame{0xFFFFFFFFu};
  din.fresh = trace_direct && last_direct_frame.exchange(data.direct_frame) + 1 != data.direct_frame;
  // The last frame's lamps, by which its samples were drawn: this pass's own, where the remap counts as many.
  static std::atomic<D3D12_GPU_VIRTUAL_ADDRESS> last_lamps{0};
  static std::atomic<uint32_t> last_lamp_count{0};
  if (trace_direct) {
    const D3D12_GPU_VIRTUAL_ADDRESS then = last_lamps.exchange(din.lamps, std::memory_order_relaxed);
    const uint32_t then_count = last_lamp_count.exchange(din.lamp_count, std::memory_order_relaxed);
    if (then_count != din.prev_lamp_count) din.fresh = true;  // (the remap is of other lamps than the samples')
    if (!din.fresh) din.lamps_then = then;
  }
  const auto arm_next_view = [&] {
    if (data.direct_sized && din.tlas && din.fit && din.view && din.width <= UINT16_MAX && din.height <= UINT16_MAX)
      g_direct_view.store({static_cast<uint32_t>(g_presents.load()), static_cast<uint16_t>(din.width),
                           static_cast<uint16_t>(din.height)});
  };

  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kDirectLightPass);
  // Sample pre-lamp OutTextureColor UAV (base-pass emissive only, since local/sun light draws were skipped under
  // ReplaceWhereFits where Fit == 0) + diffuse section albedo right before DirectLightPT adds direct light.
  if (g_screen_ready.load(std::memory_order_relaxed) && din.pre_exposure > 0.0f && data.direct_in.section_slots > 0) {
    if (ID3D12Resource* sections_res = g_manager.section_albedo()) {
      const auto state_of = [](ff7rt::capture::ListWork::State s) {
        using S = ff7rt::capture::ListWork::State;
        switch (s) {
          case S::kUav:
            return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
          case S::kRead:
            return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
          case S::kReadPixel:
            return D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
          case S::kCopySource:
            return D3D12_RESOURCE_STATE_COPY_SOURCE;
          case S::kCopyDest:
            return D3D12_RESOURCE_STATE_COPY_DEST;
          default:
            return D3D12_RESOURCE_STATE_COMMON;
        }
      };
      const D3D12_RESOURCE_STATES sec_state = state_of(data.work.sections);
      // The albedo records too: an environment mesh's colour is learned into its record (learned_albedo.hlsli).
      ID3D12Resource* records_res = g_manager.albedo_records();
      const D3D12_RESOURCE_STATES rec_state = state_of(data.work.albedo_records);
      static std::atomic<uint32_t> pt_emissive_samplings{0};
      const uint32_t n = pt_emissive_samplings.fetch_add(1, std::memory_order_relaxed);
      ff7rt::screen::EmissiveUavInputs ein;
      ein.depth = din.depth;
      ein.gbuffer_b = din.gbuffer_b;
      ein.gbuffer_c = din.gbuffer_c;
      ein.scene_color = din.scene_color;
      ein.view = din.view;
      ein.tlas = din.tlas;
      ein.records = din.records;
      ein.uv_soup = din.uv_soup;
      ein.masks = din.masks;
      ein.albedo_records = data.direct_in.albedo_records;
      ein.sections = data.direct_in.section_albedo;
      ein.fit = din.fit;
      memcpy(ein.alpha_limits, din.alpha_limits, sizeof(ein.alpha_limits));
      ein.section_slots = data.direct_in.section_slots;
      ein.width = din.width;
      ein.height = din.height;
      ein.inv_pre_exposure = 1.0f / din.pre_exposure;
      ein.emissive_cell = ff7rt::survey::SectionEmissiveCell(n);
      ein.albedo_subcell = ((n >> 4) & 3u) | (((n >> 6) & 3u) << 8);
      ein.sample_emissive = trace_direct && g_emissive_reflections.load(std::memory_order_relaxed);
      ein.sample_albedo = true;
      ff7rt::compute::Transition(list, sections_res, sec_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      if (records_res != nullptr && rec_state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        ff7rt::compute::Transition(list, records_res, rec_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      ff7rt::scene_fit::BeginPrevPredicate(list, ff7rt::scene_fit::Run::kWhereFits);
      bool sampled = false;
      {
        std::lock_guard lock(g_screen_mutex);
        sampled = g_screen_pass.RecordEmissiveUav(list, ein);
      }
      ff7rt::scene_fit::EndPrevPredicate(list);
      ff7rt::compute::Transition(list, sections_res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, sec_state);
      if (records_res != nullptr && rec_state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
        ff7rt::compute::Transition(list, records_res, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, rec_state);
      else ff7rt::compute::UavBarrier(list);
      if (sampled && ein.sample_emissive) ++g_emissive_passes;
    }
  }
  if (!trace_direct) {
    arm_next_view();
    RestoreCompute(list, data.compute);
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
    Mark(list, Marker::kBackToGame);
    return;
  }
  g_manager.BeginPassTiming(list, &data.work, ff7rt::capture::Manager::kDirectLight);
  ff7rt::probes::RecordBegin(list);
  // Phase 2: splat pure base-pass emissive from pre-lamp OutTextureColor UAV into SHaRC world cells (<0.05 ms) so
  // neon signs, floor puck lights, Mako pools, and bar lights emit real colored multi-bounce GI and reflections.
  // Predicated on prev_verdict == 0 (alongside Fit[0] == 0 inside the shader) so 1->0 Fit transitions never sample
  // game-lit SceneColor as emissive.
  if (g_emissive_reflections.load(std::memory_order_relaxed) && ff7rt::probes::BounceCacheOn() &&
      din.pre_exposure > 0.0f) {
    ff7rt::gi::LightInputs ein_b = data.direct_in;
    ein_b.depth = din.depth;
    ein_b.gbuffer_a = din.gbuffer_a;
    ein_b.gbuffer_b = din.gbuffer_b;
    ein_b.b = din.scene_color;
    ein_b.velocity = din.velocity;
    ein_b.frame = din.frame;
    ein_b.pre_exposure = din.pre_exposure;
    ff7rt::scene_fit::BeginPrevPredicate(list, ff7rt::scene_fit::Run::kWhereFits);
    ff7rt::probes::RecordBounceEmissive(list, ein_b);
    ff7rt::scene_fit::EndPrevPredicate(list);
  }
  const bool done = ff7rt::direct_light::Record(list, din, &why);
  ff7rt::probes::RecordEnd(list);
  g_manager.AtPassDone(list, &data.work);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  if (done) {
    arm_next_view();
    ++g_direct_passes;
    g_direct_ran_at = g_presents.load(std::memory_order_relaxed);
  } else {
    g_direct_view.store({});
    NoteDirectSkip(why);
  }
}

// Stage 6 (docs/plan.md, "Reflections, the game form", "Reflections in motion"): at the composite's dispatch, with the
// inputs this list's SampleGI kept and our clone patched for the specular path bound: our rays (reflections.hpp,
// RecordRays: with the SSR draw's scene depth, G-buffers and motion vectors where they were found, else SampleGI's
// descriptors and no motion vectors), then the game's SSR texture through our sums (RecordResolve: copied into our
// output, ours over it where we have a surface, copied back), then the game's compute state back for the composite's
// own dispatch.
void AtComposite(command_list* cmd_list, CommandListData& data) {
  data.reflections_pending = false;
  const Timer timer(kCbLight, kLightComposite);
  const auto* layouts = ff7r::Layouts::Of(cmd_list->get_device());
  std::string why;
  const bool reflects = (data.current_pipeline == data.current.clone && data.current.clone_reflects) ||
                        (data.current_pipeline == data.current.clone_ours && data.current.clone_ours_reflects);
  if (!reflects) why = "the composite bound is no clone of ours with the specular path";
  else if (data.ssr_texture == nullptr) why = "no SSR draw before the composite in its command list";
  else if ((data.ssr_state & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE) == 0)
    why = "the SSR texture is in no state the composite reads it in (" + std::to_string(data.ssr_state) + ")";
  else if (layouts == nullptr) why = "no descriptor tracking";
  else CanRestore(*layouts, data.compute, &why);
  if (!why.empty()) return NoteReflectionSkip(why);
  ff7rt::gi::LightInputs in = data.reflections_in;
  ff7rt::reflections::Settings settings = data.reflections_settings;
  if (data.ssr_depth.ptr != 0 && data.ssr_gbuffer_a.ptr != 0 && data.ssr_gbuffer_b.ptr != 0 &&
      data.ssr_velocity.ptr != 0) {
    in.depth = data.ssr_depth;
    in.gbuffer_a = data.ssr_gbuffer_a;
    in.gbuffer_b = data.ssr_gbuffer_b;
    in.velocity = data.ssr_velocity;
    settings.velocity = true;
  }
  in.b = {};  // our passes write no B
  settings.emissive = g_emissive_reflections.load(std::memory_order_relaxed);
  settings.emissive_k = g_emissive_k.load(std::memory_order_relaxed);
  // The RR form ("Every effect as NVIDIA intends", docs/plan.md): every pixel's ray every frame, nothing kept or
  // filtered, its hit distance for Ray Reconstruction (FF7RT_SpecularHitDistance, NPC Motion's evaluation).
  if (RrForm(kRrReflections)) {
    const auto profile = Profile();
    const bool high = profile.UsesQuality(lighting::kReflections);
    const uint32_t rr_hits = high ? 2u : g_rr_hits.load(std::memory_order_relaxed);
    settings = ff7rt::reflections::RrForm(settings);
    settings.shared_sample = !g_diagnostics;
    settings.compact = (g_bake_test.load(std::memory_order_relaxed) & 512u) == 0;
    settings.smooth_one_hit = rr_hits <= 1;
    settings.rough_one_hit = settings.rougher_one_hit =
        rr_hits <= 1 || g_rr_rough_one_hit.load(std::memory_order_relaxed);
    if (g_rr_character_on.load(std::memory_order_relaxed)) {
      settings.character_rays = high ? 4u : 2u;
      settings.character_reach = g_rr_character_reach;
      settings.glossy_form = static_cast<uint32_t>(g_rr_glossy_form.load(std::memory_order_relaxed));
    }
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, Marker::kReflectionsPass);
  const bool skip_rays = data.reflections_skip_rays;
  data.reflections_skip_rays = false;
  // Path tracing wrote the frame's samples at SampleGI's dispatch: its characters' glossy parts are held by their own
  // motion here, where the game's motion vectors are bound (reflections.hpp, Settings::held).
  if (skip_rays || (!g_diagnostics && settings.character_rays > 0)) {
    settings.held = true;
    settings.glossy_form = static_cast<uint32_t>(g_rr_glossy_form.load(std::memory_order_relaxed));
    const uint32_t pt_debug = g_pt_debug.load(std::memory_order_relaxed);
    settings.held_test = ((pt_debug >> 12) & 7u) | (((pt_debug >> 18) & 1u) << 3);
  }
  g_manager.BeginPassTiming(
      list, &data.work, skip_rays ? ff7rt::capture::Manager::kReflectResolve : ff7rt::capture::Manager::kReflectRays);
  ff7rt::probes::RecordBegin(list);
  if (!skip_rays) {
    ff7rt::reflections::RecordRays(list, in, settings);
    ++g_reflection_rays;
    g_manager.NextPassTiming(list, &data.work, ff7rt::capture::Manager::kReflectResolve);
  }
  const bool done = ff7rt::reflections::RecordResolve(list, in, settings, data.ssr_texture, data.ssr_state, &why);
  ff7rt::probes::RecordEnd(list);
  g_manager.AtPassDone(list, &data.work);
  RestoreCompute(list, data.compute);
  list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
  Mark(list, Marker::kBackToGame);
  if (done) {
    ++g_reflection_resolves;
    g_reflections_ran_at = g_presents.load(std::memory_order_relaxed);
  } else {
    NoteReflectionSkip(why);
  }
}

}  // namespace ff7rt::addon
