// Stage 5's passes (docs/plan.md, stage 5; gi.hlsl): at SampleGI's dispatch, right after the game's, writing its
// EnvironmentIrradianceB through the game's own UAV descriptor, for the patched composite (composite_patch.hpp) to
// take as the diffuse irradiance where its alpha is our marker. No resource of ours is needed for B: the add-on cannot
// tell which resource a descriptor table's slot views, and B is still in SampleGI's UAV state there.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::gi {

// What our pass writes into B.
enum class Mode : uint32_t {
  kOff = 0,     // nothing: the composite (patched or not) as the game's
  kMarker = 1,  // B as SampleGI wrote it, marked: the bake without the composite's AO and steering (step 1's check)
  kLight = 2,   // our first light (step 2a): one bounce of the sun plus the sky
};

bool Initialize(ID3D12Device* device, std::string* error);
void Shutdown();
bool ready();

// Step 1's pass over the pixels SampleGI's dispatch covers (its groups times its thread group size, from 0, 0; our
// groups are 8 x 8 and stop at B's size), `b` the GPU handle of the game's UAV descriptor of B in the bound descriptor
// heap. The caller orders it after the game's dispatch (a UAV barrier) and puts the game's compute state back after
// it. Nothing for another mode.
void Record(ID3D12GraphicsCommandList* list, Mode mode, D3D12_GPU_DESCRIPTOR_HANDLE b, uint32_t width,
            uint32_t height);

// The sky (gi.hlsl, Calibrate and Level; sky_level.hlsli): a uniform radiance over the upper hemisphere, its colour
// fitted to the bake. The histograms' bins (per channel; three of them), the sky buffer's bytes (float3 its colour in
// nits, uint its updates), and the Level pass's settings: the colour before any votes (Kalm's bake on surfaces open to
// the sky), an update's share in log2, the votes an update needs (gathered over frames).
constexpr uint32_t kLevelBins = 256;
constexpr uint64_t kLevelBytes = 16;
struct LevelSettings {
  float first_sky[3] = {4100.0f, 4600.0f, 6400.0f};
  float blend = 0.05f;
  uint32_t min_votes = 32;
};

// Our persistent buffers (made by Initialize, in the COMMON state between our blocks): the sky's votes, the sky.
ID3D12Resource* HistogramBuffer();
ID3D12Resource* LevelBuffer();

// Our first light's inputs (gi.hlsl, Light: its Constants and bindings).
struct LightInputs {
  // The game's descriptors in the bound heap: the scene depth, G-buffers A and B, and B's UAV (the game form).
  D3D12_GPU_DESCRIPTOR_HANDLE depth{}, gbuffer_a{}, gbuffer_b{}, b{};
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;  // the View constant buffer
  // Ours, in a shader-readable state: the scene and what its rays read, the sky.
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0, albedo_records = 0, albedo_tiles = 0,
                            section_albedo = 0, soup = 0, sky_level = 0;
  D3D12_GPU_VIRTUAL_ADDRESS histogram = 0;  // Calibrate's votes (a UAV)
  uint32_t alpha_limits[3] = {};  // alpha.hlsli's: mesh records, UV soup slots, mask slots
  uint32_t albedo_tile_count = 0, section_slots = 0;
  uint32_t environment_instances = 0;  // the TLAS's first character or prop instance
  uint32_t soup_triangles = 0;
  float normal_bias = 2.0f, normal_scale = 0.002f;  // cm, and per cm from the camera: the AO's
  uint32_t rays = 1, frame = 0;                     // rays a pixel; the frame (the sequence's start)
  float pre_exposure = 1.0f;                        // View_PreExposure
  float sun_color[3] = {};                          // the sun's DeferredLightUniforms Color, lux
  float to_sun[3] = {0, 0, 1};                      // its Direction, toward the sun
  bool sky_on = true;                               // the sky lights (false: black, for tests)
  float max_distance = 100000.0f;                   // cm: 1 km
  uint32_t width = 0, height = 0;                   // the view rect's size: the dispatch
  uint32_t out_pitch = 0;                           // the tests' form: pixels per row in Out
};
constexpr uint32_t kLightConstants = 20;
void PackLightConstants(const LightInputs& in, uint32_t constants[kLightConstants]);

// Light's root signature (all its forms and Calibrate) and its parameters: the four tables (t0, t1, t2, u0), the root
// SRVs t3-t11, the View b1, the constants b0 space99, the tests' form's Out u1 and Calibrate's histogram u2.
enum LightParam : UINT {
  kParamDepth = 0, kParamGBufferA, kParamGBufferB, kParamB, kParamTlas, kParamRecords, kParamUvSoup, kParamMasks,
  kParamAlbedoRecords, kParamAlbedoTiles, kParamSectionAlbedo, kParamSoup, kParamSkyLevel, kParamView, kParamConstants,
  kParamOut, kParamHistogram,
};
ID3D12RootSignature* LightRoot();

// The bindings of Light's root signature for `in` (the tests' form binds its Out after), without a pipeline or dispatch.
void BindLight(ID3D12GraphicsCommandList* list, const LightInputs& in);

// The passes one at a time (the tests'), their buffers in the states they need: Calibrate's votes (`in.b` the bake,
// `in.histogram` a UAV), Level (the histogram and the level UAVs), our first light into B.
void RecordCalibrate(ID3D12GraphicsCommandList* list, const LightInputs& in);
void RecordLevel(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS histogram, D3D12_GPU_VIRTUAL_ADDRESS level,
                 const LevelSettings& settings);
void RecordLight(ID3D12GraphicsCommandList* list, const LightInputs& in);

// What the add-on records at SampleGI's dispatch, right after the game's (`in` with the game's descriptors, the scene;
// our buffers taken from Initialize's): Calibrate, Level, then our first light into B, with our buffers' barriers,
// from COMMON and back to it.
void RecordAtSampleGi(ID3D12GraphicsCommandList* list, LightInputs in, const LevelSettings& settings);

// The sky as RecordAtSampleGi's block left it some blocks ago (its end copies the sky into a readback ring; the oldest
// slot is read, done on the GPU by then): its colour (nits) and updates. False before the ring has gone round once.
bool ReadSky(float rgb[3], uint32_t* updates);

}  // namespace ff7rt::gi
