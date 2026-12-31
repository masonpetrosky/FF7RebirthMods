// Stage 6's reflections (src/water/reflections.hlsl; docs/plan.md, stage 6, "Reflections at budget", "Reflections, the
// game form"): each pixel's own GGX rays at a rate by its roughness, their sums kept over frames as the camera moves;
// R, the reflection lobe's pre-filtered radiance the composite multiplies by its specular factor, written into the
// game's ScreenSpaceReflectionsTexture with our marker, which the composite's clone takes as it is
// (composite_patch.hpp). Their passes run on the probes' root signature (the cascades bring the light past the traced
// hits), so they are made after probes::Initialize (again after each). SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "common/gpu_markers.hpp"
#include "indirect/gi.hpp"

namespace ff7rt::reflections {

// Every pass and the buffer, on probes::RootSignature(), for a view rect of at most max_width x max_height (up to
// 7680 x 4320); EnsureSize grows the working buffer cleanly if DRS or settings raise the render resolution.
bool Initialize(ID3D12Device* device, uint32_t max_width, uint32_t max_height, std::string* error);
bool EnsureSize(ID3D12Device* device, uint32_t width, uint32_t height, std::string* error = nullptr);
void Tick();  // collect completed recordings
void Shutdown();

// The rays' rates and the history (reflections.hlsl's samples_pitch). Each roughness class's rate: 0 every frame, 1
// every other frame in a checkerboard, 2 one frame in four, 3 one in eight; the smooth below 0.4, the rough below 0.6,
// the rougher above. The defaults are "Reflections at budget"'s choice (docs/plan.md: within 2% of the reference at the
// median 64 px tile in every class, its noise 8-9% a pixel at the median, 0.69 and 0.63 ms offline at 1080p).
struct Settings {
  uint32_t smooth_rate = 1, rough_rate = 3, rougher_rate = 3;
  bool smooth_one_hit = false, rough_one_hit = false, rougher_one_hit = false;  // one traced hit, else two
  uint32_t smooth_frames = 48, rough_frames = 96;  // the history's length: its sums decay by 1 - 1 / it (0: none)
  bool fresh = false;  // no history taken this frame (the add-on's first frame after frames without ours)
  // "Reflections in motion" (docs/plan.md): characters and props in the rays' first hit, and the sky a first ray
  // reaches left out of ours and its share kept (a test's: the add-on never asks for it); the filter's target, the rays
  // a history holds before its pixel stands alone (0: no filter; a multiple of 4, at most 28). `velocity`: in.velocity
  // holds the game's motion vectors (the add-on's, at the composite), which a moving object's history follows.
  bool characters = true, sky_to_composite = false, velocity = false;
  uint32_t filter_target = 8;
  // The RR form's specular hit distance ("Every effect as NVIDIA intends", docs/plan.md, stage 6): RecordResolve also
  // writes each pixel's first hit distance this frame into HitDistance() (R32_FLOAT, cm, 65504 at the sky), the texture
  // Ray Reconstruction takes as pInSpecularHitDistance.
  bool hit_distance = false;
  // On characters and props (where Ray Reconstruction keeps little history while running, session 64: Cloud's metallic
  // sword): character_rays (1-15; 0: 1 ray as environment) on their glossy and metal parts, character_reach (1-7: 25 cm
  // x 2^(code - 1), far field from the cascades past it; 0: full reach) on their matte parts; the glossy and metal
  // parts' form, glossy_form: 0 (build 57, session 89) all the way while their surface holds still, Ray Reconstruction
  // keeping its history there (build 56: the far field, a cosine-wide average round the ray's direction, made Cloud's
  // sword matte, docs/plan.md "Ray Reconstruction offline"), and build 55's form (the reach on them too, hit distance
  // 0) as it moves on its own (the sword swinging as Cloud runs: the traced rays' noise showed as crumpled foil),
  // blended between, its motion held a moment after it stops (build 58, session 90: the sword's sway as Cloud stopped
  // flipped it between the forms; reflections.hlsl, HeldMotion), from 1.5 render pixels a frame (build 59, session 91:
  // not the sway as Cloud stands after a run); 1 build 55's form always; 2 build 56's (all the way) always; 3 the debug
  // view, white where they take build 55's form.
  uint32_t character_rays = 0, character_reach = 0;
  uint32_t glossy_form = 0;
  // The path-traced form (probes::RecordPathIndirect wrote the frame's samples at SampleGI's dispatch, where the game's
  // motion vectors are not bound yet, and no RecordRays ran): RecordResolve first holds its characters' glossy parts
  // by their own motion as above (reflections.hlsl, ReflectHold; glossy_form 0-3 the same), from `in`'s depth,
  // G-buffers and motion vectors. 2026-12-09: without it Cloud's sword sparkled as he ran, session 89's crumpled foil.
  // While held, a pixel's reflection is the mean of its neighbours' samples on its surface, kept over the frames.
  // held_test, the paired test in play: the hold shown on one colour of squares only (1, 2: the other; 3: on none),
  // so that a film holds both forms in every frame (tools/film.py --squares); plus 4: the mean kept does not step
  // with the light's level (reflections.hlsl, HeldMean); plus 8: its share of a frame is not raised where its light
  // trends (HeldShare).
  // The player's: the glossy sample path tracing takes too (glossy.hlsli). Each tier's hit count is then that of
  // independent samples of the same transport.
  bool shared_sample = false;
  bool compact = true;
  bool shared_depth = false;  // PixelLight wrote signed device depth into this view's hit-distance words
  bool held = false;
  uint32_t held_test = 0;
  // Learned per-section emissive fixtures (string-light bulbs, wall lanterns, neon strips) in reflections; emissive_k
  // controls roughness-dependent luminance clamping (0: default 16; 1-62 its scale in 16ths; 63 and up: unclamped).
  bool emissive = true;
  uint32_t emissive_k = 0;
};

// The RR form ("Every effect as NVIDIA intends"): every pixel one ray every frame, no history, no filter, its hit
// distance written; the rest of `s` kept.
inline Settings RrForm(Settings s) {
  s.smooth_rate = s.rough_rate = s.rougher_rate = 0;
  s.smooth_frames = s.rough_frames = 0;
  s.filter_target = 0;
  s.hit_distance = true;
  return s;
}
uint32_t Pack(const Settings& settings);

// At SampleGI's dispatch in the game, after the probes' update (and the screen probes), between probes::RecordBegin and
// RecordEnd, with in.fit the scene's fit: the list emptied, each pixel's history moved to this view, the pixels due
// this frame listed and their rays traced.
bool RecordRays(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
                Microsoft::WRL::ComPtr<ID3D12Resource>* traced = nullptr);

// Later in the frame (the game: at the composite's dispatch), the same inputs: each pixel's sample into its history, R
// written (filtered where the history holds few rays), this frame's view kept for the next.
// The game form: `ssr` (the game's ScreenSpaceReflectionsTexture, R16G16B16A16, in `ssr_state` now) copied into our
// output, R pre-exposed with our marker written over it at each pixel ours covers (not the sky; none in a frame the
// probes do not work in), and the output copied back; the texture left in `ssr_state`. False, with why, when it cannot
// (nothing recorded then).
bool RecordResolve(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
                   ID3D12Resource* ssr, D3D12_RESOURCE_STATES ssr_state, std::string* why,
                   ID3D12Resource* traced = nullptr);
// The tests' form: float4(R w, w) added into `out` instead (in.out_pitch pixels a row).
void RecordResolveTests(ID3D12GraphicsCommandList* list, const gi::LightInputs& in, const Settings& settings,
                        D3D12_GPU_VIRTUAL_ADDRESS out);

// The buffer (the tests clear it and read the histories), and the output RecordResolve used last (the SSR texture's
// rows, R16G16B16A16 at its row pitch, 256-byte aligned).
ID3D12Resource* PinBuffer(ff7r::gpu::MarkRecording& recording, ID3D12GraphicsCommandList* list,
                          uint64_t* pixels = nullptr);
ID3D12Resource* ExportHit(uint64_t* stamp, bool acquire);
// Borrowed views for synchronous offline tests.
ID3D12Resource* Buffer();
ID3D12Resource* Output();
// The specular hit distance of the last RecordResolve with hit_distance (R32_FLOAT, the SSR texture's size, left in
// NON_PIXEL_SHADER_RESOURCE as DLSS reads its inputs), or nullptr; `stamp` counts the resolves that wrote it.
ID3D12Resource* HitDistance(uint64_t* stamp);
// The glossy parts' own motion in a frame (build 59; reflections.hlsl's kMotionAt, after the RR form's characters'
// pass or the path-traced form's hold): the characters' glossy pixels by their own motion in bins of kMotionBinPixels
// render pixels (the last all from 7.5); the path-traced form's hold's light (reflections.hlsl, CountLight: each
// pixel's own traced sample by its luminance against the mean kept for it, bins none kept yet, up to 4 times it, 16,
// 64, 256, 1024, more: the pixels and their light, pre-exposed in 1/1024ths; then the means' light after the frame
// and their change over it); those whose form is held at 0.5 or more (hit distance 0), the sum of their forms' share
// of build 55's (256 the whole), those without the last view, and the frame's low 16 bits. ReadMotion gives the
// frame kMotionSlots back (done on the GPU by then; with `newest`, the last frame recorded, for the tests, which
// wait for the GPU); false before that many, or where neither pass has run. DescribeMotion: the log's line
// (GlossyMotionLog; probes_test's).
constexpr uint32_t kMotionBins = 16, kMotionSlots = 8, kLightBins = 7;
constexpr float kMotionBinPixels = 0.5f;
struct MotionCounts {
  uint32_t bins[kMotionBins];
  struct {
    uint32_t pixels, light;
  } traced[kLightBins];
  uint32_t kept_light, kept_change;
  uint32_t held, held_sum, unkept, frame;
};
bool ReadMotion(MotionCounts* out, bool newest = false);
std::string DescribeMotion(const MotionCounts& m);
// The hold's light over frames (the log's "Glossy light" line every kLightLogFrames frames with GlossyMotionLog, and
// probes_test's): is the mean kept as light as the rays it stands for, and how much of their light do the rare bright
// ones carry?
constexpr uint32_t kLightLogFrames = 64;
struct LightSums {
  uint64_t pixels[kLightBins] = {}, light[kLightBins] = {}, kept = 0, change = 0;
  uint32_t frames = 0;
  void Add(const MotionCounts& m);
  std::string Describe() const;
};
constexpr uint32_t kRayPasses = 3, kResolvePasses = 3;  // Begin, Classify, ListRays; Accumulate, Filter, Remember

}  // namespace ff7rt::reflections
