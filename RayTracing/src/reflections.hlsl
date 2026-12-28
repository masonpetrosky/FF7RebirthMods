// Stage 6's reflections (docs/plan.md, stage 6, "Our reflections, offline"), on the probes' root signature (the
// cascades for the light past the traced hits). The composite multiplies its own specular factor after R (the split
// sum's mean reflectance of F0, its fit, its multiple-scattering compensation), so these give R, the reflection lobe's
// pre-filtered radiance: its light weighted as the BRDF weighs it, normalized.
//   Trace (REFLECT_TRACE; REFLECT_HITS 1 or 2): a ray a pixel from the GGX lobe's visible normals (path_trace.hlsli:
//       the roughness the composite shades with, alpha its square), its light as the screen probes' rays take it
//       (probes_common.hlsli's GatherRay: REFLECT_HITS traced hits, then the cascades' irradiance; a miss the sky),
//       weighted w = F G2 / G1 (the visible-normal sample's BRDF x cos / pdf, F0 ReflectF0's): a direction below the
//       shading surface w 0, below the geometric one w counted and its light 0 (occluded). R is sum(w L) / sum(w) over
//       the frames. The tests' form (ACCUMULATE) adds float4(w L, w) into Out a pixel of the view rect.
//   Along (REFLECT_ALONG): the cascades' irradiance at the pixel toward the lobe's dominant direction (the normal and
//       the mirror direction blended by the roughness, Unreal's GetSpecularDominantDir; the cascades hold it over pi),
//       no ray: what a wide lobe sees, for rough surfaces. The tests' form adds float4(it, 1).
// The frame (rays_and_frame's high 16 bits) picks each pixel's random numbers. The passes at a rate by roughness, their
// history, their filter and the game form are the last section's (Begin, Classify, ListRays, Accumulate, Filter,
// Remember).
// SPDX-License-Identifier: MIT

#include "probes_common.hlsli"
#include "path_trace.hlsli"
#include "capture_tests.hlsli"
#include "glossy.hlsli"

#ifndef REFLECT_HITS
#define REFLECT_HITS 1
#endif

// The surface at a pixel of the view rect, as the composite shades it: false at the sky.
bool ReflectSurface(uint2 offset, out SurfaceRays s, out float roughness, out float3 v, out float nov) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float device_z = Depth.Load(int3(pixel, 0));
  roughness = 1;
  v = 0;
  nov = 1;
  if (!(device_z > 0)) {
    s = (SurfaceRays)0;
    return false;
  }
  s = SurfaceRaysAt(pixel, device_z, normal_bias, normal_scale);
  const float4 b = GBufferB.Load(int3(pixel, 0));
  roughness = GameRoughness(b.b, uint(round(saturate(b.a) * 255)) & 15u);
  v = normalize(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - s.surface);
  nov = max(1e-5, abs(dot(s.normal, v)));
  return true;
}

// F0's luminance at a pixel for the samples' Fresnel weights: the dielectric's from G-buffer A's alpha, a metal's taken
// as 0.7 (its F0 is its base colour, in G-buffer C, which the probes' root signature does not bind; F hardly varies
// over a metal's lobe, so the weights barely depend on it). Outputs the shading model (G-buffer B's low 4 alpha bits).
float ReflectF0(uint2 offset, out uint model) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float4 a = GBufferA.Load(int3(pixel, 0)), b = GBufferB.Load(int3(pixel, 0));
  model = uint(round(saturate(b.a) * 255)) & 15u;
  return GameF0(a.a, b.r, model, 0.7).x;
}

float ReflectF0(uint2 offset) {
  uint model;
  return ReflectF0(offset, model);
}

// Firefly-safe cap on learned emissive fixtures in reflections (linear absolute nits). Scales inversely with GGX lobe
// solid angle (alpha^2 = r^4) so mirror/glossy floors (r <= 0.15) keep crisp 100-250 nit bulb/neon reflections while
// medium-rough surfaces (r >= 0.30) stay firefly-free under 1-spp DLSS-RR. Hair (kGameHair) is excluded (thin strands
// ring dark under DLSS-RR), and moving characters (weak temporal history, 100 cm reach) keep a modest cap.
float ReflectEmissiveCap(float alpha, uint model, bool is_char) {
  if ((rays_and_frame & 0x80u) == 0 || model == kGameHair) return 0;
  const uint k_code = (rays_and_frame >> 8) & 0x3Fu;
  if (k_code == 63u) return 1e6;
  const float scale = (k_code > 0 ? float(k_code) : 16.0) * (1.0 / 16.0);
  const float cap = min(300.0 * scale, (0.16 * scale) / (alpha * alpha + 0.0003));
  return is_char ? min(cap, 6.0 * scale) : cap;
}

// The characters' and props' glossy and metal parts' form (reflections.hpp, Settings: glossy_form; rays_and_frame bits
// 14-15): 0 by their own motion (build 57, ReflectRrChar), 1 build 55's (the reach), 2 build 56's (all the way), 3 the
// debug view of their motion.
uint GlossyForm() { return (rays_and_frame >> 14) & 3u; }
// A character's or prop's ray's reach (reflections.hpp, Settings: character_reach): 0 (all the way) on their glossy and
// metal parts unless glossy_form 1 asks for build 55's form (form 0 blends by motion in ReflectRrChar); 25 cm x
// 2^(code - 1) on the rest, the cascades' light past it.
float CharacterReach(uint reach_code, bool glossy) {
  if (reach_code == 0 || (glossy && GlossyForm() != 1)) return 0;
  return 25.0 * float(1u << (reach_code - 1));
}

void AddReflection(uint2 offset, float4 value) {
#if ACCUMULATE
  const uint at = (offset.y * out_pitch + offset.x) * 16;
  Out.Store4(at, asuint(asfloat(Out.Load4(at)) + value));
#endif
}

// The cascades' light a glossy lobe takes without a ray: their irradiance (over pi) at the surface toward the lobe's
// dominant direction, the normal and the mirror direction blended by the roughness (Unreal's GetSpecularDominantDir;
// `alpha` the roughness squared). Along's, and what a character's glossy part takes while it moves (build 55's form).
float3 LobeFarField(SurfaceRays s, float3 v, float alpha) {
  const float3 mirror = 2 * dot(v, s.normal) * s.normal - v;
  const float3 dominant = normalize(lerp(s.normal, mirror, (1 - alpha) * (sqrt(1 - alpha) + alpha)));
  float3 irradiance = 0;
  ProbesIrradiance(s.over - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, dominant, v, s.geometric, irradiance);
  return irradiance;
}

#if REFLECT_TRACE

[numthreads(8, 8, 1)] void Trace(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (any(id.xy >= rect)) return;
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(id.xy, s, roughness, v, nov)) return;
  // The roughness cutoff (samples_pitch's float bits; 0 none): rougher pixels left to another way.
  if (samples_pitch != 0 && roughness >= asfloat(samples_pitch)) return;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x7E1Fu)));
  const float2 u = float2(Random(state), Random(state));
  const float3 h_local = SampleGgxVndf(float3(dot(v, s.tangent), dot(v, s.bitangent), nov), alpha, u);
  const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
  const float voh = dot(v, h);
  const float3 l = 2 * voh * h - v;
  const float nol = dot(s.normal, l);
  float4 value = 0;
  if (nol > 0) {
    // Weighted by the sample's Fresnel too (its F0's luminance): the composite multiplies R by its split sum's mean
    // reflectance, so R must be the lobe's light weighted as F weighs it. Unweighted, a rough dielectric's grazing
    // directions (F near 1) count as little as the rest (F 0.04), and on Kalm R came out 20% bright.
    value.w = GgxSampleWeight(ReflectF0(id.xy), alpha, nov, nol, voh).x;
    if (dot(l, s.geometric) > 0)
      value.rgb = value.w * GatherRay(SafeRayOrigin(s), 0, l, REFLECT_HITS, BounceSky(), state);
  }
  AddReflection(id.xy, value);
}

#elif REFLECT_ALONG

[numthreads(8, 8, 1)] void Along(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy);
  if (any(id.xy >= rect)) return;
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(id.xy, s, roughness, v, nov)) return;
  AddReflection(id.xy, float4(LobeFarField(s, v, roughness * roughness), 1));
}

#elif REFLECT_BEGIN || REFLECT_CLASSIFY || REFLECT_RAYS || REFLECT_ACCUMULATE || REFLECT_FILTER || REFLECT_REMEMBER || \
    REFLECT_RR || REFLECT_RR_CHAR || REFLECT_HOLD || REFLECT_RR_OUT

// "Reflections at budget" (docs/plan.md, stage 6), B and C, their game form ("Reflections, the game form") and their
// motion ("Reflections in motion"): each pixel traces its own ray at a rate by its roughness (every frame, every other
// in a checkerboard, or one frame in four or eight), the pixels that trace this frame packed into a list first so the
// ray pass runs full waves (a thread a 2 x 2 block tracing its pixels due, no list, ran 5-15% slower); each pixel's
// history keeps the sums of its own rays' w L and w over frames (w = F G2 / G1, as Trace's), so its R, their ratio, is
// the ratio of sums Trace converges to. (Neighbours' rays reused, Stachowiak's way, brightened the contact detail: a
// deck's seams took their planks' light, +18-37% at the 90th percentile tile; 2026-11-23.) As the camera moves the
// history follows the surface, as the screen probes' does (the last view kept by Remember; the point's four history
// pixels there that agree in distance and normal, bilinear), its weight cut by how far the view direction at the point
// turned against the reflection lobe's width (a mirror's reflection moves with the camera: past its lobe the history
// holds another reflection); a pixel with no history, or one holding fewer than kYoungRays rays, traces this frame
// whatever its rate (a disocclusion's second ray no sooner than 8 frames on: "Reflections in motion"). Where a pixel's
// history holds few rays (in motion: session 47's grain, ~100% a pixel after 1-4 frames), the output is filtered over
// its neighbours on its surface, the history itself left unfiltered; a pixel with no weight at all, its own or its
// neighbours', keeps what the output holds (the game's).
// Six passes a frame (src/reflections.cpp). At SampleGI's dispatch in the game (after the screen probes):
//   Begin (REFLECT_BEGIN): the list's count 0, and whether the probes work this frame (ProbesWork) kept for the passes
//       after it, so that those later in the frame read neither the scene's fit nor the sky's level; the glossy
//       parts' motion counts 0 (build 59).
//   Classify (REFLECT_CLASSIFY): a thread a pixel of the view rect: its history reprojected and decayed, written as this
//       frame's (marked where the pixel traces), and the pixel listed where it traces (a wave's at a time).
//   ListRays (REFLECT_RAYS): a thread a listed pixel: its ray (ReflectRay), its sample (half4: w L, w; w negative where
//       the first ray reached the sky) stored.
// Then (in the game at the composite's dispatch, after the game's SSR, which the add-on has copied into the output):
//   Accumulate (REFLECT_ACCUMULATE): a thread a pixel: this frame's sample added into its history.
//   Filter (REFLECT_FILTER): a thread a pixel: its R, or where its history holds fewer rays than the filter's target the
//       mean of its neighbours' on its surface (FilterAt), pre-exposed with our marker into the output (alpha 2, plus
//       the share of its weight whose first ray reached the sky when the composite takes that sky: composite_patch.hpp),
//       what the SSR texture takes (the game form); or float4(R w, w) added into Out (ACCUMULATE, the tests'). The
//       sky's pixels, and every pixel in a frame the probes do not work in, keep what the output holds (the game's SSR).
//   Remember (REFLECT_REMEMBER): this frame's view kept and the histories' parity turned (none kept in a frame the
//       probes did not work in: the next frame starts afresh).
// The u9 work buffer (WorkBuf; reflections bind their own buffer at u9): the list's count and the frame's verdict
// (16 bytes), the last view (RememberView's, 128), the glossy parts' motion counts (kMotionAt, 144; build 59), the list
// (a word a pixel of the view rect: x | y << 16), this frame's samples (8 bytes a pixel; read only where the history
// marks a trace), two histories (History, 16 bytes a pixel), the hit distances (HitAt, 4 bytes a pixel) and two glossy
// holds (HoldAt, 4 bytes a pixel; build 58), each over the view rect's pixels in rows. The output (u1, the game form):
// half4 a pixel of the SSR texture.
// samples_pitch: the rates, the smooth pixels' (bits 0-1), the rough's below kReflectRougher (bits 2-3), the rougher's
// (bits 24-25): 0 every frame, 1 every other in a checkerboard, 2 one frame in four (a 2 x 2 block's pixels in turn), 3
// one in eight (a 2 x 4 block's); one traced hit (else two) for the smooth (bit 4), the rough (bit 5), the rougher (bit
// 6); bit 7 characters and props in the first hit (the reference's paths see the environment alone); the history's
// length in frames, the smooth pixels' (bits 8-15) and the rough's and rougher's (bits 16-23): its sums decay by 1 - 1 /
// it (0: this frame's alone); bit 26: no history taken this frame (the add-on's first frame after frames without ours);
// bit 27: a first ray's sky left to the composite (the reference's sky is ours); bits 28-30: the filter's target, a
// quarter of the rays a history holds before its pixel stands alone (0: no filter); bit 31: the game's motion vectors
// bound (t13: the add-on's, at the composite; a moving object's history follows them).
static const float kReflectCutoff = 0.4, kReflectRougher = 0.6;
static const uint kCountAt = 0, kWorkedAt = 4, kPrevAt = 16, kMotionAt = kPrevAt + 128, kListAt = kSpecListOffset;
// The glossy parts' own motion this frame (build 59; the log's, GlossyMotionLog), 36 words at kMotionAt: the pixels by
// their own motion in bins of 0.5 render pixels (words 0-15, the last 7.5 and more); the path-traced form's hold's
// light (16-31, CountLight); those whose hold is 0.5 or more (32, hit distance 0); the sum of their forms' share of
// build 55's, 256 the whole (33); those without the last view (34); and 65536 plus the frame's low 16 bits (35,
// Begin's).
static const uint kMotionBins = 16, kMotionLight = 16, kMotionHeld = 32, kMotionHeldSum = 33, kMotionUnkept = 34,
                  kMotionFrame = 35;
static const uint kTraced = 1u << 16;  // in a history's third word: the pixel traces this frame
static const float kYoungRays = 2;     // a history holding fewer rays traces every frame

uint2 RectSize() { return uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy); }
uint ReflectPixels() { return RectSize().x * RectSize().y; }
uint FrameAt() { return kListAt + ReflectPixels() * 4; }
uint HistoryAt(uint parity) { return FrameAt() + ReflectPixels() * (8 + parity * 16); }
// The path-traced form keeps no history here; where the first one lies, 8 bytes a pixel, PathIndirectSpec keeps each
// character's glossy pixel's sample a second time (path_indirect.hlsl), for ReflectHold's neighbours: that pass writes
// the samples themselves. (The add-on starts the game form afresh after frames of the path-traced one.)
uint TracedAt() { return HistoryAt(0); }
// And in the rest of the two, 12 bytes a pixel for each parity (WriteParity's, as the holds): the mean ReflectHold
// keeps for each of those pixels over the frames (R, then in 16 bits the sky's share and the frames in it), and in
// the third word the others' mean kept (HeldMean; a half, then in 8 bits the frames in it).
uint HeldAt(uint parity) { return HistoryAt(0) + ReflectPixels() * (8 + parity * 12); }
// Each traced pixel's first hit distance this frame (cm; 65504 where the first ray met the sky or no ray went): the
// specular hit distance Ray Reconstruction takes ("Every effect as NVIDIA intends", docs/plan.md, stage 6), after the
// two histories.
uint HitAt() { return kListAt + ReflectPixels() * kSpecHitOffset; }
static const float kNoHit = 65504;  // NVIDIA's guide: FP16's largest at the sky
uint ReflectIndex(uint2 offset) { return offset.y * RectSize().x + offset.x; }
// The same view's diffuse pass may already have traced the camera ray.
// Compare the full reverse-Z value before trusting the result. Reclassify
// an uncovered pixel or a different surface in the SSR depth texture.
bool MovingSurface(uint2 offset, float z) {
  if (out_pitch == kSharedDepth) {
    const uint packed = WorkBuf.Load(HitAt() + ReflectIndex(offset) * 4);
    if ((packed & 0x7fffffffu) == asuint(z)) return (packed >> 31) != 0;
  }
  return IsCharacterSurface(SurfaceAt(int2(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset), z));
}
// The history this frame writes: the one Remember did not mark as written last.
uint WriteParity() { return (WorkBuf.Load(kPrevAt + 96) & 1) ^ 1; }
bool Fresh() { return (samples_pitch & (1u << 26)) != 0; }
bool Worked() { return WorkBuf.Load(kWorkedAt) != 0; }  // Begin's verdict
bool Characters() { return (samples_pitch & 0x80u) != 0; }
bool SkyToComposite() { return (samples_pitch & (1u << 27)) != 0; }
float FilterTarget() { return float((samples_pitch >> 28) & 7u) * 4; }
bool VelocityBound() { return (samples_pitch & (1u << 31)) != 0; }

// The game's motion vectors (GBufferVelocityTexture, the SSR draw's): a moving object's own motion in clip space, 0
// where the camera's alone moves the pixel. As the game's SSR decodes them (its DXIL, Kalm 14550): (texel - 32768 /
// 65535) x 4.00018, within +-2; the last frame saw the pixel's surface at its clip position less that.
Texture2D<float2> Velocity : register(t13);

// Where the game's motion vectors put the surface at `offset` in the last frame's pixels; false where none are bound or
// the game marks the pixel still. The game writes them without the frames' jitter (its base pass, e.g. the Kalm
// capture's skinned draw 12361: TemporalAAJitter.zw - .xy plus this frame's clip position less the last frame's, both
// by their jittered projections), while a pixel's centre and the last frame's pixels are the jittered images': so this
// frame's jitter comes off and the last frame's goes on (TemporalAAJitter: the projection's offset in clip space, .xy
// this frame's, .zw the last's; since build 58, session 90: up to a pixel either way before).
bool LastPixelByMotion(uint2 offset, out float2 last_pixel) {
  last_pixel = 0;
  if (!VelocityBound()) return false;
  const float2 e = Velocity.Load(int3(uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset, 0));
  if (e.x == 0) return false;
  const float2 motion = clamp((e - 32768.0 / 65535.0) * 4.00018310546875, -2, 2);
  const float4 jitter = ViewRows[FF7RT_ROW_TEMPORAL_AA_JITTER];
  const float2 rect = float2(RectSize());
  const float2 uv = (float2(offset) + 0.5) / rect;
  const float2 last = float2(uv.x * 2 - 1, 1 - uv.y * 2) - motion - (jitter.xy - jitter.zw);
  last_pixel = float2(last.x * 0.5 + 0.5, 0.5 - last.y * 0.5) * rect - 0.5;
  return true;
}

// How far the surface at `offset` (`translated`: its point, translated world) moved on its own since the last frame, in
// render pixels (build 57, session 89: Cloud's sword swinging as he runs), and where it was then (`last_pixel`, the
// last frame's pixels): where the game's motion vectors put it (LastPixelByMotion) against where the last view
// (RememberView's, kPrevAt) saw that point had it held still. False where the last view was not kept; `own` 0 where no
// motion vectors are bound or the game marks the pixel still (`last_pixel` then the camera's alone). Both jittered
// since build 58, so a still surface reads about 0 (build 57's up to a pixel, its kStillPixels 1.5 and kMovingPixels 4).
// Build 59 (session 91: build 58's 0.5 and 1.5 held the form through the sway as Cloud stands after a run, 0.15-1 pixel
// a frame on the blade, which RR keeps clean all the way, build 56): from 1.5 pixels, build 55's form fully held from
// 2.25 (kHoldMax), wholly this frame from 3.
// Build 59/72: tuned for both 60 and 90-120 fps (idle sway stays < 1.0 px; running at 95 fps is 1.2-2.2 px/frame).
static const float kStillPixels = 1.1, kMovingPixels = 2.2;
bool OwnMotion(uint2 offset, float3 translated, out float own, out float2 last_pixel) {
  own = 0;
  float expected;
  uint parity;
  if (!LastViewPixel(kPrevAt, translated - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, last_pixel, expected, parity))
    return false;
  float2 moved;
  if (LastPixelByMotion(offset, moved)) {
    own = length(moved - last_pixel);
    last_pixel = moved;
  }
  return true;
}

// A pixel's history: R and the sum of w; the distance from the camera (cm; below 0 the sky); whether it traces this
// frame; the composite's roughness; the share of w whose first ray reached the sky; the shading normal; the rays behind
// it (decayed as w). Packed in 16 bytes: R as halves rounded at random (RandomHalf: a long history keeps its small
// steps), w a half; the distance in metres a half, kTraced, the roughness in 7 bits, the sky's share in 8 rounded at
// random; the normal on the octahedron in 12 bits an axis, the rays in 8 rounded at random.
struct History {
  float3 r;
  float w;
  float distance;
  bool traced;
  float roughness;
  float sky;
  float3 n;
  float rays;
};

History UnpackHistory(uint4 v) {
  History h;
  h.r = float3(f16tof32(v.x), f16tof32(v.x >> 16), f16tof32(v.y));
  h.w = f16tof32(v.y >> 16);
  h.distance = f16tof32(v.z) * 100;
  h.traced = (v.z & kTraced) != 0;
  h.roughness = float((v.z >> 17) & 127u) / 127;
  h.sky = float(v.z >> 24) / 255;
  h.n = DirectionFromOct(float2(v.w & 0xFFFu, (v.w >> 12) & 0xFFFu) / 4095 * 2 - 1);
  h.rays = float(v.w >> 24);
  return h;
}

// A value in [0, top] as a whole number, up or down at random by how near each is (right on average).
uint RandomRound(float v, float top, inout uint state) {
  v = clamp(v, 0, top);
  const float lo = floor(v);
  return uint(lo) + (Random(state) < v - lo ? 1u : 0u);
}

uint4 PackHistory(History h, inout uint state) {
  const uint2 q = uint2(saturate(OctFromDirection(h.n) * 0.5 + 0.5) * 4095 + 0.5);
  return uint4(RandomHalf(h.r.r, state) | (RandomHalf(h.r.g, state) << 16),
               RandomHalf(h.r.b, state) | (f32tof16(min(h.w, 60000)) << 16),
               f32tof16(h.distance / 100) | (h.traced ? kTraced : 0u) | (uint(round(saturate(h.roughness) * 127)) << 17) |
                   (min(RandomRound(h.sky * 255, 255, state), 255u) << 24),
               q.x | (q.y << 12) | (min(RandomRound(h.rays, 255, state), 255u) << 24));
}

// This frame's sample at a pixel, as halves (w negative where the first ray reached the sky).
void StoreSample(uint2 offset, float4 value) {
  value = all(isfinite(value)) ? clamp(value, -60000, 60000) : 0;
  WorkBuf.Store2(FrameAt() + ReflectIndex(offset) * 8,
                      uint2(f32tof16(value.r) | (f32tof16(value.g) << 16), f32tof16(value.b) | (f32tof16(value.w) << 16)));
}

// Whether the pixel at `offset` (roughness `roughness`) traces this frame by its rate.
bool ReflectTraces(uint2 offset, float roughness) {
  const uint shift = roughness >= kReflectRougher ? 24 : roughness >= kReflectCutoff ? 2 : 0;
  const uint rate = (samples_pitch >> shift) & 3u, frame = rays_and_frame >> 16;
  static const uint kTurn[4] = {0, 3, 1, 2};               // a 2 x 2 block's pixels in turn, the diagonals first
  static const uint kTurn8[8] = {0, 5, 3, 6, 1, 4, 2, 7};  // a 2 x 4 block's, spread
  if (rate == 0) return true;
  if (rate == 1) return ((offset.x + offset.y + frame) & 1) == 0;
  if (rate == 2) return ((offset.x & 1) | ((offset.y & 1) << 1)) == kTurn[frame & 3];
  return ((offset.x & 1) | ((offset.y & 3) << 1)) == kTurn8[frame & 7];
}

// The pixel's ray(s) this frame: float4(w L, w), w = F G2 / G1 (0 below the shading surface; L 0 below the geometric);
// with the sky left to the composite (1 ray, full reach), a first ray that reaches it brings back no sky and its w is
// given negative. On characters and props (rays_and_frame bits 0-3: rays for smooth/metallic parts, bits 4-6: reach
// code), traces up to `reach` with the far field from the cascades (session 64: Cloud's metallic sword while running).
float4 ReflectRay(uint2 offset, out float hit) {
  hit = kNoHit;
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(offset, s, roughness, v, nov)) return 0;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const uint frame = rays_and_frame >> 16;
  const uint char_rays = rays_and_frame & 15u, reach_code = (rays_and_frame >> 4) & 7u;
  uint rays = 1;
  float reach = 0;
  bool is_char = false;
  if (char_rays > 0 || reach_code > 0) {
    if (IsCharacterSurface(s.surface)) {
      is_char = true;
      const float4 b = GBufferB.Load(int3(pixel, 0));
      const float metallic = GameMetallic(b.r, uint(round(saturate(b.a) * 255)) & 15u);
      const bool glossy = metallic > 0.25 || roughness < 0.5;
      if (char_rays > 0 && glossy) rays = char_rays;
      reach = CharacterReach(reach_code, glossy);
    }
  }
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const bool sky_out = SkyToComposite();
  const bool single_sky_out = sky_out && rays == 1 && reach == 0;
  const float3 sky = BounceSky();
  uint model = 0;
  const float f0 = ReflectF0(offset, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, is_char);
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  float3 sum_rgb = 0;
  float sum_w = 0, hit_sum = 0, hit_w = 0;
  bool single_missed_sky = false;
  [loop] for (uint i = 0; i < rays; ++i) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^
                      Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ (0x7E1Fu + i * 0x9E3779B9u))));
    const float2 u = float2(Random(state), Random(state));
    const float3 h_local = SampleGgxVndf(v_local, alpha, u);
    const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
    const float voh = dot(v, h);
    const float3 l = 2 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (nol > 0) {
      const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
      sum_w += w;
      if (dot(l, s.geometric) > 0) {
        float first_t;
        float3 first_normal;
        float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                                 Characters() ? 0xFFu : kStatic, !single_sky_out, reach, 0, true, emissive_cap);
        if (first_t >= 0 || !single_sky_out) rad = ThroughMist(ray_origin, l, MistWay(first_t, reach), rad, state);
        sum_rgb += w * rad;
        if (single_sky_out && first_t < 0) single_missed_sky = true;
        if (first_t >= 0) {
          hit_sum += w * first_t;
          hit_w += w;
        }
      } else {
        hit_w += w;  // below geometric surface: self-occluded at t = 0, not sky at kNoHit
      }
    }
  }
  // On moving characters with cascade far-field, report hit = 0 so DLSS-RR follows the character's own motion vectors
  // instead of projecting a static-world parallax point across a swinging sword or limb (session 64).
  if (is_char && reach > 0)
    hit = 0;
  else if (hit_w > 0)
    hit = hit_sum / hit_w;
  const float inv = 1.0 / float(rays);
  float4 value = float4(sum_rgb * inv, sum_w * inv);
  if (single_missed_sky) value.w = -value.w;
  return value;
}

#if REFLECT_RR_CHAR || REFLECT_HOLD

// Build 58 (session 90: as Cloud stopped, the sword's sway flipped it between the two forms, and each turn back to all
// the way was a fresh traced signal on a part still moving, which RR showed as foil): a glossy part's own motion held.
// Each listed glossy pixel keeps a hold, in one of two words a pixel after the hit distances by the histories' parity
// (WriteParity: Remember turns it each frame ours ran), the frame's low 16 bits and the hold as a half: its own
// motion's share of build 55's form times kHoldMax this frame, or the hold where its surface was last frame less
// kHoldStep, whichever is more (that word taken only from the frame before: its frame 1 or 2 back, should the game's
// count step by two, not a pixel that held no glossy part then and kept an older word). The form takes the hold up to
// 1: a part keeps build 55's form (kHoldMax - 1) / kHoldStep frames after it last moved (16, a quarter second at the
// game's 64 a second) and then turns back to all the way over 1 / kHoldStep more, still by then, so RR's history holds
// through the turn.
static const float kHoldMax = 2, kHoldStep = 1.0 / 16;
uint HoldAt(uint parity) { return HitAt() + ReflectPixels() * (4 + parity * 4); }
// A glossy pixel's own motion and form into the frame's counts (kMotionAt; build 59): an atomic a bin a wave.
void CountMotion(bool kept, float own, float form) {
  const uint bin = kept ? min(uint(own * 2), kMotionBins - 1) : kMotionUnkept;
  bool counted = false;
  [loop] while (!counted) {
    const uint first = WaveReadLaneFirst(bin);
    if (bin == first) {
      const uint n = WaveActiveCountBits(true);
      if (WaveIsFirstLane()) WorkBuf.InterlockedAdd(kMotionAt + first * 4, n);
      counted = true;
    }
  }
  const uint held = WaveActiveCountBits(form >= 0.5);
  const uint share = WaveActiveSum(uint(round(form * 256)));
  if (WaveIsFirstLane()) {
    if (held > 0) WorkBuf.InterlockedAdd(kMotionAt + kMotionHeld * 4, held);
    if (share > 0) WorkBuf.InterlockedAdd(kMotionAt + kMotionHeldSum * 4, share);
  }
}
// `last_index`: the pixel the part's surface had last frame (the view rect's index), `last_fresh` where that pixel kept
// a hold then (it was a glossy part's too). `afresh` (ReflectHold's, in a frame that starts afresh: a camera cut's
// first, where the last view is another shot's and the motion against it means nothing): the hold starts at 1, the
// part held this frame and back to all the way over the next 1 / kHoldStep unless it moves.
float HeldMotion(uint2 offset, float3 translated, uint frame, bool afresh, out uint last_index, out bool last_fresh) {
  float own;
  float2 last;
  const bool kept = OwnMotion(offset, translated, own, last);
  const float own_share = saturate((own - kStillPixels) / (kMovingPixels - kStillPixels));
  // Fast camera turns while running rotate the specular reflection lobe across the scene twice as fast as the camera;
  // blend glossy character surfaces into the smooth cascade far-field during rapid screen-space motion (> 6..14 px).
  const float screen_motion = kept ? length(float2(offset) - last) : 0;
  const float cam_share = saturate((screen_motion - 6.0) / 8.0);
  float hold = afresh ? 1 : max(own_share, cam_share) * kHoldMax;
  const uint2 rect = RectSize();
  const int2 q = int2(floor(last + 0.5));
  const uint write = WriteParity();
  last_index = 0;
  last_fresh = false;
  if (kept && !Fresh() && all(q >= 0) && all(q < int2(rect))) {
    last_index = uint(q.y) * rect.x + uint(q.x);
    const uint word = WorkBuf.Load(HoldAt(write ^ 1u) + last_index * 4);
    const uint age = (frame - (word >> 16)) & 0xFFFFu;
    last_fresh = age == 1 || age == 2;
    if (last_fresh) hold = max(hold, f16tof32(word) - kHoldStep);
  }
  WorkBuf.Store(HoldAt(write) + ReflectIndex(offset) * 4, ((frame & 0xFFFFu) << 16) | f32tof16(hold));
  CountMotion(kept, own, saturate(hold));
  return saturate(hold);
}
float HeldMotion(uint2 offset, float3 translated, uint frame) {
  uint last_index;
  bool last_fresh;
  return HeldMotion(offset, translated, frame, false, last_index, last_fresh);
}

#endif

#if REFLECT_BEGIN

[numthreads(1, 1, 1)] void Begin() {
  WorkBuf.Store4(kCountAt, uint4(0, ProbesWork() ? 1 : 0, 0, 0));
  [unroll] for (uint i = 0; i < 8; ++i) WorkBuf.Store4(kMotionAt + i * 16, uint4(0, 0, 0, 0));
  WorkBuf.Store4(kMotionAt + 128, uint4(0, 0, 0, 0x10000u | (rays_and_frame >> 16)));
}

#elif REFLECT_CLASSIFY

// The last frames' history at the surface point `world` (world, cm; its shading normal `n`, `v` toward the camera,
// `roughness` the composite's; `offset` its pixel, `distance` its distance from the camera): the history written last,
// at its four pixels round where the last view saw the point (the game's motion vectors where they say it moved, else
// the last view's own projection of it) that agree with it (HistoryAgrees), bilinear over the sums (R w, the sky's share
// w and w: a pixel without weight lends no R), the rays bilinear; w and the rays then times what the view direction's
// turn since leaves of the reflection lobe's width. False where no pixel agrees.
bool ReflectHistory(float3 world, float3 n, float3 v, float roughness, uint2 offset, float distance,
                    out History out_h) {
  out_h = (History)0;
  float2 f;
  float expected;
  uint parity;
  if (Fresh() || !LastViewPixel(kPrevAt, world, f, expected, parity)) return false;
  float2 moved;
  if (LastPixelByMotion(offset, moved)) {  // a moving object: where its surface was, at about the distance it is now
    f = moved;
    expected = distance;
  }
  const uint2 rect = RectSize();
  const int2 base = int2(floor(f));
  const float2 a = f - float2(base);
  const uint read_at = HistoryAt(parity);
  float3 sum = 0, plain = 0;
  float sky_sum = 0, plain_sky = 0, w = 0, rays = 0, weights = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const int2 corner = int2(i & 1, i >> 1);
    const int2 q = base + corner;
    if (any(q < 0) || any(q >= int2(rect))) continue;
    const History g = UnpackHistory(WorkBuf.Load4(read_at + (q.y * rect.x + q.x) * 16));
    if (!HistoryAgrees(g.distance, expected, g.n, n)) continue;
    const float2 bilinear = lerp(1 - a, a, float2(corner));
    const float b = bilinear.x * bilinear.y;
    sum += b * g.w * g.r;
    plain += b * g.r;
    sky_sum += b * g.w * g.sky;
    plain_sky += b * g.sky;
    w += b * g.w;
    rays += b * g.rays;
    weights += b;
  }
  if (!(weights > 0.05)) return false;
  out_h.r = w > 0 ? sum / w : plain / weights;
  out_h.sky = w > 0 ? sky_sum / w : plain_sky / weights;
  // The view direction's turn at the point since the last view (the camera's move: its turn alone changes none), against
  // the lobe's width: twice the half-angle holding 75% of GGX's normals (atan(3 alpha): Frostbite's course notes, NRD's
  // GetSpecularLobeHalfAngle), the reflected directions spreading twice as far as the normals.
  const float3 last_camera = asfloat(WorkBuf.Load3(kPrevAt + 80));
  const float3 last_v = normalize(last_camera - (world + asfloat(WorkBuf.Load3(kPrevAt + 64))));
  const float turned = 2 * asin(saturate(0.5 * length(last_v - v)));
  const float alpha = roughness * roughness;
  const float keep = saturate(1 - turned / max(2 * atan(3 * alpha), 1e-4));
  out_h.w = w / weights * keep;
  out_h.rays = rays / weights * keep;
  return true;
}

[numthreads(8, 8, 1)] void Classify(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  bool traces = false;
  if (all(id.xy < rect) && Worked()) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const uint write_at = HistoryAt(WriteParity()) + ReflectIndex(id.xy) * 16;
    const float device_z = Depth.Load(int3(pixel, 0));
    if (!(device_z > 0)) {
      WorkBuf.Store4(write_at, uint4(0, 0, f32tof16(-1.0), 0));  // the sky
    } else {
      const float3 surface = SurfaceAt(int2(pixel), device_z);
      const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
      const float distance = length(to_camera);
      const float3 v = to_camera / max(distance, 1e-3);
      const float4 b = GBufferB.Load(int3(pixel, 0));
      const uint model = uint(round(saturate(b.a) * 255)) & 15u;
      const float roughness = GameRoughness(b.b, model);
      const float3 n = SeenNormal(normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1), v);  // as SurfaceRaysAt's
      History h;
      const bool kept = ReflectHistory(surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, n, v, roughness, id.xy,
                                       distance, h);
      const uint frames = (samples_pitch >> (roughness >= kReflectCutoff ? 16 : 8)) & 0xFFu;
      const float decay = frames > 0 ? 1 - 1.0 / frames : 0;
      h.w *= decay;
      h.rays *= decay;
      traces = !kept || h.rays < kYoungRays || ReflectTraces(id.xy, roughness);
      h.traced = traces;
      h.distance = distance;
      h.roughness = roughness;
      h.n = n;
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xC1A5u)));
      WorkBuf.Store4(write_at, PackHistory(h, state));
    }
  }
  // Appended a wave at a time: one atomic a wave.
  const uint lanes = WaveActiveCountBits(traces), before = WavePrefixCountBits(traces);
  uint base = 0;
  if (WaveIsFirstLane() && lanes > 0) WorkBuf.InterlockedAdd(kCountAt, lanes, base);
  base = WaveReadLaneFirst(base);
  if (traces) WorkBuf.Store(kListAt + (base + before) * 4, id.x | (id.y << 16));
}

#elif REFLECT_RAYS

// A thread a listed pixel, the groups in rows of kRayGroupsWide (src/reflections.cpp: a dispatch takes at most 65535
// groups a side, and 4K's pixels are 129,600 groups of 64).
static const uint kRayGroupsWide = 1024;

[numthreads(64, 1, 1)] void ListRays(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * kRayGroupsWide + group.x) * 64 + lane;
  if (i >= min(WorkBuf.Load(kCountAt), ReflectPixels())) return;
  const uint packed = WorkBuf.Load(kListAt + i * 4);
  const uint2 offset = uint2(packed & 0xFFFFu, packed >> 16);
  float hit;
  StoreSample(offset, ReflectRay(offset, hit));
  WorkBuf.Store(HitAt() + ReflectIndex(offset) * 4, asuint(hit));
}

#elif REFLECT_ACCUMULATE

[numthreads(8, 8, 1)] void Accumulate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !Worked()) return;
  const uint at = HistoryAt(WriteParity()) + ReflectIndex(id.xy) * 16;
  History h = UnpackHistory(WorkBuf.Load4(at));
  if (!(h.distance > 0) || !h.traced) return;  // the sky, or no ray this frame
  const uint2 s2 = WorkBuf.Load2(FrameAt() + ReflectIndex(id.xy) * 8);
  const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
  const float w = abs(sample.w), weights = h.w + w;
  if (weights > 0) {
    h.r = (h.r * h.w + sample.rgb) / weights;
    h.sky = (h.sky * h.w + (sample.w < 0 ? w : 0)) / weights;
  }
  h.w = weights;
  h.rays += 1;
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xA11Cu)));
  WorkBuf.Store4(at, PackHistory(h, state));
}

#elif REFLECT_FILTER

#if !ACCUMULATE
// The game form: half4 a pixel of the SSR texture; out_pitch its pixels a row (low 16 bits) and its rows (high 16).
RWByteAddressBuffer Output : register(u1);
#endif

// The filter ("Reflections in motion", B; Lumen's and NRD's way): where a pixel's history holds fewer rays than the
// target, its R the mean of its neighbours' on its surface, kFilterTaps of them on a golden-angle spiral turned at
// random a pixel and frame, within a radius growing with its roughness (the reflection's own blur: FilterBase) and as
// the root of how many rays short it is; each taken by how near its point lies to the pixel's plane (the histories'
// tolerance), how alike its normal (the closer the smoother the pixel) and its roughness, times its own sum of w (the
// ratio of sums over the neighbourhood: a neighbour with more rays counts more).
static const uint kFilterTaps = 24;
static const float kFilterMaxRadius = 24;  // pixels

float FilterBase(float roughness) { return lerp(1.0, 6.0, smoothstep(0.05, 0.6, roughness)); }

// The near plane's point through the centre of pixel `offset` of the view rect (reverse Z: device depth 1). It is affine
// in the pixel, so the taps step from the pixel's own by its two gradients (an unprojection a tap cost a third of the
// filter).
float3 NearPoint(int2 offset) { return SurfaceAt(int2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset, 1.0); }

[numthreads(8, 8, 1)] void Filter(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect)) return;
  const uint read_at = HistoryAt(WriteParity());
  const History h = UnpackHistory(WorkBuf.Load4(read_at + ReflectIndex(id.xy) * 16));
#if !ACCUMULATE
  // The RR form: the specular hit distance (rays_and_frame's low 16 bits the rows' pitch in floats, 0: none), a float
  // a pixel in rows after the SSR texture's (512-byte aligned), which RecordResolve copies into its R32_FLOAT texture
  // for Ray Reconstruction: this frame's first hit distance where the pixel traced, kNoHit at the sky and elsewhere.
  const uint hit_pitch = rays_and_frame & 0xFFFFu;
  if (hit_pitch != 0) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const uint hit_at = (((out_pitch & 0xFFFFu) * (out_pitch >> 16) * 8 + 511) & ~511u);
    const float hit = Worked() && h.distance > 0 && h.traced ? asfloat(WorkBuf.Load(HitAt() + ReflectIndex(id.xy) * 4))
                                                             : kNoHit;
    if (pixel.x < hit_pitch && pixel.y < (out_pitch >> 16)) Output.Store(hit_at + (pixel.y * hit_pitch + pixel.x) * 4, asuint(hit));
  }
#endif
  if (!Worked()) return;  // the output keeps what it holds (the game's SSR)
  if (!(h.distance > 0)) return;  // the sky
  float3 sum = h.r * h.w;
  float weights = h.w, sky = h.sky * h.w;
  const float target = FilterTarget();
  if (target > 0 && h.rays < target) {
    const float radius = min(FilterBase(h.roughness) * sqrt(target / max(h.rays, 1.0)), kFilterMaxRadius);
    const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    const float3 near = NearPoint(int2(id.xy)), near_x = NearPoint(int2(id.xy) + int2(1, 0)) - near,
                 near_y = NearPoint(int2(id.xy) + int2(0, 1)) - near;
    const float3 p = camera + normalize(near - camera) * h.distance;
    const float tolerance = kHistoryShare * h.distance + kHistoryFloor;
    const float sharpness = lerp(64.0, 4.0, saturate(h.roughness / 0.6));
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xF11Eu)));
    const float turn = Random(state) * 6.2831853;
    [loop] for (uint i = 0; i < kFilterTaps; ++i) {
      const float r = radius * sqrt((i + 0.5) / kFilterTaps), angle = turn + i * 2.39996323;
      const int2 q = int2(id.xy) + int2(round(r * float2(cos(angle), sin(angle))));
      if (any(q < 0) || any(q >= int2(rect)) || all(q == int2(id.xy))) continue;
      const History g = UnpackHistory(WorkBuf.Load4(read_at + ReflectIndex(uint2(q)) * 16));
      if (!(g.distance > 0) || !(g.w > 0)) continue;
      const int2 step = q - int2(id.xy);
      const float3 q_near = near + near_x * step.x + near_y * step.y;
      const float plane = abs(dot(camera + normalize(q_near - camera) * g.distance - p, h.n));
      const float k = saturate(1 - plane / tolerance) * pow(saturate(dot(g.n, h.n)), sharpness) *
                      saturate(1 - abs(g.roughness - h.roughness) * 8) * g.w;
      sum += k * g.r;
      sky += k * g.sky;
      weights += k;
    }
  }
  if (!(weights > 0)) return;  // nothing known here: the output keeps the game's
  const float3 r = sum / weights;
  const float f = sky / weights;
#if ACCUMULATE
  // The tests' form: R with the pixel's own sum of w (their sums over frames the ratio Trace converges to), a token
  // weight where it has none (its R its neighbours': a frame read alone still shows it).
  const float own = h.w > 0 ? h.w : 1e-6;
  AddReflection(id.xy, float4(r * own, own));
#else
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint pitch = out_pitch & 0xFFFFu, rows = out_pitch >> 16;
  const float3 c = min(r * pre_exposure, 60000);
  const float alpha = SkyToComposite() ? 2 + saturate(f) : 2;
  if (pixel.x < pitch && pixel.y < rows)  // a view rect past the texture: its pixels there not written
    Output.Store2((pixel.y * pitch + pixel.x) * 8,
                  uint2(f32tof16(c.r) | (f32tof16(c.g) << 16), f32tof16(c.b) | (f32tof16(alpha) << 16)));
#endif
}

#elif REFLECT_LIST

// Only the small set of reflective pixels needs the normal, geometric normal,
// tangent frame, GGX and hit lighting. Pack them into full waves. The front
// contains moving glossy surfaces that also need motion handling. The back holds
// the remaining samples, with bit 15 set on scenery (our largest width is 7680).
[numthreads(8, 8, 1)] void ReflectList(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  bool trace = false, moving = false, glossy = false;
  if (all(id.xy < rect) && Worked()) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const float device_z = Depth.Load(int3(pixel, 0));
    const float4 b = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(saturate(b.a) * 255)) & 15u;
    const float roughness = GameRoughness(b.b, model);
    const float metallic = GameMetallic(b.r, model);
    trace = device_z > 0 && TakesReflection(model);
    if (trace) {
      if ((rays_and_frame & 0x7fu) != 0) moving = MovingSurface(id.xy, device_z);
      glossy = moving && (metallic > 0.25 || roughness < 0.5);
    } else {
      StoreSample(id.xy, 0);
      WorkBuf.Store(HitAt() + ReflectIndex(id.xy) * 4, asuint(kNoHit));
    }
  }
  const uint packed = id.x | (moving ? 0u : 0x8000u) | (id.y << 16);
  const uint front = WaveActiveCountBits(glossy), prev_front = WavePrefixCountBits(glossy);
  const uint back = WaveActiveCountBits(trace && !glossy), prev_back = WavePrefixCountBits(trace && !glossy);
  uint f = 0, b0 = 0;
  if (WaveIsFirstLane()) {
    if (front) WorkBuf.InterlockedAdd(kCountAt, front, f);
    if (back) WorkBuf.InterlockedAdd(kCountAt + 8, back, b0);
  }
  f = WaveReadLaneFirst(f);
  b0 = WaveReadLaneFirst(b0);
  if (trace) {
    const uint slot = glossy ? f + prev_front : rect.x * rect.y - 1u - (b0 + prev_back);
    WorkBuf.Store(kListAt + slot * 4, packed);
  }
}

#elif REFLECT_RR

// Direct 2D RR-form reflection pass (no history, no Classify): traces 1 coherent GGX ray per environment pixel
// in 8x8 tiles (NO_REACH=1) and wave-compacts character pixels into kListAt (multi-ray glossy/metal from front, 1-ray
// matte character pixels from back) for zero mixed-ray divergence in ReflectRrChar.
[numthreads(8, 8, 1)] void ReflectRr(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  const uint char_rays = rays_and_frame & 15u, reach_code = (rays_and_frame >> 4) & 7u;
  const bool split = char_rays > 0 || reach_code > 0;
  bool trace_here = false, defer_multi = false, defer_single = false;
  SurfaceRays s = (SurfaceRays)0;
  float roughness = 1, nov = 1;
  float3 v = 0;
  if (all(id.xy < rect) && Worked()) {
    const uint idx = ReflectIndex(id.xy);
    if (!ReflectSurface(id.xy, s, roughness, v, nov)) {
      StoreSample(id.xy, 0);
      WorkBuf.Store(HitAt() + idx * 4, asuint(kNoHit));
    } else {
      const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
      const float4 gb_b = GBufferB.Load(int3(pixel, 0));
      const uint model = uint(round(saturate(gb_b.a) * 255)) & 15u;
      NoteMarks(gb_b.a, IsBody(model));
      const float metallic = GameMetallic(gb_b.r, model);
      if (!TakesReflection(model)) {
        StoreSample(id.xy, 0);
        WorkBuf.Store(HitAt() + idx * 4, asuint(kNoHit));
      } else {
        bool defer = false;
        if (split && IsCharacterSurface(s.surface)) {
          defer = true;
          // The glossy and metal parts (their rays all the way, CharacterReach) apart from the matte ones.
          const bool multi = metallic > 0.25 || roughness < 0.5;
          defer_multi = multi;
          defer_single = !multi;
        }
        trace_here = !defer;
      }
    }
  }
  if (split) {
    const uint m_lanes = WaveActiveCountBits(defer_multi), m_before = WavePrefixCountBits(defer_multi);
    uint m_base = 0;
    if (WaveIsFirstLane() && m_lanes > 0) WorkBuf.InterlockedAdd(kCountAt, m_lanes, m_base);
    m_base = WaveReadLaneFirst(m_base);
    if (defer_multi) WorkBuf.Store(kListAt + (m_base + m_before) * 4, id.x | (id.y << 16));
    const uint s_lanes = WaveActiveCountBits(defer_single), s_before = WavePrefixCountBits(defer_single);
    uint s_base = 0;
    if (WaveIsFirstLane() && s_lanes > 0) WorkBuf.InterlockedAdd(kCountAt + 8, s_lanes, s_base);
    s_base = WaveReadLaneFirst(s_base);
    if (defer_single) {
      const uint max_pixels = rect.x * rect.y;
      WorkBuf.Store(kListAt + (max_pixels - 1u - (s_base + s_before)) * 4, id.x | (id.y << 16));
    }
  }
  if (!trace_here) return;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint frame = rays_and_frame >> 16;
  const bool single_sky_out = SkyToComposite();
  uint model = 0;
  const float f0 = ReflectF0(id.xy, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, false);
#if SHARED_GLOSSY
  // Both tiers estimate the same glossy transport. The additional budget buys
  // another independent VNDF direction, not another bounce on the first one.
  const uint mask = Characters() ? kStatic | kDynamic : kStatic;
  float hit;
  const float4 value = GlossySample(s, RoomOfReflection(s, roughness), pixel, frame, v, nov, f0, roughness, alpha, mask,
                                    hits, emissive_cap, single_sky_out, false, false, hit);
#else
  const float3 sky = BounceSky();
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ 0x7E1Fu)));
  const float2 u = float2(Random(state), Random(state));
  const float3 h_local = SampleGgxVndf(v_local, alpha, u);
  const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
  const float voh = dot(v, h);
  const float3 l = 2 * voh * h - v;
  const float nol = dot(s.normal, l);
  float4 value = 0;
  float hit = kNoHit;
  if (nol > 0) {
    const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
    value.w = w;
    if (dot(l, s.geometric) > 0) {
      float first_t;
      float3 first_normal;
      float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                               Characters() ? 0xFFu : kStatic, !single_sky_out, 0, 0, false, emissive_cap);
      if (first_t >= 0 || !single_sky_out) rad = ThroughMist(ray_origin, l, MistWay(first_t, 0), rad, state);
      value.rgb = w * rad;
      if (single_sky_out && first_t < 0) value.w = -w;
      if (first_t >= 0) hit = first_t;
    } else {
      hit = 0;  // below geometric surface: self-occluded at t = 0
    }
  }
#endif
  StoreSample(id.xy, value);
  WorkBuf.Store(HitAt() + ReflectIndex(id.xy) * 4, asuint(hit));
}

#elif REFLECT_RR_CHAR

static const uint kRayGroupsWide = 1024;

[numthreads(64, 1, 1)] void ReflectRrChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * kRayGroupsWide + group.x) * 64 + lane;
  const uint max_pixels = ReflectPixels();
  const uint c_multi = min(WorkBuf.Load(kCountAt), max_pixels);
  const uint c_single = WorkBuf.Load(kCountAt + 8);
  if (i >= min(c_multi + c_single, max_pixels)) return;
  const bool is_multi = i < c_multi;
  const uint slot = is_multi ? i : (max_pixels - 1u - (i - c_multi));
  const uint packed = WorkBuf.Load(kListAt + slot * 4);
  const uint2 offset = uint2(packed & 0x7FFFu, packed >> 16);
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(offset, s, roughness, v, nov)) return;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const uint frame = rays_and_frame >> 16;
  const uint char_rays = rays_and_frame & 15u, reach_code = (rays_and_frame >> 4) & 7u;
  const uint rays = is_multi ? max(char_rays, 1u) : 1u;
#if SHARED_GLOSSY
  uint model;
  const float f0 = ReflectF0(offset, model);
  const bool moving = (packed & 0x8000u) == 0;
  NoteMarks(GBufferB.Load(int3(pixel, 0)).a, moving);
  const float cap = ReflectEmissiveCap(alpha, model, moving);
  const uint mask = Characters() ? kStatic | kDynamic : kStatic;
  float hit;
  float4 value = GlossySample(s, RoomOfReflection(s, roughness), pixel, frame, v, nov, f0, roughness, alpha, mask,
                              moving ? rays : hits, cap, SkyToComposite(), false, false, hit);
  value = all(isfinite(value)) ? clamp(value, -60000, 60000) : 0;
  const uint idx = ReflectIndex(offset);
  const uint2 sample = uint2(f32tof16(value.x) | (f32tof16(value.y) << 16),
                             f32tof16(value.z) | (f32tof16(value.w) << 16));
  WorkBuf.Store2(FrameAt() + idx * 8, sample);
  const bool held = is_multi && model != kGameEye;
  if (held) WorkBuf.Store2(TracedAt() + idx * 8, sample);
  WorkBuf.Store(HitAt() + idx * 4, asuint(hit) | (held ? 0x80000000u : 0u));
#else
  const float reach = CharacterReach(reach_code, is_multi);
  // Build 57 (glossy_form 0, session 89): the glossy and metal parts all the way while their surface holds still (Ray
  // Reconstruction keeps its history there: the sword's glints, build 56), build 55's form as it moves on its own (the
  // sword swinging as Cloud runs, where the traced rays' long-tailed noise showed as crumpled foil: the reach, the
  // cascades past it, hit distance 0), the two blended by its motion held (HeldMotion, build 58).
  const uint form = GlossyForm();
  float moving = 0;
  if (is_multi && reach_code > 0 && (form == 0 || form == 3)) moving = HeldMotion(offset, s.surface, frame);
  const float moving_reach = reach_code > 0 ? 25.0 * float(1u << (reach_code - 1)) : 0;
  const bool single_sky_out = SkyToComposite() && rays == 1 && reach == 0 && moving == 0;
  const float3 sky = BounceSky();
  uint model = 0;
  const float f0 = ReflectF0(offset, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, true);
  const float3 ray_origin = SafeRayOrigin(s);
  const float3 v_local = float3(dot(v, s.tangent), dot(v, s.bitangent), nov);
  float3 sum_rgb = 0;
  float sum_w = 0, hit_sum = 0, hit_w = 0;
  bool single_missed_sky = false;
  // When a glossy/metallic character part is actively moving (running/turning), blend smoothly into the noise-free
  // DDGI cascade irradiance along the specular dominant direction (same as Along) instead of tracing noisy short-reach
  // GGX rays that produce crumpled-foil streaks on Cloud's sword under weak DLSS-RR history.
  float3 smooth_far = 0;
  if (moving > 0) smooth_far = LobeFarField(s, v, alpha);
  [loop] for (uint r = 0; r < rays; ++r) {
    uint state = Hash(pixel.x * 0x8DA6B343u ^
                      Hash(pixel.y * 0xD8163841u ^ Hash(frame * 0xCB1AB31Fu ^ (0x7E1Fu + r * 0x9E3779B9u))));
    const float2 u = float2(Random(state), Random(state));
    const float3 h_local = SampleGgxVndf(v_local, alpha, u);
    const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
    const float voh = dot(v, h);
    const float3 l = 2 * voh * h - v;
    const float nol = dot(s.normal, l);
    if (nol > 0) {
      const float w = GgxSampleWeight(f0, alpha, nov, nol, voh).x;
      sum_w += w;
      if (moving >= 1) {
        sum_rgb += w * smooth_far;
        hit_w += w;
      } else if (dot(l, s.geometric) > 0) {
        float first_t = -1;
        float3 first_normal;
        float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                                 Characters() ? 0xFFu : kStatic, !single_sky_out, reach, 0, is_multi, emissive_cap);
        if (first_t >= 0 || !single_sky_out) rad = ThroughMist(ray_origin, l, MistWay(first_t, reach), rad, state);
        if (moving > 0) rad = lerp(rad, smooth_far, moving);
        sum_rgb += w * rad;
        if (single_sky_out && first_t < 0) single_missed_sky = true;
        if (first_t >= 0) {
          hit_sum += w * first_t;
          hit_w += w;
        }
      } else {
        hit_w += w;
      }
    }
  }
  float hit = kNoHit;
  if (reach > 0 || moving >= 0.5)
    hit = 0;
  else if (hit_w > 0)
    hit = hit_sum / hit_w;
  const float inv = 1.0 / float(rays);
  float4 value = float4(sum_rgb * inv, sum_w * inv);
  if (single_missed_sky) value.w = -value.w;
  // glossy_form 3: the glossy and metal parts white where they take build 55's form at all (their motion held; their
  // reflection the sky's level), black where they are traced all the way.
  if (form == 3 && is_multi) value.rgb = value.w * moving * max(max(sky.x, sky.y), sky.z);
  StoreSample(offset, value);
  WorkBuf.Store(HitAt() + ReflectIndex(offset) * 4, asuint(hit));
#endif
}

#elif REFLECT_HOLD

// The path-traced form's glossy parts held (2026-12-09; the user's session: "sparkly noise on Cloud's sword"). Path
// tracing (path_indirect.hlsl, PathIndirectSpec) traces the characters' glossy and metal parts all the way at
// SampleGI's dispatch, where the game's motion vectors are not bound yet: build 56's form, which showed as crumpled
// foil while Cloud runs (session 89: rare bright rays, which Ray Reconstruction averages over its history on a part
// that holds still and cannot on one whose reflection turns every frame) and which builds 57-59 cured in the RR form
// (HeldMotion); the path-traced form had lost that. This pass gives it back, at the composite's dispatch before the
// resolve (reflections.cpp, RecordResolve, Settings::held): a thread a pixel of the view rect; where PathIndirectSpec
// marked the pixel a character's glossy part (its hit distance's sign), the part's motion held blends the pixel's
// sample (pre-normalized: R, and w 1 or -(2 + the share of its weight that reached the sky, which the composite
// fills)) into the mean kept for its surface (below), and from a hold of 0.5 its hit distance is 0 (Ray
// Reconstruction then follows the part's own motion vectors), as ReflectRrChar's.
// - The mean, not the cascades' light as in the RR form (LobeFarField): a cosine-wide average is not the lobe's, and
//   at the bar (capture 8760) it made Cloud's metal 2.4 times as bright as traced the moment he ran.
// - Over the neighbours on its surface (HeldMean) and over the frames (kHeldShare; the mean goes where the part's
//   surface goes, by the game's motion vectors as the hold itself). The neighbours alone are not enough: 81 of them
//   still leave a twentieth of the light coming and going in patches, which Ray Reconstruction with a short history
//   shows as it showed the foil (offline, its history reset every 2 frames: 0.029 of the light in patches traced,
//   0.028 with the neighbours' mean, 0.006 with the frames' too, 0.001 with the cascades' light).
// - For every marked pixel in every frame, moving or not: a part that starts to move has its mean, and the pass costs
//   the same before and after (a quarter of the neighbours a frame once the mean has settled, kHeldSettled).
// - The glossy light is long-tailed (the ship's hall: a third of it in rays over 4 times the mean, a fifteenth in rays
//   over 64 times), so a frame's three brightest rays count only up to a bound that grows with the rays the mean
//   holds (HeldMean: what a clipped mean's bias and variance balance at), and a mean of 16 frames trails a light that
//   changes within them, so it steps with the light's level where the neighbours' mean without those rays shows one
//   (HeldMean; a blade turned to a window was grey for eight frames beside its traced squares).
// GlossyForm 1 holds every such pixel, 2 none (all the way), 3 shows the hold: white where held, black where traced.
// The paired test in play (Settings::held_test): the hold is shown on one colour of squares only, kHeldSquares of
// them across the view (1: the squares whose column and row add up even, 2: the others, 3: none), and the rest stays
// traced all the way as with form 2, the means kept everywhere as ever. A film then holds both forms in every frame,
// on the same part in the same light (tools/film.py --squares), whatever the route. Plus 4: the means do not step
// with the light's level (the step's own test: the same film with and without, from the same place).
static const int kHeldReach = 4;              // the neighbours: 9 x 9 pixels in a mean's first frames,
static const int kHeldSettledReach = 8;       // then every other one of 17 x 17
static const float kHeldNormal = 0.9;         // on its surface: their normals within 26 degrees of the pixel's,
static const float kHeldPlane = 3;            // and within 3 cm and half a percent of the distance of its plane
static const float kHeldPlaneShare = 0.005;
static const float kHeldTail = 8;             // the rare bright rays: a ray counts up to this many times the mean
                                              // kept, times the square root of the rays in that mean,
static const float kHeldPass = 0.005;         // and this share of itself past that (a light that comes on)
static const float kHeldTrimFrom = 8;         // (the others' mean: where there are this many neighbours to go by)
static const float kHeldShare = 1.0 / 16;     // a frame's share of the mean kept, once it holds 16 frames,
static const float kHeldShareFast = 1.0 / 4;  // and up to this where its light trends (HeldShare):
static const float kHeldTrendShare = 1.0 / 4; // the trend, a mean over the last frames (about four) of the others'
static const float kHeldTrendSure = 1.134;    // departure from the one kept, in units of this many times their
static const float kHeldTrendLeast = 0.02;    // standard error (at least this share of their level): steady light
static const float kHeldTrendMost = 4;        // gives it a third of one at one standard deviation; one frame counts up
static const float kHeldTrendScale = 32;      // to 4 units (in the hold's word: its top byte, signed, x 32)
static const float kHeldSkyMax = 4.0;         // the most of the sky's share (a sample's weight) a mean keeps
static const float kHeldChange = 0.25;        // the light's level changed: the others' mean differs from the one kept
static const float kHeldChangeNoise = 3;      // by this share of it, and by this many times its own noise
static const float kHeldStepFrom = 40;        // (where there are this many neighbours: the three brightest few of them)
static const uint kHeldSettled = 4;           // frames in a mean before its pixel takes the wider quarter
static const uint kHeldSquares = 30;          // the paired test's squares across the view (128 pixels each at 3840)

// The mean of the traced samples (TracedAt) of the characters' glossy pixels round `offset` that lie on its surface:
// R, and the share of the weight that reached the sky. False where none holds a sample. `reach`, `step`: every
// `step`th column and row within `reach` pixels (2: this frame's quarter of them). `kept`: the luminance of the mean
// kept for the pixel (below 0: none), into which this mean goes with the share `frame_share`. `others`: the
// luminance of the neighbours' mean without the three brightest (below 0: too few neighbours), and `kept_others` the
// one kept (below 0: none to go by). `scale`, `rise`, `moved`: the step the mean kept takes with the light's level
// before this frame goes in (below): times `scale` plus `rise`; the others' mean kept plus `moved`.
bool HeldMean(uint2 offset, uint frame, int reach, int step, float kept, float kept_others, float frame_share,
              out float3 mean, out float sky_share, out float others, out float others_noise, out float moved,
              out float scale, out float3 rise) {
  const int2 rect = int2(RectSize()), rect_min = int2(ViewRows[FF7RT_ROW_RECT_MIN].xy);
  const int2 pixel = rect_min + int2(offset);
  const float3 surface = SurfaceAt(pixel, Depth.Load(int3(pixel, 0)));
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  const float plane =
      kHeldPlane + kHeldPlaneShare * length(ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface);
  // The frame's quarter: every other column and row of the view rect, turning with the frame. The same pixels for
  // every thread, so neighbours' means share their rays (no grain of the means' own), and four frames take every ray.
  const int2 phase = step == 2 ? int2((offset.x ^ frame) & 1u, (offset.y ^ (frame >> 1)) & 1u) : int2(0, 0);
  float3 sum = 0, top0 = 0, top1 = 0, top2 = 0;  // the three brightest, by their luminance l0 >= l1 >= l2
  float l0 = -1, l1 = -1, l2 = -1, sky = 0, n = 0, squares = 0;
  [loop] for (int dy = -reach + phase.y; dy <= reach - phase.y; dy += step) {
    [loop] for (int dx = -reach + phase.x; dx <= reach - phase.x; dx += step) {
      const int2 q = int2(offset) + int2(dx, dy);
      if (any(q < 0) || any(q >= rect)) continue;
      const uint qi = uint(q.y * rect.x + q.x);
      if ((WorkBuf.Load(HitAt() + qi * 4) >> 31) == 0) continue;
      const int2 qp = rect_min + q;
      if (abs(dot(SurfaceAt(qp, Depth.Load(int3(qp, 0))) - surface, normal)) > plane) continue;
      if (dot(normalize(GBufferA.Load(int3(qp, 0)).xyz * 2 - 1), normal) < kHeldNormal) continue;
      const uint2 s2 = WorkBuf.Load2(TracedAt() + qi * 8);
      const float w = f16tof32(s2.y >> 16);
      if (w == 0) continue;  // no direction above its surface
      const float3 rgb = float3(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y));
      const float l = Luminance(rgb);
      sum += rgb;
      squares += l * l;
      sky += w <= -1.5 ? clamp(-(w + 2), 0, kHeldSkyMax) : 0;
      n += 1;
      if (l > l0) {
        top2 = top1, l2 = l1, top1 = top0, l1 = l0, top0 = rgb, l0 = l;
      } else if (l > l1) {
        top2 = top1, l2 = l1, top1 = rgb, l1 = l;
      } else if (l > l2) {
        top2 = rgb, l2 = l;
      }
    }
  }
  mean = 0;
  sky_share = 0;
  others = -1;
  others_noise = 0;
  moved = 0;
  scale = 1;
  rise = 0;
  if (n == 0) return false;
  sky_share = sky / n;
  const float3 rest = max(sum - top0 - top1 - top2, 0);
  const float level_others = n >= kHeldTrimFrom ? Luminance(rest) / (n - 3) : -1;
  // others_noise: the standard error of the others' mean, from their spread
  if (n >= kHeldStepFrom) {
    others = level_others;
    const float spread = max((squares - l0 * l0 - l1 * l1 - l2 * l2) / (n - 3) - others * others, 0);
    others_noise = sqrt(spread / (n - 3));
  }
  // The light's level. A mean over 16 frames trails a light that changes within them: a blade that turns to a window
  // reflects several times the light a quarter second on, and the paired squares film of 2026-12-09 showed the held
  // squares grey beside white traced ones for the eight frames after such a turn. The others' mean is the measure:
  // without the rare rays it keeps within a few percent of itself from frame to frame (40 to 80 rays, kHeldStepFrom:
  // on small facets it comes and goes with which rays are among the three), so where it leaves the one kept by more
  // than kHeldChange of that and kHeldChangeNoise times its own noise, the light changed, and the mean kept steps
  // with it, by the whole difference from twice that: the others' rise in their colour, or less their fall in its
  // own. The rare rays' light is left as it is: it is other sources' as often as not, the frames bring what it has
  // become, and a step by the two means' ratio overshot on the way up (a ratio kept in a darker place). The steps
  // are the same share of the difference up and down, in light, so that they undo each other (by the ratio, part of
  // the way, the steps down were the larger, and the running blade's means held 3% less light, the ledger). The
  // noise that the mean has averaged away stays averaged, which a mean started anew would not give (its first
  // frames are the neighbours alone: the patches of the pass's note above).
  if (others >= 0 && kept_others >= 0) {
    const float sure = max(max(kHeldChange * kept_others, kHeldChangeNoise * others_noise), 1e-12);
    const float differ = others - kept_others;
    moved = saturate(abs(differ) / sure - 1) * differ;
    if (moved > 0) {
      rise = rest * (moved / max(Luminance(rest), 1e-9));
    } else if (moved < 0 && kept > 0) {
      scale = saturate(1 + moved / kept);
    }
  }
  if (kept >= 0) kept = kept * scale + Luminance(rise);
  // The rare bright rays (a far lamp that one ray in thousands finds: a blotch over every pixel that counts the ray
  // in, which takes the mean's 16 frames to fade). The rays' light is long-tailed (the log's "Glossy light"; the
  // ship's hall of 2026-12-09: 37% of it in rays over 4 times their mean, 20% over 16 times, 7% over 64 times), so
  // a bound costs light: a clipped mean's best bound grows with the square root of the rays in the mean, n /
  // frame_share of them here (some 1,150 inside a part, where a ray then counts up to 270 times the mean and adds
  // a quarter to it at most; 16 on a lone pixel). In that hall the means so bounded hold 2.4% less light than
  // unbounded ones (at half the bound 3.7%), which hold what the rays do. Against the mean kept, or the others'
  // mean this frame where that is more (a light that comes on, a part that turns to a window: the others see it
  // too). Only the three brightest are held to it: more neighbours that bright in one frame are no rare rays.
  // This pass's first bound (the three brightest of a quarter of 9 x 9 neighbours at 4 times the others' mean)
  // took a lamp's or a window's light off the part wherever fewer than a fifth of the rays found it: the paired
  // squares film of 2026-12-09 showed the held squares of Cloud's blade dark beside the traced ones, whose light
  // those rays are.
  const float level = max(kept, level_others);
  if (level < 0) {
    mean = sum / n;
    return true;
  }
  const float bound = kHeldTail * sqrt(n / frame_share) * level;
  const float3 counted = saturate(bound / max(float3(l0, l1, l2), 1e-9) + kHeldPass);
  mean = (rest + top0 * counted.x + top1 * counted.y + top2 * counted.z) / n;
  return true;
}

// The hold's light into the frame's counts (kMotionLight; the log's "Glossy light", reflections.hpp, LightSums): a
// pixel's own traced sample by its luminance against the mean kept for it before this frame (bin 0: none kept yet;
// then up to 4 times it, 16, 64, 256, 1024, and more), the pixels and their light a bin; then the means' light after
// the frame and their change over it. Light pre-exposed, in 1/1024ths, a sample counting up to 1024.
static const uint kLightBins = 7;
uint LightCount(float l) { return uint(round(min(l * pre_exposure, 1024.0) * 1024.0)); }
void CountLight(bool known, float traced, float before, float after) {
  const float ratio = traced / max(before, 1e-12);
  const uint bin =
      !known ? 0 : ratio <= 4 ? 1 : ratio <= 16 ? 2 : ratio <= 64 ? 3 : ratio <= 256 ? 4 : ratio <= 1024 ? 5 : 6;
  const uint light = LightCount(traced);
  bool counted = false;
  [loop] while (!counted) {
    const uint first = WaveReadLaneFirst(bin);
    if (bin == first) {
      const uint n = WaveActiveCountBits(true), sum = WaveActiveSum(light);
      if (WaveIsFirstLane()) {
        WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + first * 2) * 4, n);
        WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + first * 2 + 1) * 4, sum);
      }
      counted = true;
    }
  }
  const uint kept = WaveActiveSum(LightCount(after));
  const uint change = WaveActiveSum(known ? LightCount(abs(after - before)) : 0u);
  if (WaveIsFirstLane()) {
    WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + kLightBins * 2) * 4, kept);
    WorkBuf.InterlockedAdd(kMotionAt + (kMotionLight + kLightBins * 2 + 1) * 4, change);
  }
}

// A frame's share of the mean kept with `frames` in it: their plain mean while it holds fewer than 1 / kHeldShare,
// then kHeldShare; where its light trends, more, up to kHeldShareFast (`trend`, the others' departure from the mean
// kept over the last frames: 1 at the level noise alone reaches a third of the time; the share x trend squared). A
// mean of 16 frames trails a light that changes within them: through a fast turn the blade's reflection came a
// quarter second late (session 111's paired squares film), the level's step above taking a departure of a quarter.
float HeldShare(uint frames, float trend) {
  const float t = abs(trend);
  return max(1.0 / (frames + 1), min(kHeldShareFast, kHeldShare * max(t * t, 1.0)));
}

[numthreads(8, 8, 1)] void ReflectHold(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !Worked()) return;
  const uint idx = ReflectIndex(id.xy);
  const uint form = GlossyForm(), frame = rays_and_frame >> 16, write = WriteParity();
  if ((WorkBuf.Load(HitAt() + idx * 4) >> 31) == 0 || form == 2) {
    // A frame that starts afresh (the form just switched: the game form's histories lie where the means do, and a
    // pixel's last hold of that form beside them) leaves no word here that the next frame could take for a mean's.
    if (Fresh()) WorkBuf.Store(HoldAt(write) + idx * 4, ((frame + 0x8000u) & 0xFFFFu) << 16);
    return;
  }
  const uint test = (rays_and_frame >> 12) & 3u;  // Settings::held_test's squares
  const bool follows = (rays_and_frame & 0x800u) == 0;  // (its bit 2: the level's step off)
  const bool trends = (rays_and_frame & 0x400u) == 0;   // (its bit 3: the share fixed, as before session 112)
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(id.xy, s, roughness, v, nov)) return;
  uint last_index;
  bool last_fresh;
  // In a frame that starts afresh (a camera cut's first: the add-on's, Settings::fresh) every part starts held, on
  // this frame's neighbours alone: Ray Reconstruction has no history of the traced rays to average yet either.
  const float held_motion = HeldMotion(id.xy, s.surface, frame, Fresh(), last_index, last_fresh);
  const float moving = form == 1 ? 1 : held_motion;
  // The mean kept where the part's surface was last frame (a pixel whose hold's word is fresh has a fresh mean beside
  // it: R, and in the last 16 bits the frames in it and the sky's share), and this frame's neighbours into it: their
  // plain mean while it holds fewer than 1 / kHeldShare frames.
  float3 held = 0;
  float held_sky = 0, held_others = 0, trend = 0;
  uint frames = 0, others_frames = 0;
  if (last_fresh) {
    const uint3 k3 = WorkBuf.Load3(HeldAt(write ^ 1u) + last_index * 12);
    held = float3(f16tof32(k3.x), f16tof32(k3.x >> 16), f16tof32(k3.y));
    held_sky = ((k3.y >> 16) & 0xFFu) * (kHeldSkyMax / 255.0);
    frames = k3.y >> 24;
    held_others = f16tof32(k3.z);
    others_frames = (k3.z >> 16) & 0xFFu;
    trend = trends ? float(int(k3.z) >> 24) / kHeldTrendScale : 0;
  }
  float3 now, rise;
  float now_sky, now_others, others_noise, moved, scale;
  const float before = frames > 0 ? Luminance(held) : -1;
  const bool settled = frames >= kHeldSettled;
  const float share = HeldShare(frames, trend);
  const bool kept_others = settled && others_frames >= kHeldSettled;
  if (HeldMean(id.xy, frame, settled ? kHeldSettledReach : kHeldReach, settled ? 2 : 1, before,
               follows && kept_others ? held_others : -1, share, now, now_sky, now_others, others_noise, moved,
               scale, rise)) {
    // The trend, from this frame's others against the mean of them kept (for the next frame's share).
    if (trends && kept_others && now_others >= 0 && held_others > 0) {
      const float sure = max(kHeldTrendSure * others_noise, kHeldTrendLeast * held_others);
      trend = lerp(trend, clamp((now_others - held_others) / sure, -kHeldTrendMost, kHeldTrendMost), kHeldTrendShare);
    } else {
      trend = 0;
    }
    held = lerp(held * scale + rise, now, share);
    held_sky = lerp(held_sky, now_sky, share);
    frames = min(frames + 1, 255u);
    // The others' mean kept: the same frames' as the mean's while the neighbours are enough to give one.
    if (now_others < 0) {
      others_frames = 0;
    } else {
      held_others = others_frames == 0
                        ? now_others
                        : lerp(held_others + moved, now_others, max(share, 1.0 / (others_frames + 1)));
      others_frames = min(others_frames + 1, 255u);
    }
  }
  WorkBuf.Store3(HeldAt(write) + idx * 12,
                 uint3(f32tof16(min(held.r, 60000)) | (f32tof16(min(held.g, 60000)) << 16),
                       f32tof16(min(held.b, 60000)) | (uint(round(saturate(held_sky / kHeldSkyMax) * 255)) << 16) |
                           (frames << 24),
                       f32tof16(clamp(held_others, 0, 60000)) | (others_frames << 16) |
                           (uint(clamp(int(round(trend * kHeldTrendScale)), -128, 127)) << 24)));
  const uint2 s2 = WorkBuf.Load2(TracedAt() + idx * 8);
  const float3 traced = float3(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y));
  const float w = f16tof32(s2.y >> 16);
  if (w != 0) CountLight(before >= 0, Luminance(traced), before, Luminance(held));
  if (form == 3) {
    const float3 sky = BounceSky();
    StoreSample(id.xy, float4((moving * max(max(sky.x, sky.y), sky.z)).xxx, 1));
    return;
  }
  if (!(moving > 0) || frames == 0) return;  // (no sample round it yet: the pixel keeps its own)
  if (test != 0) {
    const uint2 square = id.xy * kHeldSquares / rect.x;
    if (((square.x ^ square.y) & 1u) != test - 1u) return;
  }
  const float traced_sky = w <= -1.5 ? clamp(-(w + 2), 0, kHeldSkyMax) : 0;
  const float sky_share = lerp(traced_sky, held_sky, moving);
  StoreSample(id.xy, float4(lerp(traced, held, moving), sky_share > 0 ? -(2 + sky_share) : 1));
  // 0 cm, its mark kept: the neighbours' threads still count this pixel in.
  if (moving >= 0.5) WorkBuf.Store(HitAt() + idx * 4, 0x80000000u);
}

#elif REFLECT_RR_OUT

#if !ACCUMULATE
RWByteAddressBuffer Output : register(u1);  // the game's SSR texture, half4 a pixel: its own values until we write ours

// What the game reflects at a pixel: its screen-space reflection, and (in alpha) how much of its captures to add to it.
// Its composite takes a mean of the two by their logarithms, so that hardly anything of a bright capture is left where
// the screen's part is black, and hardly anything of a bright thing on the screen that covers little of the pixel. The
// captures' light is not known here. They count by the square of what the screen leaves open, which comes close to that
// mean where the two are about alike. Where the screen's part is out of all proportion to the light round there by the
// bake, brighter or kScreenDark stops darker, the mean is taken with captures as bright as the bake.
static const float kScreenDark = 5;
float4 GameReflection(float4 ssr, uint2 pixel) {
  const float covers = saturate(ssr.a), open = 1 - covers;
  float4 r = float4(max(ssr.rgb, 0) * (1 - open * open), open * open);
  if (!(covers > 0 && covers < 1)) return r;
  const float3 normal = normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu)));
  const DayAt place = DayPlace(SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0))), 0.75 * normal, state);
  if (!DayBaked(place)) return r;
  const float over = log2(max(Luminance(max(ssr.rgb, 0)), 1e-9)) -
                     log2(max(DayLevel(place, normal) * pre_exposure, 1e-9));  // (stops)
  return r * exp2(float4((-open * max(over, 0)).xxx, covers * min(over + kScreenDark, 0)));
}
#endif

// A pixel's reflection for the game's composite: our rays' light and what of the game's captures is to be added to it,
// `alpha` - 2 of them (composite_patch.cpp, PatchSpecular): the sky our rays saw is in those already.
//   A mirror shows what the rays found. The rougher a surface, the more it shows the light round it, as its diffuse
// colour does. So where a room lacks light of its own (fill_light.hlsli, FillShare), that much of the reflection the game
// has there lies under ours here too.
//   A surface that reflects what its diffuse rays found (OwnReflection) shows light on its way, however smooth it is: it
// has the whole of that share here, as hair has.
[numthreads(8, 8, 1)] void ReflectRrOut(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect)) return;
  const uint idx = ReflectIndex(id.xy);
  const bool worked = Worked();
#if !ACCUMULATE
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  float theirs = 0.0, level = 1.0;  // how much of the game's own lies under ours, and what the player lifts both by
  bool capture_only = false, game_only = false;
  const uint hit_word = worked ? WorkBuf.Load(HitAt() + idx * 4) : asuint(kNoHit);
  if (worked && SkyToComposite()) {
    const float4 b = GBufferB.Load(int3(pixel, 0));
    const uint model = uint(round(saturate(b.a) * 255)) & 15u;
    const uint test = SquareTest(probe_flags >> kCaptureTestsShift, pixel) & 6u;
    const float roughness = GameRoughness(b.b, model);
    const uint tier = WorkBuf.Load(kWorkedAt) >> 8;  // (path_indirect.hlsl's, and 1; 0: rays of its own for each)
    const bool shares = model == kGameHair ||
                        (tier != 0 && !OwnReflection(model, GameMetallic(b.r, model), roughness, tier - 1));
    const float broad = shares ? 1.0 : BroadLobe(roughness);
    // (Test 6: a mirror too has the artists' share of the reflection the game has there.)
    theirs = test == 6 ? 1.0 : broad;
    if (!(FillLeast() > 0)) theirs = 0;
    else if (theirs > 0 && tier != 0)  // (path_indirect.hlsl, KeepRoom)
      theirs *= FillShare(RoomOfWord(WorkBuf.Load(kListAt + idx * 4)));
    else if (theirs > 0)
      theirs *= FillShare(RoomRound(SurfaceAt(int2(pixel), Depth.Load(int3(pixel, 0))),
                                    normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1)));
    game_only = test == 2;
    // (What a mirror shows is lifted already where it stands: SeenLight.)
    level = exp2(broad * log2(max(BouncedLevel(), 1e-3)));
    capture_only = test == 4;
  }
  const uint hit_pitch = rays_and_frame & 0xFFFFu;
  if (hit_pitch != 0) {
    const uint hit_at = (((out_pitch & 0xFFFFu) * (out_pitch >> 16) * 8 + 511) & ~511u);
    // Its sign is the path-traced form's mark of a character's glossy part (ReflectHold), no part of the distance.
    const float hit = worked && !game_only && !capture_only ? abs(asfloat(hit_word)) : kNoHit;
    if (pixel.x < hit_pitch && pixel.y < (out_pitch >> 16))
      Output.Store(hit_at + (pixel.y * hit_pitch + pixel.x) * 4, asuint(hit));
  }
  if (worked && (WorkBuf.Load(kWorkedAt) & 2u) != 0) {  // a picture of path_indirect.hlsl's alone: none of either
    if (pixel.x < (out_pitch & 0xFFFFu) && pixel.y < (out_pitch >> 16))
      Output.Store2((pixel.y * (out_pitch & 0xFFFFu) + pixel.x) * 8, uint2(0, f32tof16(2.0) << 16));
    return;
  }
  if (game_only) return;
#endif
  if (!worked) return;
  const uint2 s2 = WorkBuf.Load2(FrameAt() + idx * 8);
  const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
  const float w = abs(sample.w);
  if (!(w > 0)) return;
#if ACCUMULATE
  AddReflection(id.xy, sample.w <= -1.5 ? float4(sample.rgb, 1.0) : float4(sample.rgb, w));
#else
  // sample.w <= -1.5: pre-normalized PathIndirect sample carrying exact fractional sky cubemap weight -(sample.w + 2).
  const bool frac_sky = sample.w <= -1.5;
  const float3 r = frac_sky ? sample.rgb : (sample.rgb / w);
  const float f = frac_sky ? max(0.0, -(sample.w + 2.0)) : (sample.w < 0 ? 1.0 : 0.0);
  const uint pitch = out_pitch & 0xFFFFu, rows = out_pitch >> 16;
  if (!all(isfinite(r)) || pixel.x >= pitch || pixel.y >= rows) return;
  const uint at = (pixel.y * pitch + pixel.x) * 8;
  float4 ours = float4(max(r, 0) * pre_exposure, SkyToComposite() ? f : 0.0);  // the light, and of the captures
  if (theirs > 0) {
    const uint2 game = Output.Load2(at);
    const float4 ssr = float4(f16tof32(game.x), f16tof32(game.x >> 16), f16tof32(game.y), f16tof32(game.y >> 16));
    ours += theirs * GameReflection(ssr, pixel);
  }
  ours *= level;
  if (capture_only) ours = float4(0, 0, 0, 1);
  Output.Store2(at, uint2(f32tof16(min(ours.r, 60000)) | (f32tof16(min(ours.g, 60000)) << 16),
                          f32tof16(min(ours.b, 60000)) | (f32tof16(2 + ours.a) << 16)));
#endif
}

#else  // REFLECT_REMEMBER

[numthreads(1, 1, 1)] void Remember() { RememberView(kPrevAt, Worked()); }

#endif
#endif
