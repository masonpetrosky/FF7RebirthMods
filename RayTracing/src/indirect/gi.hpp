// Stage 5's passes (docs/plan.md, stage 5; gi.hlsl): at SampleGI's dispatch, right after the game's, writing its
// EnvironmentIrradianceB through the game's own UAV descriptor, for the patched composite (composite_patch.hpp) to
// take as the diffuse irradiance where its alpha is our marker. No resource of ours is needed for B: the add-on cannot
// tell which resource a descriptor table's slot views, and B is still in SampleGI's UAV state there.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "atmosphere/sky.hpp"

namespace ff7rt::mist {
struct Inputs;
}  // namespace ff7rt::mist

namespace ff7rt::gi {

// What our pass writes into B.
enum class Mode : uint32_t {
  kOff = 0,     // nothing: the composite (patched or not) as the game's
  kMarker = 1,  // B as SampleGI wrote it, marked (offline test check)
  kProbes = 3,  // DDGI probes
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// Step 1's pass over the pixels SampleGI's dispatch covers (its groups times its thread group size, from 0, 0; our
// groups are 8 x 8 and stop at B's size), `b` the GPU handle of the game's UAV descriptor of B in the bound descriptor
// heap. The caller orders it after the game's dispatch (a UAV barrier) and puts the game's compute state back after
// it. Nothing for another mode.
void Record(ID3D12GraphicsCommandList* list, Mode mode, D3D12_GPU_DESCRIPTOR_HANDLE b, uint32_t width, uint32_t height);

// The words our passes share (gi.hlsl, Level; sky_level.hlsli): the sky and how its light lies
// (nits; sky.hpp). Behind it in the same buffer lie the level's shadow map and the mist (sun_map.h, mist.h).
constexpr uint64_t kLevelBytes = 56;
struct LevelSettings {
  float sky[3] = {4100.0f, 4600.0f, 6400.0f};
  SkySpread spread;
  bool mist = false;  // the game's mist is known round the camera (mist.h), for what our mirrors show
};

// Our persistent buffer (made by Initialize, in the COMMON state between our blocks).
ID3D12Resource* LevelBuffer();

// What our passes' rays need (light_constants.hlsli and the bindings beside it).
struct LightInputs {
  // The game's descriptors in the bound heap: the scene depth, G-buffers A and B, and B's UAV (the game form); the
  // game's motion vectors (GBufferVelocityTexture, stage 6's reflections at the composite: the SSR draw's; the probes'
  // root signature's t13 table, none in Light's).
  D3D12_GPU_DESCRIPTOR_HANDLE depth{}, gbuffer_a{}, gbuffer_b{}, b{}, velocity{};
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_d{};  // hair's way out of the head (path_indirect.hlsl; 0: not known)
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;       // the View constant buffer
  // Ours, in a shader-readable state: the scene and what its rays read, the sky.
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0, albedo_records = 0, albedo_tiles = 0,
                            section_albedo = 0, soup = 0, sky_level = 0;
  uint32_t alpha_limits[3] = {};  // alpha.hlsli's: mesh records, UV soup slots, mask slots
  uint32_t albedo_tile_count = 0, section_slots = 0;
  uint32_t environment_instances = 0;       // the TLAS's first character or prop instance
  D3D12_GPU_VIRTUAL_ADDRESS instances = 0;  // its instances' descriptions (Manager::SceneView)
  D3D12_GPU_VIRTUAL_ADDRESS places = 0;     // the game's props (the same)
  uint32_t soup_triangles = 0;
  float normal_bias = 2.0f, normal_scale = 0.002f;  // cm and per cm from the camera, independent of AO
  uint32_t rays = 1, frame = 0;                     // rays a pixel; the frame (the sequence's start)
  float pre_exposure = 1.0f;                        // View_PreExposure
  float sun_color[3] = {};                          // the sun's DeferredLightUniforms Color, lux
  float to_sun[3] = {0, 0, 1};                      // its Direction, toward the sun
  bool sky_on = true;                               // the sky lights (false: black, for tests)
  float max_distance = 100000.0f;                   // cm: 1 km
  uint32_t width = 0, height = 0;                   // the view rect's size: the dispatch
  uint32_t out_pitch = 0;                           // the tests' form: pixels per row in Out
  uint32_t samples_pitch = 0;                       // a word that each pass has its own use for
  // Whether our scene fits the view (scene_fit.hpp's buffer, a UAV): where its first word is not 0, the probes
  // neither trace, blend nor light (the game's light stays). They need it.
  D3D12_GPU_VIRTUAL_ADDRESS fit = 0;
};
constexpr uint32_t kLightConstants = 21;
void PackLightConstants(const LightInputs& in, uint32_t constants[kLightConstants]);

// The words written (the level a UAV).
void RecordLevel(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS level, const LevelSettings& settings);

// What the add-on records at SampleGI's dispatch, right after the game's, before our other passes: the words, and the
// mist round the camera with them; sets in.sky_level. RecordEnd after those passes: our buffer back to COMMON.
void RecordSky(ID3D12GraphicsCommandList* list, LightInputs& in, const LevelSettings& settings,
               const mist::Inputs* fog = nullptr);
void RecordEnd(ID3D12GraphicsCommandList* list);

}  // namespace ff7rt::gi
