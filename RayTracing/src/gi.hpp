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
  kMarker = 1,  // B as SampleGI wrote it, marked (offline test check)
  kLight = 2,   // one bounce of the sun plus the sky (offline test check)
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

// The sky (gi.hlsl, Calibrate and Level; sky_level.hlsli): a uniform radiance over the upper hemisphere, its colour
// fitted to the bake. The histograms' bins (per channel; three of them), the sky buffer's bytes (float3 its colour in
// nits, uint its updates, float the seconds since the last update; padded), and the Level pass's settings: the colour
// before any votes (Kalm's bake on surfaces open to the sky), the time constant of its blend (an update moves it
// 1 - exp(-t / this) of the way in log2, t the seconds since the last), the votes an update needs (gathered over runs).
// The calibration runs every frame on every kCalibrateEvery-th row of its grid (sky_level.hlsli's), the next row each
// frame (LightInputs.frame): no frame pays for all of it, and the sky changes over seconds.
constexpr uint32_t kLevelBins = 256;
// The second histogram measures the current room, including after an open-sky fit.
// Its high bit is a temporary marker. Never save a room estimate as LastSky.
constexpr uint32_t kRoomLevel = 0x80000000u;
constexpr uint32_t kHistogramWords = 7 * kLevelBins;
constexpr uint64_t kLevelBytes = 32;
constexpr uint32_t kCalibrateEvery = 8;
struct LevelSettings {
  float first_sky[3] = {4100.0f, 4600.0f, 6400.0f};
  float time_constant = 10.0f;
  uint32_t min_votes = 32;
  bool room_bake = false;  // initialize indoors and measure local brightness throughout the session
};

// Our persistent buffers (made by Initialize, in the COMMON state between our blocks): the sky's votes, the sky.
ID3D12Resource* HistogramBuffer();
ID3D12Resource* LevelBuffer();

// A sky carried over from an earlier run of the game (the ini's LastSky; docs/plan.md, "Build 3 of the probes"): the
// next RecordSky writes it into the sky's buffer, its colour (nits) with an update count of 1, before the calibration,
// so the probes light from the first block (probes.hlsl, ProbesWork) and the votes move it from there at the capped
// share an update (gi.hlsl, Level).
void SeedSky(const float rgb[3]);

// Our first light's inputs (gi.hlsl, Light: its Constants and bindings).
struct LightInputs {
  // The game's descriptors in the bound heap: the scene depth, G-buffers A and B, and B's UAV (the game form); the
  // game's motion vectors (GBufferVelocityTexture, stage 6's reflections at the composite: the SSR draw's; the probes'
  // root signature's t13 table, none in Light's).
  D3D12_GPU_DESCRIPTOR_HANDLE depth{}, gbuffer_a{}, gbuffer_b{}, b{}, velocity{};
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;  // the View constant buffer
  // Ours, in a shader-readable state: the scene and what its rays read, the sky.
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0, albedo_records = 0, albedo_tiles = 0,
                            section_albedo = 0, soup = 0, sky_level = 0;
  D3D12_GPU_VIRTUAL_ADDRESS histogram = 0;  // Calibrate's votes (a UAV)
  uint32_t alpha_limits[3] = {};            // alpha.hlsli's: mesh records, UV soup slots, mask slots
  uint32_t albedo_tile_count = 0, section_slots = 0;
  uint32_t environment_instances = 0;  // the TLAS's first character or prop instance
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
  // Build 2's reuse (gi.hlsl, Trace and Reuse): the records' buffer (RecordRays sets ours; the tests bind their own)
  // and its records per row.
  D3D12_GPU_VIRTUAL_ADDRESS samples = 0;
  ID3D12Resource* samples_resource = nullptr;  // ours, when RecordRays set it: RecordEnd puts it back to COMMON
  uint32_t samples_pitch = 0;
  float dt = 1.0f / 60;  // s since the last block: the sky's blend
  // Whether our scene fits the view (scene_fit.hpp's buffer, a UAV): where its first word is not 0, the calibration
  // votes nothing and the probes neither trace, blend nor light (the game's light stays). Calibrate and the probes
  // need it.
  D3D12_GPU_VIRTUAL_ADDRESS fit = 0;
};
constexpr uint32_t kLightConstants = 21;
constexpr uint32_t kSampleBytes = 32;  // gi.hlsl's Record
void PackLightConstants(const LightInputs& in, uint32_t constants[kLightConstants]);

// Light's root signature (all its forms, Calibrate, Trace and Reuse) and its parameters: the four tables (t0, t1, t2,
// u0), the root SRVs t3-t11, the View b1, the constants b0 space99, the tests' form's Out u1, Calibrate's histogram u2,
// the reuse's records u3 (written by Trace, read by Reuse: a read-only view of them read no faster on Kalm) and
// Calibrate's verdict on the scene's fit u4.
enum LightParam : UINT {
  kParamDepth = 0,
  kParamGBufferA,
  kParamGBufferB,
  kParamB,
  kParamTlas,
  kParamRecords,
  kParamUvSoup,
  kParamMasks,
  kParamAlbedoRecords,
  kParamAlbedoTiles,
  kParamSectionAlbedo,
  kParamSoup,
  kParamSkyLevel,
  kParamView,
  kParamConstants,
  kParamOut,
  kParamHistogram,
  kParamSamples,
  kParamFit,
};
ID3D12RootSignature* LightRoot();

// The bindings of Light's root signature for `in` (the tests' form binds its Out after), without a pipeline or
// dispatch.
void BindLight(ID3D12GraphicsCommandList* list, const LightInputs& in);

// The passes one at a time (the tests'), their buffers in the states they need: Calibrate's votes (`in.b` the bake,
// `in.histogram` a UAV), Level (the histogram and the level UAVs), our first light into B (without the reuse); Trace
// into `in.samples` and Reuse from it into B (with it; a UAV barrier between them is the caller's).
void RecordCalibrate(ID3D12GraphicsCommandList* list, const LightInputs& in);
void RecordLevel(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS histogram, D3D12_GPU_VIRTUAL_ADDRESS level,
                 const LevelSettings& settings, float dt, float sun_lux = 0);
void RecordLight(ID3D12GraphicsCommandList* list, const LightInputs& in);
void RecordTrace(ID3D12GraphicsCommandList* list, const LightInputs& in);
void RecordReuse(ID3D12GraphicsCommandList* list, const LightInputs& in);

// Our records' buffer for `bytes` (made on first use, larger when a view needs more; the smaller kept until Shutdown,
// as a list in flight may use it), in the COMMON state between our blocks; nullptr if it could not be made.
ID3D12Resource* SamplesBuffer(uint64_t bytes);

// What the add-on records at SampleGI's dispatch, right after the game's (`in` with the game's descriptors, the scene;
// our buffers taken from Initialize's and SamplesBuffer), in parts the add-on times one by one, our buffers from
// COMMON and back to it:
//   RecordSky: the calibration (an eighth of its grid) and the level; sets in.sky_level and in.histogram;
//   RecordRays: with `reuse` Trace into our records (sets in.samples and in.samples_pitch; false without them),
//       else our first light into B (Light);
//   RecordReuse after it, with `reuse`;
//   RecordEnd: the sky into the log's readback ring, our buffers back to COMMON.
void RecordSky(ID3D12GraphicsCommandList* list, LightInputs& in, const LevelSettings& settings);
bool RecordRays(ID3D12GraphicsCommandList* list, LightInputs& in, bool reuse);
void RecordEnd(ID3D12GraphicsCommandList* list, const LightInputs& in);
// All of them in order (the tests').
void RecordAtSampleGi(ID3D12GraphicsCommandList* list, LightInputs in, const LevelSettings& settings, bool reuse);

// The sky as RecordAtSampleGi's block left it some blocks ago (its end copies the sky into a readback ring; the oldest
// slot is read, done on the GPU by then): its colour (nits) and updates. False before the ring has gone round once.
// When available guidance receives the local 80th percentile of indirect light in
// nits, the indirect sun multiplier, and the escape sky multiplier.
bool ReadSky(float rgb[3], uint32_t* updates, bool* room = nullptr, float* guidance = nullptr);

}  // namespace ff7rt::gi
