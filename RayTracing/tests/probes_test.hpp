// Shared harness state for probes_test.cpp and its split test modules (probes_lamps_test.cpp,
// probes_rr_test.cpp, probes_pixel_test.cpp).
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
#include "gi.hpp"
#include "gi_scene.hpp"
#include "lamps.hpp"
#include "probes.hpp"
#include "screen_probes.hpp"

namespace ff7rt::probes_test {

inline constexpr uint32_t kStep = 4;
inline constexpr uint32_t kRefSamples = 32, kRefDispatches = 32;
inline constexpr double kTileFloor = 0.1;

inline double Luminance(double r, double g, double b) { return 0.2126 * r + 0.7152 * g + 0.0722 * b; }

inline double Percentile(std::vector<double> v, double p) {
  if (v.empty()) return 0;
  const size_t k = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
  std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(k), v.end());
  return v[k];
}

inline void WritePfm(const std::string& path, uint32_t width, uint32_t height, const std::vector<float>& rgb) {
  std::ofstream f(path, std::ios::binary);
  const std::string header = "PF\n" + std::to_string(width) + " " + std::to_string(height) + "\n-1.0\n";
  f.write(header.data(), static_cast<std::streamsize>(header.size()));
  for (uint32_t y = height; y-- > 0;)
    f.write(reinterpret_cast<const char*>(rgb.data() + size_t{y} * width * 3), std::streamsize{width} * 12);
}

struct Tile {
  bool valid = false;
  double ratio = 0, reference = 0;
};

struct ScreenSteadiness {
  double noise_median = 0, noise_p90 = 0, drift_median = 0, drift_p90 = 0;
  double noise_by_tile[4] = {};
  std::vector<float> mean;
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
  uint32_t screen_frames = 0;
  bool screen_diagnosis = false;
  std::string screen_dump;
  uint32_t floor_frames = 0;
  uint32_t floor_reach = 3;
  uint32_t floor_character_rays = 0;
  uint32_t floor_details = 0;
  uint32_t floor_first_dynamic = 0;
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
  uint32_t restir_frames = 0;
  uint32_t restir_long = 0;
  uint32_t restir_trace = 0;
  std::string restir_dump;
  uint32_t guided_frames = 0;
  std::string reflections;
  std::string rr_frames;
  uint32_t rr_frame_count = 0;
  bool pt_frames = false;
  std::string rr_upscaler;
  std::string emissive_bin;
  uint32_t rr_reflect_reach = 3;
  uint32_t rr_reflect_rays = 3;
  uint32_t rr_glossy_form = 0;
  bool& screen_along;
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
  std::function<ff7rt::screen_probes::Settings()> screen_settings;
  std::function<ScreenSteadiness(uint32_t, const std::vector<uint8_t>&, const std::string&)> screen_steadiness;
  std::function<void(const char*, const ScreenSteadiness&)> screen_noise_by_tile;
  std::function<void(uint32_t)> screen_cost;
  std::function<std::vector<float>(uint32_t)> screen_light;
  std::function<double(const std::vector<float>&, const std::vector<uint8_t>&)> fallback_share;
  std::function<std::vector<Tile>(const std::vector<float>&, const std::vector<float>&, const std::vector<uint8_t>*)>
      tiles_of;
  std::function<void(const char*, const std::vector<std::vector<float>>&)> independence;
  std::function<Fitting(const char*, const std::vector<float>&, bool, const std::vector<float>*, const char*)>
      fitting_report;
  std::function<void(const char*, const std::vector<float>&, const std::vector<float>&)> against_gather;
  std::function<std::vector<float>(const std::vector<float>&, const std::vector<float>&)> as_composite;
  std::function<std::vector<float>(bool)> ao_converged;
  std::function<ID3D12PipelineState*(const void*, size_t, const char*)> pso;
  std::function<void(ID3D12GraphicsCommandList*, ID3D12PipelineState*, ID3D12Resource*,
                     const ff7rt::gi::LightInputs&, uint32_t, uint32_t, uint32_t, const float*)>
      bind_test;
  std::function<int()> finish;
};

// Split modules (linked into probes_test.exe).
int RunProbesLampChecks(Context& ctx);
bool RunProbesRrChecks(Context& ctx, int* exit_code);
void RunProbesPixelChecks(Context& ctx);

}  // namespace ff7rt::probes_test
