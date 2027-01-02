// The direct light of the lamps and the sun (src/direct/direct_light.hlsl), writing `(lamps + sun) * PreExposure`
// additively into the game's SceneColor UAV (`OutTextureColor`) right before the ambient/reflection composite (when Fit
// == 0). SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <memory>
#include <string>

#include "lighting/hair_light.hpp"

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
  D3D12_GPU_VIRTUAL_ADDRESS leaf_positions = 0;
  D3D12_GPU_VIRTUAL_ADDRESS masks = 0;
  uint32_t alpha_limits[3] = {};
  D3D12_GPU_VIRTUAL_ADDRESS fit = 0;

  uint32_t first_mover = 0xFFFFFFFFu;  // the TLAS's first instance that may move (for the test bits alone)

  // Lamps buffer + grid (from probes::LastLamps or tests), and where the last frame's lamps are among them and these
  // among those (UploadRemap).
  D3D12_GPU_VIRTUAL_ADDRESS lamps = 0;
  uint32_t lamp_count = 0;
  D3D12_GPU_VIRTUAL_ADDRESS lamp_remap = 0;
  uint32_t prev_lamp_count = 0;

  // Sun DeferredLightUniforms (112 bytes, 7 float4 rows) when has_sun is true.
  bool has_sun = false;
  float sun_rows[28] = {};
  bool sun_scaled = false;  // the game's own scales of it, from the View (kFlagSunScaled)
  // The sky's buffer (gi.hpp) with the level's shadow map in it (sun_map.hpp), in the COMMON state; null: none for this
  // light.
  ID3D12Resource* level_map = nullptr;

  // Frame parameters & biases.
  uint32_t width = 0, height = 0;
  uint32_t frame = 0;
  float pre_exposure = 1.0f;
  float normal_bias = 2.0f, normal_scale = 0.002f, light_bias = 1.0f;
  float hair_bias = kHairStart, hair_lets = kHairLets;  // hair_light.hpp's HairWord
  uint32_t pairs = 2;                                   // surface_rays.hlsli's BodyRaysLog2
  float lamp_clearance = 25.0f;

  bool soft_lamp = true;
  bool soft_sun = true;
  bool fresh = false;  // nothing the frame before left is read
  bool sun_only = false;
  bool no_ssao = false;
  bool check_prev_fit = false;  // in-game: sync with AtLightingDraw's previous Fit verdict (scene_fit::kPrevVerdictAt)
  bool cut = false;             // a camera cut's first frame (kFlagCut)
  uint32_t test_bits = 0;       // tests: the add-on's g_pt_debug

  // Offline test output (16 B/px RGB + lum). When non-zero, uses the TEST_OUT pipeline and ignores scene_color.
  D3D12_GPU_VIRTUAL_ADDRESS test_out = 0;
  bool test_accumulate = false;
};

bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error);
bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height, std::string* error = nullptr);
void Tick();  // collect completed recordings
void Shutdown();
bool ready();

// A view that replaces game draws must own its output and upload slots before suppression.
struct Reservation;
using Ticket = std::shared_ptr<Reservation>;
Ticket Reserve(ID3D12GraphicsCommandList* list);

// Uploads a frame's lamp index tables into a ring buffer: `count` of the last frame's lamps, each one's index now
// (`remap`), and `now_count` of this frame's, each one's index then (`before`). Returns 0 if empty or unready.
D3D12_GPU_VIRTUAL_ADDRESS UploadRemap(const uint32_t* remap, uint32_t count, const uint32_t* before, uint32_t now_count,
                                      const Ticket& ticket = {});

// Records DirectLightPT, DirectLightGuide and DirectLightFinish (with UAV barriers). Assumes State is in COMMON before
// and leaves it in COMMON after. Returns false if unready or inputs do not fit.
bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, std::string* why = nullptr, Ticket ticket = {});

}  // namespace ff7rt::direct_light
