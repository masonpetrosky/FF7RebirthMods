// Shared harness state for probes_test.cpp and its split test modules (probes_lamps_test.cpp,
// probes_rr_test.cpp, probes_pixel_test.cpp, probes_pt_reference_test.cpp).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "ao_trace.hpp"
#include "gi_scene.hpp"
#include "indirect/gi.hpp"
#include "indirect/probes.hpp"
#include "lamps/lamps.hpp"
#include "pfm.hpp"

namespace ff7rt::probes_test {

inline constexpr uint32_t kStep = 4;
inline constexpr uint32_t kRefSamples = 32, kRefDispatches = 32;
inline constexpr double kTileFloor = 0.1;

inline double Luminance(double r, double g, double b) {
  return 0.2126 * r + 0.7152 * g + 0.0722 * b;
}

inline double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

using test::WritePfm;

struct Tile {
  bool valid = false;
  double ratio = 0, reference = 0;
};

struct Fitting {
  double p10 = 0, median = 0, p90 = 0, dark = 0;
};

struct Context {
  ff7rt::test::GiScene& scene;
  ff7rt::test::Gpu& gpu;
  ff7rt::test::Checks& check;
  ff7rt::gi::LightInputs& in;
  ff7rt::gi::LightInputs& game_in;
  ff7rt::probes::Settings& every;
  ff7rt::probes::Settings& game_schedule;
  uint32_t width = 0, height = 0;
  size_t pixels = 0;
  uint32_t ref_w = 0, ref_h = 0;
  uint32_t pu = 0, su = 0;
  const float* camera = nullptr;
  const float* pre = nullptr;
  const float* translated_camera = nullptr;
  float pre_exposure = 1.0f;
  uint32_t& frame;
  D3D12_GPU_VIRTUAL_ADDRESS& lamp_address;
  uint32_t& lamp_count;
  D3D12_GPU_VIRTUAL_ADDRESS& ref_lamp_address;
  uint32_t& ref_lamp_count;
  D3D12_GPU_VIRTUAL_ADDRESS& gbuffer_c_address;
  ID3D12Resource* out = nullptr;
  ID3D12Resource* zeros = nullptr;
  ID3D12Resource* screen_out = nullptr;
  ID3D12Resource* ao_out = nullptr;
  ID3D12PipelineState* paths_pso = nullptr;
  ID3D12PipelineState* paths_one_pso = nullptr;
  ID3D12RootSignature* test_root = nullptr;
  ff7rt::test::AoTrace* ao_pass = nullptr;
  std::string& error;

  // Flags & CLI options used by split modules.
  bool gbv = false;
  std::string images;
  std::string lamps_dir;
  uint32_t lamp_copies = 1;
  bool gather = false;
  int gather_hits = 1;
  uint32_t contact_frames = 0;
  uint32_t pixel_frames = 0;
  uint32_t pixel_hits = 2;
  bool bounce_cache = false;
  bool pixel_lag = false;
  uint32_t pixel_tag = 0;
  uint32_t character_flares = 0;
  std::string flares_only;
  uint32_t character_rays = 4;
  uint32_t character_reach = 0;
  std::string reflections;
  std::string rr_frames;
  uint32_t rr_frame_count = 0;
  bool pt_frames = false;
  uint32_t pt_test_bits = 0;
  uint32_t pt_since_cut = 255;
  uint32_t pt_reference = 0;
  uint32_t rr_cut_at = 0xFFFFFFFFu;
  bool rr_cut_cache = false;
  bool rr_dump_b = false;
  bool bounce_watch = false;
  std::string rr_upscaler;
  std::string emissive_bin;
  uint32_t rr_reflect_reach = 3;
  uint32_t rr_reflect_rays = 3;
  uint32_t rr_glossy_form = 0;
  const std::vector<std::pair<float, uint32_t>>& rr_fake_motion;
  std::string sword_test;
  std::string emissive_test;
  bool rr_profile = false;
  const char* argv2 = nullptr;
  const char* argv5 = nullptr;
  const char* argv6 = nullptr;
  const char* argv7 = nullptr;

  // Shared scene arrays.
  const std::vector<uint8_t>& fits;
  const std::vector<uint8_t>& gbuffer_c;
  const std::vector<uint8_t>& ssr_capture;
  const std::vector<uint8_t>& view;
  const std::vector<float>& facing;
  const std::vector<float>& ref;
  const std::vector<float>& ref_one;
  const std::vector<float>& light;
  const std::vector<float>& one_light;
  const std::vector<ff7rt::lamps::Lamp>& day_lamps;

  // Shared helper callbacks from main().
  std::function<std::vector<ff7rt::lamps::Lamp>(const std::string&)> load_lamps;
  std::function<void(const ff7rt::probes::Settings&, uint32_t, const float*)> update;
  std::function<std::vector<float>()> sample_light;
  std::function<void(const char*)> probe_census;
  std::function<std::vector<float>(ID3D12PipelineState*)> run_reference;
  std::function<std::vector<float>()> gather_raw;
  std::function<std::vector<float>(const std::vector<float>&)> place_gathered;
  std::function<std::vector<float>()> gather_light;
  std::function<std::vector<Tile>(const std::vector<float>&, const std::vector<float>&, const std::vector<uint8_t>*)>
      tiles_of;
  std::function<void(const char*, const std::vector<std::vector<float>>&)> independence;
  std::function<Fitting(const char*, const std::vector<float>&, bool, const std::vector<float>*, const char*)>
      fitting_report;
  std::function<void(const char*, const std::vector<float>&, const std::vector<float>&)> against_gather;
  std::function<std::vector<float>(const std::vector<float>&, const std::vector<float>&)> as_composite;
  std::function<std::vector<float>(bool)> ao_converged;
  std::function<ID3D12PipelineState*(const void*, size_t, const char*)> pso;
  std::function<void(ID3D12GraphicsCommandList*, ID3D12PipelineState*, ID3D12Resource*, const ff7rt::gi::LightInputs&,
                     uint32_t, uint32_t, uint32_t, const float*)>
      bind_test;
  std::function<std::vector<float>()> specular_light;
  std::function<int()> finish;

  // --moving-set: characters and props are all the view shows, in a set that flies (the Chapter 12 cabin).
  bool moving_set = false;
  std::string rr_form;        // --rr-form
  uint32_t update_times = 0;  // --update-profile: the probes' update alone, timed so many times
  bool direct_only =
      false;  // --direct-only: of --player-noise or --player-profile the lamps' and the sun's light alone
  // --player-variants: a folder of tools/shader_variants.py, whose code is compared or timed.
  std::string variants;
  // --diffuse-only <median> <tails>: the environment's diffuse light alone, judged by these marks (a lamp-lit scene's
  // guard in the suite, tools/run_tests.sh's pt_lamps); 0: item 5's whole check.
  float diffuse_median = 0, diffuse_tails = 0;
  uint32_t view_drift = 0;  // --view-drift: with --view, how far the bounced light wanders over so many stretches
  std::string view_change;  // --view-change: with --view, how soon the bounced light follows a change (RunChange)
  uint32_t pt_seed = 0;     // --pt-seed: added to the first frame of the suite's runs (another seed for their numbers)
};

// Split modules (linked into probes_test.exe).
int RunProbesLampChecks(Context& ctx);
bool RunProbesRrChecks(Context& ctx, int* exit_code);
// Build 37's learning of what glows, offline: the pre-lamp SceneColor in `bin` (R16G16B16A16_FLOAT, width x height)
// through every cell of the screen pass's emissive grid, Finalize after each, into in.section_albedo's emissive
// slots (albedo.hlsli, HitEmissive). False when `bin` is no such picture; with `queries`, each cell's time into `ms`.
bool LearnEmissive(ff7rt::test::Gpu& gpu, ff7rt::test::GiScene& scene, ff7rt::test::Checks& check,
                   const ff7rt::gi::LightInputs& in, uint32_t width, uint32_t height, const std::string& bin,
                   ID3D12QueryHeap* queries, ID3D12Resource* stamps, UINT64 ticks, std::vector<double>* ms);
void RunProbesPixelChecks(Context& ctx);
// `own_rays` (--player-own-rays): only the bounced light, over that many frames, against rays of each hit's and each
// pixel's own; with ctx.variants theirs, or with `profile` their times.
void RunPlayerLighting(Context& ctx, bool profile, bool noise, uint32_t own_rays);
void RunStaleLighting(Context& ctx, uint32_t coarser);
void RunRoomViews(Context& ctx, const std::vector<std::string>& views);  // tests/probes_view_test.cpp
// --player-cuts: the same view cut to so many times, its light in the second after held to the settled one
// (tests/probes_player_cuts_test.cpp).
// --place-cuts, --lamp-cuts or --night-cuts: one PT case with a tile recording for cut_light.py.
// --switch-cuts: alternate two disjoint lamp colors in place, with an independent reference for each.
// --moving-cuts: cut back to the moving set. Check the first and second frames separately.
enum class CutCase { kAll, kPlace, kLamps, kNight, kSwitch, kMoving };
void RunPlayerCuts(Context& ctx, uint32_t cuts, CutCase which);
void RunProbesPtReference(Context& ctx);
// The game's specular factor at the reference's pixels (tests/gi_reference.hlsl, Factor: float4 a reference pixel,
// the factor and the roughness), what the composite multiplies R by; empty, and a failed check, without its pipeline
// or G-buffer C.
std::vector<float> GameFactor(Context& ctx);

}  // namespace ff7rt::probes_test
