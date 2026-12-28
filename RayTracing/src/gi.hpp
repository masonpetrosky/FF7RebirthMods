// Stage 5's passes (docs/plan.md, stage 5; gi.hlsl): at SampleGI's dispatch, right after the game's, writing its
// EnvironmentIrradianceB through the game's own UAV descriptor, for the patched composite (composite_patch.hpp) to
// take as the diffuse irradiance where its alpha is our marker. No resource of ours is needed for B: the add-on cannot
// tell which resource a descriptor table's slot views, and B is still in SampleGI's UAV state there.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::bake_grid {
struct Inputs;
struct VoteInputs;
}  // namespace ff7rt::bake_grid
namespace ff7rt::mist {
struct Inputs;
}  // namespace ff7rt::mist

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
// Behind the bins, the surfaces whose votes wait for the composite (sky_level.hlsli): as many as the calibration looks
// at in a frame of 7680 x 4320.
constexpr uint32_t kVotesAcross = 480, kVotesDown = 34, kVoteBytes = 32;
// (Behind them in the same buffer lie the bake's grid, the level's shadow map and the mist: bake_grid.h, sun_map.h,
// mist.h.)
constexpr uint64_t kLevelBytes = 56;
constexpr uint32_t kCalibrateEvery = 8;
struct LevelSettings {
  float first_sky[3] = {4100.0f, 4600.0f, 6400.0f};
  float time_constant = 10.0f;
  uint32_t min_votes = 32;
  bool room_bake = false;  // initialize indoors and measure local brightness throughout the session
  // The day comes into a place as far as that is open to it by the bake (bake_light.hlsli). The two shares of the light
  // in the open, at and under which a place is shut off and from which on it is open, and how many times the bake's own
  // level the daylight may be in one shut off (bake_grid::kDayMore). 0: there is no grid of the bake to tell it by, and
  // the view is judged as one (gi.hlsl, OpenToDay), by the two smaller shares here: a room by day counts as open, for
  // nothing would raise its day to the bake's level again.
  float day_shut = 1e-4f, day_open = 1e-3f, day_cap = 0.0f;
  // And how many times it is raised at the most where it is shown, and up to how many times that level
  // (bake_grid::kDayRaise, kDayUpTo).
  float day_raise = 1.0f, day_up_to = 1.0f;
  bool forget = false;    // a load has led to another place: as at the start, nothing is known of its light
  bool arriving = false;  // the view has come from far off a moment ago, by that or by a cut: a sky unlike the known
                          // one is another, where no sun tells
  // How much of its sun the game takes off the characters and props marked for it in this shot, 0 to 1: a ray that
  // meets one finds as much of it as the picture shows there (probes_common.hlsli, SunOnMoving).
  float sun_taken = 0;
  // And how much of it the region round the camera takes off all that lies within (bake_light.hlsli, SunWithin).
  float sun_region = 0;
  // How much of the bounced light that is shown is the artists', 0 to 1, and how much of that they leave on the
  // surfaces marked for it in this shot (fill_light.hlsli).
  float fill = 0, fill_dim = 1;
  // The sky's votes wait for the game's composite, where RecordVotes casts them by the light that is shown there. Else
  // they go by the bake as SampleGI has it, whose colour is not what the picture has (bake_grid.hlsl).
  bool votes_at_composite = false;
  bool mist = false;  // the game's mist is known round the camera (mist.h), for what our mirrors show

  // The day by the bake's grid, which this frame has: as the build is.
  void ByTheGrid();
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
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_d{};  // hair's way out of the head (path_indirect.hlsl; 0: not known)
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;       // the View constant buffer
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
//   RecordSky: the calibration (an eighth of its grid) and the level, and with `grid` the bake's grid behind it
//       (bake_grid.hpp); sets in.sky_level and in.histogram;
//   RecordRays: with `reuse` Trace into our records (sets in.samples and in.samples_pitch; false without them),
//       else our first light into B (Light);
//   RecordReuse after it, with `reuse`;
//   RecordEnd: the sky into the log's readback ring, our buffers back to COMMON.
void RecordSky(ID3D12GraphicsCommandList* list, LightInputs& in, const LevelSettings& settings,
               const bake_grid::Inputs* grid = nullptr, const mist::Inputs* fog = nullptr);
// After it in the frame, with LevelSettings::votes_at_composite: before the game's composite, with what that one has
// bound, for a view of width x height (RecordSky's). The sky takes them in the next frame.
void RecordVotes(ID3D12GraphicsCommandList* list, bake_grid::VoteInputs in, uint32_t width, uint32_t height);
bool RecordRays(ID3D12GraphicsCommandList* list, LightInputs& in, bool reuse);
void RecordEnd(ID3D12GraphicsCommandList* list, const LightInputs& in);
// All of them in order (the tests').
void RecordAtSampleGi(ID3D12GraphicsCommandList* list, LightInputs in, const LevelSettings& settings, bool reuse);

// The sky as RecordAtSampleGi's block left it some blocks ago (its end copies the sky into a readback ring; the oldest
// slot is read, done on the GPU by then): its colour (nits) and updates. False before the ring has gone round once.
// `guidance` receives the local 80th percentile of the game's bounced light (nits), what the view as a whole leaves of
// the sun and the sky at a hit (1 with the bake's grid) and the light of a white surface in the open (nits); `ahead`
// the game's bake along the camera's view (bake_grid.h, kGridAhead).
bool ReadSky(float rgb[3], uint32_t* updates, bool* room = nullptr, float* guidance = nullptr, float* ahead = nullptr);

}  // namespace ff7rt::gi
