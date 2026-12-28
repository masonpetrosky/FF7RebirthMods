// Stage 5's light (docs/plan.md, stage 5, "Step 2, revised after session 37"): dynamic irradiance probes (DDGI), the
// passes of probes.hlsl and their buffers. Three cascades of 32 x 32 x 16 probes round the camera, 1, 4 and 16 m apart;
// a frame updates some of each cascade's probes (Trace: their rays; Blend: their irradiance, distance moments and
// state), then each pixel takes its light from the probes round it (Sample: into the game's B, where
// composite_patch's kProbes takes it for the game's probe light, or the tests' Out).
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "gi.hpp"
#include "glow.hpp"
#include "glow_shared.h"
#include "hair_light.hpp"
#include "lamps.hpp"
#include "probes_shared.h"

namespace ff7rt::probes {

constexpr int kDims[3] = {32, 32, 16};  // probes across, across, up (probes.hlsl's kDims, the same)
constexpr uint32_t kProbesPerCascade = static_cast<uint32_t>(kDims[0] * kDims[1] * kDims[2]);
constexpr uint32_t kProbes = kCascades * kProbesPerCascade;
constexpr float kSpacing[kCascades] = {100.0f, 400.0f, 1600.0f};  // cm
// Probes build 9 (docs/plan.md, the market's covered places): each cascade's lattice stands kZShift cells higher than
// centred on the camera's cell, so it reaches that much further up and less far down (what a camera sees is mostly at
// or above it: the market's upper floors 10-20 m up were in the 4 m cascade's fade to the 16 m one, whose probes
// cannot hold a room). The 4 m cascade's full share ends 18 m up and 10 m down (centred, 14 m both ways; two cells
// would leave 6 m below, too little for a view from above). The 1 m and 16 m cascades stay centred.
constexpr int kZShift[kCascades] = {0, 1, 0};
static_assert(kCascades == 3, "ao.hlsl's RadiusAt takes three cascades");

// For the AO's radius while the probes light the picture (ao.hlsl, RadiusAt; the probes' build 5): the cascades'
// spacings (cm), their reach, kDims / 2 - 2 cells each way from the camera, and each one's kZShift (cells added to its
// reach up, taken from its reach down), as probes.hlsl's ProbesIrradiance measures it.
inline void CascadesForAo(float spacings[kCascades], float reach[3], float z_shift[kCascades]) {
  for (uint32_t c = 0; c < kCascades; ++c) {
    spacings[c] = kSpacing[c];
    z_shift[c] = static_cast<float>(kZShift[c]);
  }
  for (int a = 0; a < 3; ++a) reach[a] = static_cast<float>(kDims[a] / 2 - 2);
}
constexpr uint32_t kRayBytes = 16;
// Existing offsets kBounceKeysAt..kBounceClockAt stay at [0 .. slots*44+16); kBounceEmissiveAt (+slots*8 = +8 MB)
// sits right after for screen-to-world emissive GI & reflection injection, then the health block (kHealthBytes).
constexpr uint64_t kHealthBytes = 128;
constexpr uint64_t kBounceBytes =
    uint64_t{kBounceSlots} * (4 + 4 + 16 + 8 + 8 + 4) + 16 + uint64_t{kBounceSlots} * 8 + kHealthBytes;
// And the probes that the people in the picture ask (probes_common.hlsli): how many they were, the marks, the list.
constexpr uint64_t kAskedAt = uint64_t{kProbes} * kStateBytes + kBounceBytes;
constexpr uint64_t kAskedBytes = 16 + kProbes / 8 + uint64_t{kAskedMost} * 4;
// And the light on what moves (moving_cells.hlsli): the frame's count, then the slots' keys, clocks, points and light,
// and the frame's list.
constexpr uint64_t kMovingAt = kAskedAt + kAskedBytes;
static_assert(kMovingAt % 16 == 0);
// And what the cells between the probes keep of them (room_cells.hlsli).
constexpr uint64_t kRoomsAt = kMovingAt + kMovingBytes;
static_assert(kRoomsAt % 16 == 0);

// The defaults are tests/probes_test.cpp's on Kalm (docs/plan.md, stage 5, "The probes offline"): 64 rays pass every
// check at 0.81 ms (128: 1.31 ms, the same light, less noise that nothing needed); the lift mostly along the normal
// (less of it toward the camera: a still surface's light moves less as the camera does), the darkest tiles' light
// within 1% of the best lift's.
struct Settings {
  uint32_t rays = 64;                       // a probe's rays an update (at most kMaxRays)
  uint32_t periods[kCascades] = {4, 8, 8};  // a cascade's probe updates every period-th frame (a power of 2; 1: all)
  float hysteresis = 0.97f;  // a texel's share of its previous value (with adaptive_hysteresis: the least)
  // Probes build 7: each texel's share from its own updates' spread, slower where they scatter (probes.hlsl,
  // kAdaptive).
  bool adaptive_hysteresis = true;
  float max_distance = 100000.0f;  // cm: a probe ray's end
  // A point's lift off its surface before its probes' visibility is tested (DDGI's surface bias), in its cascade's
  // spacings: along its normal, and toward the camera (or the ray's start, at a probe ray's hit).
  float normal_lift = 0.09f, view_lift = 0.045f;
  float bounced_level = 1.0f;  // the player's: what the bounced light is multiplied by where it is shown (0 to 7.9)
  float sun_within =
      1.0f;  // how much of the sun the region round the camera has (gi.hpp, sun_region): to see it change
  float hair_lets = kHairLets;  // the share of a body's rays one card of hair lets past (kHairLetsShift)
  uint32_t day_part = 0;        // a test's picture of our light by where it began (probes_common.hlsli, DayPart)
  uint32_t capture_tests = 0;   // tests: capture_tests.hlsli's bits
  bool one_bounce = false;      // the probes' own light left out at their hits (a test)
  bool level_map = false;       // the sky's buffer has the level's shadow map for this sun (sun_map.hpp)
  // The pixels' sampling (probes.hlsl, CascadeIrradiance; the tests' key in game): 0 the probes behind a point's flat
  // surface only where those in front cannot light it (session 40's wedges along the deck's seams), 1 DDGI's every
  // probe round it, 2 the share of the weight behind the surface shown as a grey; 3 (the tests' alone, not the key's)
  // the share of the trilinear weight on probes switched off (in geometry) as a grey.
  uint32_t sample_mode = 0;
  // Probes build 8 (docs/plan.md, the deck's teeth): a probe nearer a front face than too_near cm is off, as one in
  // geometry (on a surface, or in a gap it could not leave: under the ship's solar panels); a probe counts as behind a
  // point's flat surface past behind_margin spacings (the pixels' sampling: build 4's 0.1 took in probes 7-10 cm under
  // the panels and the deck).
  float too_near = 5.0f;
  float behind_margin = 0.02f;
};

// The buffers for `max_updated` probes a frame of up to `max_rays` rays (the rays' buffer), the pipelines.
bool Initialize(ID3D12Device* device, uint32_t max_updated, uint32_t max_rays, std::string* error);
void Shutdown();
// Where the rays read the lamps' ring (UploadLamps). Build 46: in video memory the CPU writes, a GPU upload heap
// (Resizable BAR), where the device has one. Build 65: else each slot copied into a ring in video memory by the trace
// that first gives it (RecordTrace). Build 45 read them in system memory, where a crowd of lamps cost 3 ms more
// (session 80). SetLampsMemory, before Initialize: kAuto (the default) lets the device decide; kCopied (the tests',
// the ini's LampsMemory=1) copies even with a GPU upload heap, kSystem (=2) reads system memory, for their cost.
enum class LampsMemory { kAuto, kGpuUploadHeap, kCopied, kSystem };
LampsMemory LampsWhere();  // after Initialize: kGpuUploadHeap, kCopied or kSystem
void SetLampsMemory(LampsMemory asked);
bool ready();

// The probes `settings` updates a frame (every cascade).
uint32_t UpdatedCount(const Settings& settings);

// Each cascade's lattice round the camera's world point (cm): its first cell (cells of its spacing), the camera in the
// middle.
void Place(const float camera[3], int origins[kCascades][3]);

// Our buffers between blocks are in COMMON: Begin puts them in UNORDERED_ACCESS (the lamps' copies, build 65, in
// NON_PIXEL_SHADER_RESOURCE), End back.
void RecordBegin(ID3D12GraphicsCommandList* list);
void RecordEnd(ID3D12GraphicsCommandList* list);

// A frame's update of the probes round `camera` (world, cm; `frame` picks each cascade's probes and the rays' turn):
// Trace, then Blend, with `in`'s scene, View, sun, sky, verdict on the scene's fit (in.fit, needed: without it nothing
// is recorded) and constants (gi::LightInputs; its pixel bindings unused, a descriptor heap bound if they are set). In
// two parts for the add-on's timing: RecordTrace (this frame's constants and the rays), RecordBlend (the last
// RecordTrace's probes). On the GPU they do nothing where the verdict says our scene does not fit the view, or before
// the sky's first update (probes.hlsl, ProbesWork).
// `lamps` the game's lamps at their hits (UploadLamps's address, `lamp_count` of them; 0: none), and in its slot
// `glow_count` glow lights (stage 7 item 6: UploadLamps's `glow`; the path-traced passes and the bounce cache's update
// light by them, glow_lights.hlsli).
void RecordTrace(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3], uint32_t frame,
                 const Settings& settings, D3D12_GPU_VIRTUAL_ADDRESS lamps = 0, uint32_t lamp_count = 0,
                 uint32_t glow_count = 0);
void RecordBlend(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, void (*before_rooms)(void*) = nullptr,
                 void* context = nullptr);
void RecordUpdate(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3], uint32_t frame,
                  const Settings& settings, D3D12_GPU_VIRTUAL_ADDRESS lamps = 0, uint32_t lamp_count = 0,
                  uint32_t glow_count = 0);
// A cut's first frame: the update at once of every probe that is new to its cell or stands where NewShot said the light
// is another, an eighth of each cascade after another (settings.periods taken as 8). All of them cost about twelve
// times a settled frame's, the lamps of a room about four.
void RecordUpdateAtOnce(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const float camera[3],
                        uint32_t frame, Settings settings, D3D12_GPU_VIRTUAL_ADDRESS lamps = 0, uint32_t lamp_count = 0,
                        uint32_t glow_count = 0);

// After either, in every frame and with the pixels' bindings in `in`: where all the probes just began again
// (RecordUpdateAtOnce, LightChanged, the start), those that the people in the picture take their light from, and those
// that tell a room's surfaces by what the day is raised there, have kAskedAtOnce updates of kMaxRays rays more, and one
// in each of the kAskedFrames frames after (probes.hlsl, Asked). Nothing otherwise. A probe's 64 rays alone left a leg
// half or twice as bright as it should be, and another in every eighth frame. The people's cost about 0.15 ms each in a
// room, 0.3 out of doors, a room's as much again.
constexpr uint32_t kAskedAtOnce = 4, kAskedFrames = 15;
void RecordUpdateAsked(ID3D12GraphicsCommandList* list, const gi::LightInputs& in);

// The bounce cache in the RR form's rays (RecordPixelLight, the reflections' RR passes), on or off from the next
// RecordTrace; with `now` also in the last one's constants (the tests switch it between runs, the GPU idle; never in
// game, where frames in flight read them). `age_by_frame` (tests): its cells age by the game's frame count, through
// frames our scene does not fit too (build 61's rule, which emptied it in the pause menu; build 62 ages them by the
// frames it fits).
void SetBounceCache(bool on, bool now = false, bool age_by_frame = false);
// Tests: the build before's ways, a bit each (bounce_flags bits 2-8): 1 a ray's hit with no cell's light takes the
// cascades' in place of being lit and traced on (probes_common.hlsli, GatherRaySharcFast and GatherRayAt); 2 a cell
// unasked for 64 frames freed in place of kept (probes.hlsl, BounceList); 4 the update's misses alone the cascades';
// 8 and 16 the update's hop without the glow lights and without the lamps; 64 a cell's point the first ray's for its
// life, never moved by the rays that ask for it (bounce_cache.hlsli, BounceLight); 1024 every hit on something that
// moves lit by rays of its own (moving_cells.hlsli).
void SetBounceTest(uint32_t bits);
// The environment's rays a pixel in RecordPathIndirect, 1 to 8 (tests: the capture toggle path_rays, probes_test's
// --path-rays); 0, as at the start, by the quality (one at low and medium, four at high, eight at ultra).
void SetPathRays(uint32_t rays);
// Whether two pixels of one surface of the scenery, two apart, share a ray in RecordPathIndirect, where that is ray
// tracing's Performance (path_indirect.hlsl, PAIRS): 1, as at the start, they do (not in the first two frames after a
// camera cut); 0 each has its own; 2, for a film, they do on the picture's even squares alone.
void SetSceneryPairs(uint32_t pairs);
bool BounceCacheOn();
// Its frame, after RecordTrace and before the RR form's rays: its cells nobody asked for lately freed, the others' last
// update taken, a ray from each into its next light (`in.frame` the frame: the same as the rays'). Nothing while it is
// off, and nothing on the GPU where our scene does not fit the view (its clock, the frames it fits, stands still: no
// cell ages, is freed or updated). Cleared first after Initialize, or when `fresh`.
void RecordBounceCache(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, bool fresh = false);
// Phase 2: splat pure base-pass emissive from pre-lamp SceneColor UAV (bound at in.b) into SHaRC kBounceEmissiveAt.
void RecordBounceEmissive(ID3D12GraphicsCommandList* list, const gi::LightInputs& in);
// Tests: where in StateBuffer() its live cells' count is (after the last RecordBounceCache).
uint64_t BounceCountOffset();
// The bounce cache's health in a frame (probes_common.hlsli, kHealthAt; 2026-12-11, a hall run whose environment
// whitened): what fed the environment's light, counted by the passes that make it, copied back at the next
// RecordBounceCache. `frames` the frames it covers (1, or more where the cache's passes did not run between).
struct Health {
  uint32_t frame = 0, frames = 0;
  uint32_t cells = 0, cells_jumped = 0;  // the cells updated; of them, their light past 8x its last + 1
  float cell_most = 0, direct_most = 0, bounced_most = 0;   // the brightest cell, update's own light, its ray's
  uint32_t unfinite = 0;                                    // the update's estimates not finite (dropped)
  uint32_t visited = 0, injected = 0, injected_capped = 0;  // the emissive injection's pixels: read, taken, past 80
  // Of the environment's pixels some in every frame, those with a bake: of them, where ours is past 16x it + 1.
  uint32_t pixels = 0, pixels_bright = 0;
  float pixel_most = 0;                                   // the brightest ours
  uint32_t glow_bright = 0;                               // those where the glow pass added past 8x the bake + 1
  uint32_t pixels_ours = 0;                               // those whose bake was our own output (its alpha ours)
  float bake_most = 0, glow_most = 0, emission_most = 0;  // the brightest bake, glow added, emission read
  float pre_exposure = 0;
  double pixel_sum = 0, bake_sum = 0, glow_sum = 0;  // of those pixels, each at most 4096: ours, the bake, the glow
  float lamps_most = 0, glows_most = 0;              // of the update's own light, its lamps' term and its glow lights'
};
// The oldest frame's health not read before that the GPU has finished (a frame or more late; frames older than the
// ring are skipped): call until false for each in turn.
bool ReadHealth(Health* out);

// Each pixel's light from the probes (the last update's placing): into B through `in.b` (the game form), or, with
// `out` (the tests' form, kProbeSampleAccumulate), added into it at in.out_pitch pixels a row.
void RecordSample(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS out = 0);

// Tests only (tests/probes_test.cpp --gather; docs/plan.md, stage 5, "Screen probes", step 1): the light gathered at
// every `step`-th pixel of the view rect each way, in.rays rays a pixel, the probes for every later bounce
// (probes.hlsl, Gather), added into `out` at in.out_pitch of those pixels a row; `gather` the tests' pipeline of
// kProbeGather on RootSignature() (the add-on never makes it). The RR form of our ambient light ("Every effect as
// NVIDIA intends", docs/plan.md, stage 6; probes.hlsl, PixelLight): each pixel's own `rays` rays (white noise a pixel,
// `in.frame` and ray; `hits` traced hits, 1 or 2, the cascades past them) into B with our marker, or float4(E / pi, 1)
// added into `out` (the tests'). Where the camera sees a character or prop (session 54: their dots): `character_rays`
// rays (0: `rays`, at most 15), their first ray's reach `character_reach` (0: all the way; 1-7: 25 cm x 2^(code - 1)),
// the far field past it from the cascades. After RecordBlend, as RecordSample. `details` bit 0: the detail pixels (thin
// geometry, bevels, edges: probes.hlsl, DetailPixel) take the characters' rays and reach too; bit 1 (tests): the output
// shows which pixels instead of the light; bits 2-5: the detail pixels' rays; bit 6 (tests): the character and detail
// pixels' rays each its own white noise, as before build 40 (since: a pixel's rays spread over the hemisphere,
// surface_rays.hlsli RayDirectionStratified); bits 8-15: their normal threshold, the cosine x 255 (0: 0.8); bits 16-21
// (tests): the terms left out (probes.hlsl, PixelLight); bits 22-25: the character pixels' far field averaged over 4 x
// that many lookups of the cascades, their rays adding only their difference from it (build 41; probes.hlsl,
// PixelLightExtra; 0: their rays alone, as before). `before_extra(context)`, if given, is called between the two
// dispatches of the split form (the characters' and detail pixels' own pass, PixelLightExtra, after it): the add-on
// times them apart.
// `characters_only` (build 54): the characters alone (skinned draws) take the characters' rays and reach, a prop's
// pixels the environment's. `details` bit 7 (tests): a hair pixel (G-buffer B's shading model) where our scene's camera
// ray finds no character taken as a character's. `diag_pass` (tests): bits 16-21 in both passes (0), the environment's
// alone (1) or the characters' alone (2).
bool RecordPixelLight(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, uint32_t rays, uint32_t hits,
                      D3D12_GPU_VIRTUAL_ADDRESS out = 0, uint32_t character_rays = 0, uint32_t character_reach = 0,
                      uint32_t details = 0, void (*before_extra)(void*) = nullptr, void* context = nullptr,
                      uint32_t extra_hits = 0, bool characters_only = false, uint32_t diag_pass = 0,
                      bool cache_characters = false, D3D12_GPU_VIRTUAL_ADDRESS reflection_buffer = 0,
                      uint32_t since_cut = 255);
// RT uses the same sampling kernel when both GI and reflections are selected.
// Mode sets glossy samples independently of the diffuse budget in quality.
// Packed in rays_and_frame bits 6 and 7, see path_indirect.hlsl.
enum class IndirectMode : uint32_t { kPath = 0, kRt = 1, kRtGlossyQuality = 3 };

// Stage 7 item 4: unified 1-path-per-pixel indirect (BRDF-sampled diffuse + specular) writing diffuse to B (u0) and
// specular + hit distance to `reflect_buffer` (u1, reflections::Buffer()) in place of PixelLight + ReflectRr.
// `since_cut`: the frames since the game's last camera cut (0: this is a cut's first frame; 255: long ago), for the
// subsurface pixels' rays (SubsurfaceRaysShift). `quality` also sets the environment's rays a pixel (SetPathRays).
// False where nothing was recorded (not ready, no fit, no buffer).
bool RecordPathIndirect(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, uint32_t hits,
                        D3D12_GPU_VIRTUAL_ADDRESS reflect_buffer, bool contact, bool emissive, uint32_t emissive_k,
                        bool sky_to_composite = true, uint32_t quality = 2, uint32_t test_bits = 0,
                        uint32_t since_cut = 255, IndirectMode mode = IndirectMode::kPath,
                        void (*before_extra)(void*) = nullptr, void* context = nullptr);
// R4: where in ListBuffer() a RecordPathIndirect leaves its glow samples' counts (glow_shared.h; glow::RecordSeen).
uint64_t GlowSeenAt();
// Tests: the lamps' slot `lamps` (UploadLamps's; its copy where they are copied, made in `list`, a probes block) for
// the passes after, in place of the last RecordTrace's (the same counts: its constants stay).
void UseLamps(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS lamps);
// How many times the others' rays a subsurface pixel (skin, eyes) takes, as a power of two. The game's subsurface pass
// blurs these pixels' light before Ray Reconstruction sees it, so their noise reaches it as soft blotches that it
// cannot tell from the picture and only its history averages away (docs/recon.md, "The subsurface pass and Ray
// Reconstruction"): twice the rays from quality 1 on, and four times that in a camera cut's first frame and twice in
// its second, when there is no history yet. (The bounced light's take twice at most, and every character's pixel twice
// as many again in both those frames: PathIndirectChar.) `test_bits` (the add-on's pt_debug): 512 none of it, 1024
// nothing more after a cut.
uint32_t SubsurfaceRaysShift(uint32_t since_cut, uint32_t quality, uint32_t test_bits);
// The same of the shadow rays to the lamps (local_shadow.hlsl): four rays a pixel in every frame, whether the others
// take one or a `pair`, and more after a cut. The game blurs the light on skin but not its shine, which goes to Ray
// Reconstruction as it is: at one ray a pixel the soft edge of a lamp's light on a nose came out as torn lines
// (docs/recon.md, "Hair under our lights"). The sun's edge is narrow and takes SubsurfaceRaysShift's.
uint32_t SubsurfaceLampRaysShift(uint32_t since_cut, bool pair, uint32_t test_bits);
// The same of the ambient occlusion's rays (ao.hlsl): four times the others' in every frame, eight in a cut's first. Of
// the light passes' noise on skin only the occlusion's is wide enough for Ray Reconstruction to darken creases by (the
// side of a nose 15% below the game's at one ray a pixel, 6% at four; docs/recon.md, "Bruises after a cut").
uint32_t SubsurfaceAoRaysShift(uint32_t since_cut, uint32_t test_bits);
// Tests: that shift (0-3) in every frame and at either quality, -1 as above (the capture toggle skin_rays).
void SetSubsurfaceRays(int shift);
int SubsurfaceRaysSet();
// The pixel passes' lists (pixel_lists.hlsli), or null.
ID3D12Resource* ListBuffer();
void Tick();  // advances the deferred releases' clock (the lists' buffer grows with the view)

// Tests only: each pixel's one ray (PixelLight's, two traced hits) with what its light was, float4 a pixel written into
// `out`: the light's luminance, the largest term's kind (0 sun, 1 lamps, 2 sky, 3 the cascades) + 4 x its hit, that
// term's luminance, for the lamps the brightest lamp's distance (cm).
void RecordPixelTag(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, D3D12_GPU_VIRTUAL_ADDRESS out);

ID3D12RootSignature* RootSignature();
// A pass of another module's on the probes' root signature (src/screen_probes.cpp): everything the probes' passes bind,
// the last update's constants, `out` the tests' Out (u1, or 0) and `screen` the screen probes' buffer (u9), then `pso`
// dispatched groups_x x groups_y.
void RecordWithProbes(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, ID3D12PipelineState* pso,
                      D3D12_GPU_VIRTUAL_ADDRESS out, D3D12_GPU_VIRTUAL_ADDRESS screen, uint32_t groups_x,
                      uint32_t groups_y);
void RecordGather(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, ID3D12PipelineState* gather,
                  D3D12_GPU_VIRTUAL_ADDRESS out, uint32_t step);

// The light changed at once and everywhere, in a way RecordTrace sees neither from the sun nor from the settings (the
// daylight the game's bake lets in): every probe's means start again.
void LightChanged();
// The next RecordUpdateAtOnce's view is another shot's, lit by other lamps than the last (a camera cut that changed
// them), whose light is or was within the box `low` to `high` (world, cm; lamps::Stats::cut_low): the bounce cache's
// cells there begin their light again, and the probes where a lamp's mark tells of this cut, or, with `glows`, wherever
// what glows gives its light: that comes some frames after its cut (glow::Lights::arrival). NextShot: the count of the
// shots NewShot will make it, 0 to 255, for those marks (lamps::KeptList::NewView).
int NextShot();
void NewShot(const float low[3], const float high[3], bool glows = false);
// Whether most of the probes near `camera` are others than the last RecordTrace's.
bool Elsewhere(const float camera[3]);
// The scene holds more than before, or less (the game draws only what the camera saw, and a hole where a wall is lets
// the day in): the probes take their light in faster for a while, and learn anew how wide each place is open to the
// day.
void SceneGrew();

// A frame's lamps for RecordTrace (src/lamps.hpp; at most lamps::kMaxGiven): the address of a slot of an upload ring
// that holds them and their grid after them (lamps::BuildGrid; `grid` false: none, every lamp tested at a hit, for the
// tests' check that the grid changes no light), 128 slots (frames in flight use a few), or 0 with none. Where the
// lamps are copied (LampsWhere kCopied), RecordTrace reads the slot's copy, made in its list unless made since the
// slot was written; anything else may read the address as it is (system memory, the tests' reference).
// `stats`, if given: the grid's (lamps::GridStats). Stage 7 item 6: `glow`, `glow_count` of them (at most
// FF7RT_GLOW_MAX_LIGHTS), the glow lights (glow.hpp's form), written from FF7RT_GLOW_LIGHTS_AT in the slot with their
// tree `glow_tree` after them (glow::BuildTree's over these lights, whatever `grid`: glow::Lights::tree), and their
// pieces' boxes `glow_boxes` (FF7RT_GLOW_BOX_BYTES each, glow.hpp's Box) from FF7RT_GLOW_BOXES_AT (no tree or boxes:
// no glow lights); a slot is made for them with no lamps too (RecordTrace's lamp_count 0 then). `glow_written`: the
// glow lights written (0 with none, or a tree not 2 glow_count - 1 nodes). `glow_scale`: each glow light's learned
// factor (R4: glow::Lights::given_scale; none: 1), written over its inv_radius in the slot (glow_shared.h).
D3D12_GPU_VIRTUAL_ADDRESS UploadLamps(const lamps::Lamp* lamps, uint32_t count, bool grid = true,
                                      lamps::GridStats* stats = nullptr, const lamps::Lamp* glow = nullptr,
                                      uint32_t glow_count = 0, const void* glow_boxes = nullptr,
                                      const std::vector<uint8_t>* glow_tree = nullptr, uint32_t* glow_written = nullptr,
                                      const float* glow_scale = nullptr);
// Stage 7 (ReSTIR DI): the lamp buffer + grid address (copied into video memory where LampsWhere() is kCopied) and lamp
// count from the last RecordTrace.
D3D12_GPU_VIRTUAL_ADDRESS LastLamps(uint32_t* count = nullptr);

#ifdef FF7RT_TEST_SHADERS
// Tests: the pipeline of one of the bounced light's passes by its shader's symbol without the k (PathIndirectBase), for
// other code in its place (tests/probes_player_arms_test.cpp); null: no such pass. The GPU must be idle.
ID3D12PipelineState** PassPipeline(const std::string& symbol);
#endif

// For the tests: the buffers (in COMMON between blocks).
ID3D12Resource* IrradianceBuffer();
ID3D12Resource* StateBuffer();
ID3D12Resource* RaysBuffer();
ID3D12Resource* DistanceBuffer();

}  // namespace ff7rt::probes
