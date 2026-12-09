// Stage 7 item 3: path-traced direct light (ReSTIR DI Form B for local lamps + soft-disc sun shadow ray),
// writing `(lamps + sun) * PreExposure` additively into the game's SceneColor UAV (`OutTextureColor`) right before
// the ambient/reflection composite (when Fit == 0).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::direct_light {

struct Inputs {
  // Game descriptors in the currently bound shader-visible SRV/UAV heap (no SetDescriptorHeaps call).
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {};
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_a = {};
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_b = {};
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_c = {};  // sRGB view
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_d = {};
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_e = {};
  D3D12_GPU_DESCRIPTOR_HANDLE ao = {};           // ScreenSpaceAOTexture
  D3D12_GPU_DESCRIPTOR_HANDLE thin_film = {};    // View_ThinFilmTableTexture
  D3D12_GPU_DESCRIPTOR_HANDLE velocity = {};     // GBufferVelocityTexture (0 if unbound)
  D3D12_GPU_DESCRIPTOR_HANDLE scene_color = {};  // OutTextureColor UAV (unused when test_out != 0)

  // Constant buffers and acceleration structure / geometry buffers.
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0;
  D3D12_GPU_VIRTUAL_ADDRESS records = 0;
  D3D12_GPU_VIRTUAL_ADDRESS uv_soup = 0;
  D3D12_GPU_VIRTUAL_ADDRESS masks = 0;
  uint32_t alpha_limits[3] = {};
  D3D12_GPU_VIRTUAL_ADDRESS fit = 0;

  // Lamps buffer + grid (from probes::LastLamps or tests) and optional previous->current remap table.
  D3D12_GPU_VIRTUAL_ADDRESS lamps = 0;
  uint32_t lamp_count = 0;
  D3D12_GPU_VIRTUAL_ADDRESS lamp_remap = 0;
  uint32_t prev_lamp_count = 0;

  // Sun DeferredLightUniforms (112 bytes, 7 float4 rows) when has_sun is true.
  bool has_sun = false;
  float sun_rows[28] = {};

  // Frame parameters & biases.
  uint32_t width = 0, height = 0;
  uint32_t frame = 0;
  float pre_exposure = 1.0f;
  float normal_bias = 2.0f, normal_scale = 0.002f, light_bias = 1.0f, hair_bias = 8.0f;
  float lamp_clearance = 25.0f;

  // ReSTIR DI settings (Form B defaults).
  bool soft_lamp = true;
  bool soft_sun = true;
  bool temporal = true;
  bool fresh = false;
  bool no_permute = false;
  bool sun_only = false;
  bool no_ssao = false;
  bool no_glossy_ris = false;
  bool check_prev_fit = false;  // in-game: sync with AtLightingDraw's previous Fit verdict (scene_fit::kPrevVerdictAt)
  bool cut = false;             // tests: a camera cut on demand (kFlagCut)
  uint32_t test_bits = 0;       // tests: the add-on's g_pt_debug
  uint32_t di_candidates = 8;
  float di_m_cap = 20.0f;

  // Offline test output (16 B/px RGB + lum). When non-zero, uses the TEST_OUT pipeline and ignores scene_color.
  D3D12_GPU_VIRTUAL_ADDRESS test_out = 0;
  bool test_accumulate = false;
};

bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error);
bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height, std::string* error = nullptr);
void Tick();  // advances deferred-release clock for resized state buffers
void Shutdown();
bool ready();

// Uploads a frame's lamp index remap table (prev_idx -> cur_idx) into a ring buffer; returns 0 if empty or unready.
D3D12_GPU_VIRTUAL_ADDRESS UploadRemap(const uint32_t* remap, uint32_t count);

// Records DirectLightPT + DirectLightFinish (with UAV barriers). Assumes State is in COMMON before and leaves it in
// COMMON after. Returns false if unready or inputs do not fit.
bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, std::string* why = nullptr);

}  // namespace ff7rt::direct_light
