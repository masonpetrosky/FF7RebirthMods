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
      value.rgb = value.w * GatherRay(SafeRayOrigin(s), 0, l, REFLECT_HITS, asfloat(SkyLevelIn.Load3(0)), state);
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
  const float a = roughness * roughness;
  const float3 mirror = 2 * dot(v, s.normal) * s.normal - v;
  const float3 dominant = normalize(lerp(s.normal, mirror, (1 - a) * (sqrt(1 - a) + a)));
  const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
  float3 irradiance = 0;
  ProbesIrradiance(s.surface - pre, dominant, v, s.geometric, irradiance);  // already over pi
  AddReflection(id.xy, float4(irradiance, 1));
}

#elif REFLECT_BEGIN || REFLECT_CLASSIFY || REFLECT_RAYS || REFLECT_ACCUMULATE || REFLECT_FILTER || REFLECT_REMEMBER || \
    REFLECT_RR || REFLECT_RR_CHAR || REFLECT_RR_OUT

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
// The u9 buffer (ScreenProbes' register; the reflections' own bound there): the list's count and the frame's verdict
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
static const uint kCountAt = 0, kWorkedAt = 4, kPrevAt = 16, kMotionAt = kPrevAt + 128, kListAt = kMotionAt + 144;
// The glossy parts' own motion this frame (build 59; the log's, GlossyMotionLog), 36 words at kMotionAt: the pixels by
// their own motion in bins of 0.25 render pixels (words 0-31, the last 7.75 and more); those whose hold is 0.5 or more
// (32, hit distance 0); the sum of their forms' share of build 55's, 256 the whole (33); those without the last view
// (34); and 65536 plus the frame's low 16 bits (35, Begin's).
static const uint kMotionBins = 32, kMotionHeld = 32, kMotionHeldSum = 33, kMotionUnkept = 34, kMotionFrame = 35;
static const uint kTraced = 1u << 16;  // in a history's third word: the pixel traces this frame
static const float kYoungRays = 2;     // a history holding fewer rays traces every frame

uint2 RectSize() { return uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy); }
uint ReflectPixels() { return RectSize().x * RectSize().y; }
uint FrameAt() { return kListAt + ReflectPixels() * 4; }
uint HistoryAt(uint parity) { return FrameAt() + ReflectPixels() * (8 + parity * 16); }
// Each traced pixel's first hit distance this frame (cm; 65504 where the first ray met the sky or no ray went): the
// specular hit distance Ray Reconstruction takes ("Every effect as NVIDIA intends", docs/plan.md, stage 6), after the
// two histories.
uint HitAt() { return FrameAt() + ReflectPixels() * 40; }
static const float kNoHit = 65504;  // NVIDIA's guide: FP16's largest at the sky
uint ReflectIndex(uint2 offset) { return offset.y * RectSize().x + offset.x; }
// The history this frame writes: the one Remember did not mark as written last.
uint WriteParity() { return (ScreenProbes.Load(kPrevAt + 96) & 1) ^ 1; }
bool Fresh() { return (samples_pitch & (1u << 26)) != 0; }
bool Worked() { return ScreenProbes.Load(kWorkedAt) != 0; }  // Begin's verdict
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
  ScreenProbes.Store2(FrameAt() + ReflectIndex(offset) * 8,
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
      const float metallic = GBufferB.Load(int3(pixel, 0)).r;
      const bool glossy = metallic > 0.25 || roughness < 0.5;
      if (char_rays > 0 && glossy) rays = char_rays;
      reach = CharacterReach(reach_code, glossy);
    }
  }
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const bool sky_out = SkyToComposite();
  const bool single_sky_out = sky_out && rays == 1 && reach == 0;
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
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
        const float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                                       Characters() ? 0xFFu : kStatic, !single_sky_out, reach, 0, true,
                                       emissive_cap);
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

#if REFLECT_BEGIN

[numthreads(1, 1, 1)] void Begin() {
  ScreenProbes.Store4(kCountAt, uint4(0, ProbesWork() ? 1 : 0, 0, 0));
  [unroll] for (uint i = 0; i < 8; ++i) ScreenProbes.Store4(kMotionAt + i * 16, uint4(0, 0, 0, 0));
  ScreenProbes.Store4(kMotionAt + 128, uint4(0, 0, 0, 0x10000u | (rays_and_frame >> 16)));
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
    const History g = UnpackHistory(ScreenProbes.Load4(read_at + (q.y * rect.x + q.x) * 16));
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
  const float3 last_camera = asfloat(ScreenProbes.Load3(kPrevAt + 80));
  const float3 last_v = normalize(last_camera - (world + asfloat(ScreenProbes.Load3(kPrevAt + 64))));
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
      ScreenProbes.Store4(write_at, uint4(0, 0, f32tof16(-1.0), 0));  // the sky
    } else {
      const float3 surface = SurfaceAt(int2(pixel), device_z);
      const float3 to_camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz - surface;
      const float distance = length(to_camera);
      const float3 v = to_camera / max(distance, 1e-3);
      const float4 b = GBufferB.Load(int3(pixel, 0));
      const uint model = uint(round(saturate(b.a) * 255)) & 15u;
      const float roughness = GameRoughness(b.b, model);
      // The shading normal as SurfaceRaysAt takes it (hair's toward the camera; a back face's, its viewer's side).
      float3 n = model == kHair ? v : normalize(GBufferA.Load(int3(pixel, 0)).xyz * 2 - 1);
      if (dot(n, v) < 0) n = -n;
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
      ScreenProbes.Store4(write_at, PackHistory(h, state));
    }
  }
  // Appended a wave at a time: one atomic a wave.
  const uint lanes = WaveActiveCountBits(traces), before = WavePrefixCountBits(traces);
  uint base = 0;
  if (WaveIsFirstLane() && lanes > 0) ScreenProbes.InterlockedAdd(kCountAt, lanes, base);
  base = WaveReadLaneFirst(base);
  if (traces) ScreenProbes.Store(kListAt + (base + before) * 4, id.x | (id.y << 16));
}

#elif REFLECT_RAYS

// A thread a listed pixel, the groups in rows of kRayGroupsWide (src/reflections.cpp: a dispatch takes at most 65535
// groups a side, and 4K's pixels are 129,600 groups of 64).
static const uint kRayGroupsWide = 1024;

[numthreads(64, 1, 1)] void ListRays(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * kRayGroupsWide + group.x) * 64 + lane;
  if (i >= min(ScreenProbes.Load(kCountAt), ReflectPixels())) return;
  const uint packed = ScreenProbes.Load(kListAt + i * 4);
  const uint2 offset = uint2(packed & 0xFFFFu, packed >> 16);
  float hit;
  StoreSample(offset, ReflectRay(offset, hit));
  ScreenProbes.Store(HitAt() + ReflectIndex(offset) * 4, asuint(hit));
}

#elif REFLECT_ACCUMULATE

[numthreads(8, 8, 1)] void Accumulate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !Worked()) return;
  const uint at = HistoryAt(WriteParity()) + ReflectIndex(id.xy) * 16;
  History h = UnpackHistory(ScreenProbes.Load4(at));
  if (!(h.distance > 0) || !h.traced) return;  // the sky, or no ray this frame
  const uint2 s2 = ScreenProbes.Load2(FrameAt() + ReflectIndex(id.xy) * 8);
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
  ScreenProbes.Store4(at, PackHistory(h, state));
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
  const History h = UnpackHistory(ScreenProbes.Load4(read_at + ReflectIndex(id.xy) * 16));
#if !ACCUMULATE
  // The RR form: the specular hit distance (rays_and_frame's low 16 bits the rows' pitch in floats, 0: none), a float
  // a pixel in rows after the SSR texture's (512-byte aligned), which RecordResolve copies into its R32_FLOAT texture
  // for Ray Reconstruction: this frame's first hit distance where the pixel traced, kNoHit at the sky and elsewhere.
  const uint hit_pitch = rays_and_frame & 0xFFFFu;
  if (hit_pitch != 0) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const uint hit_at = (((out_pitch & 0xFFFFu) * (out_pitch >> 16) * 8 + 511) & ~511u);
    const float hit = Worked() && h.distance > 0 && h.traced ? asfloat(ScreenProbes.Load(HitAt() + ReflectIndex(id.xy) * 4))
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
      const History g = UnpackHistory(ScreenProbes.Load4(read_at + ReflectIndex(uint2(q)) * 16));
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
      ScreenProbes.Store(HitAt() + idx * 4, asuint(kNoHit));
    } else {
      const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
      const float4 gb_b = GBufferB.Load(int3(pixel, 0));
      const uint model = uint(round(saturate(gb_b.a) * 255)) & 15u;
      if (model == kGameHair) {
        // Hair stores strand tangent (not surface normal) in GBufferA and has GameRoughness=0.48 (<0.5); skip GGX
        // specular tracing (matching PathIndirect) so full-reach sky rays don't cause dancing white/blue hair sparkles.
        StoreSample(id.xy, float4(0, 0, 0, 1));
        ScreenProbes.Store(HitAt() + idx * 4, asuint(kNoHit));
      } else {
        bool defer = false;
        if (split && IsCharacterSurface(s.surface)) {
          defer = true;
          const float metallic = gb_b.r;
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
    if (WaveIsFirstLane() && m_lanes > 0) ScreenProbes.InterlockedAdd(kCountAt, m_lanes, m_base);
    m_base = WaveReadLaneFirst(m_base);
    if (defer_multi) ScreenProbes.Store(kListAt + (m_base + m_before) * 4, id.x | (id.y << 16));
    const uint s_lanes = WaveActiveCountBits(defer_single), s_before = WavePrefixCountBits(defer_single);
    uint s_base = 0;
    if (WaveIsFirstLane() && s_lanes > 0) ScreenProbes.InterlockedAdd(kCountAt + 8, s_lanes, s_base);
    s_base = WaveReadLaneFirst(s_base);
    if (defer_single) {
      const uint max_pixels = rect.x * rect.y;
      ScreenProbes.Store(kListAt + (max_pixels - 1u - (s_base + s_before)) * 4, id.x | (id.y << 16));
    }
  }
  if (!trace_here) return;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint frame = rays_and_frame >> 16;
  const bool single_sky_out = SkyToComposite();
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
  uint model = 0;
  const float f0 = ReflectF0(id.xy, model);
  const float emissive_cap = ReflectEmissiveCap(alpha, model, false);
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
      const float3 rad = GatherRayAt(ray_origin, 0, l, hits, sky, state, first_t, first_normal,
                                     Characters() ? 0xFFu : kStatic, !single_sky_out, 0, 0, false,
                                     emissive_cap);
      value.rgb = w * rad;
      if (single_sky_out && first_t < 0) value.w = -w;
      if (first_t >= 0) hit = first_t;
    } else {
      hit = 0;  // below geometric surface: self-occluded at t = 0
    }
  }
  StoreSample(id.xy, value);
  ScreenProbes.Store(HitAt() + ReflectIndex(id.xy) * 4, asuint(hit));
}

#elif REFLECT_RR_CHAR

static const uint kRayGroupsWide = 1024;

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
  const uint bin = kept ? min(uint(own * 4), kMotionBins - 1) : kMotionUnkept;
  bool counted = false;
  [loop] while (!counted) {
    const uint first = WaveReadLaneFirst(bin);
    if (bin == first) {
      const uint n = WaveActiveCountBits(true);
      if (WaveIsFirstLane()) ScreenProbes.InterlockedAdd(kMotionAt + first * 4, n);
      counted = true;
    }
  }
  const uint held = WaveActiveCountBits(form >= 0.5);
  const uint share = WaveActiveSum(uint(round(form * 256)));
  if (WaveIsFirstLane()) {
    if (held > 0) ScreenProbes.InterlockedAdd(kMotionAt + kMotionHeld * 4, held);
    if (share > 0) ScreenProbes.InterlockedAdd(kMotionAt + kMotionHeldSum * 4, share);
  }
}
float HeldMotion(uint2 offset, float3 translated, uint frame) {
  float own;
  float2 last;
  const bool kept = OwnMotion(offset, translated, own, last);
  const float own_share = saturate((own - kStillPixels) / (kMovingPixels - kStillPixels));
  // Fast camera turns while running rotate the specular reflection lobe across the scene twice as fast as the camera;
  // blend glossy character surfaces into the smooth cascade far-field during rapid screen-space motion (> 6..14 px).
  const float screen_motion = kept ? length(float2(offset) + 0.5 - last) : 0;
  const float cam_share = saturate((screen_motion - 6.0) / 8.0);
  float hold = max(own_share, cam_share) * kHoldMax;
  const uint2 rect = RectSize();
  const int2 q = int2(floor(last + 0.5));
  const uint write = WriteParity();
  if (kept && !Fresh() && all(q >= 0) && all(q < int2(rect))) {
    const uint word = ScreenProbes.Load(HoldAt(write ^ 1u) + (q.y * rect.x + q.x) * 4);
    const uint age = (frame - (word >> 16)) & 0xFFFFu;
    if (age == 1 || age == 2) hold = max(hold, f16tof32(word) - kHoldStep);
  }
  ScreenProbes.Store(HoldAt(write) + ReflectIndex(offset) * 4, ((frame & 0xFFFFu) << 16) | f32tof16(hold));
  CountMotion(kept, own, saturate(hold));
  return saturate(hold);
}
[numthreads(64, 1, 1)] void ReflectRrChar(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint i = (group.y * kRayGroupsWide + group.x) * 64 + lane;
  const uint max_pixels = ReflectPixels();
  const uint c_multi = min(ScreenProbes.Load(kCountAt), max_pixels);
  const uint c_single = ScreenProbes.Load(kCountAt + 8);
  if (i >= min(c_multi + c_single, max_pixels)) return;
  const bool is_multi = i < c_multi;
  const uint slot = is_multi ? i : (max_pixels - 1u - (i - c_multi));
  const uint packed = ScreenProbes.Load(kListAt + slot * 4);
  const uint2 offset = uint2(packed & 0xFFFFu, packed >> 16);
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
  const float3 sky = asfloat(SkyLevelIn.Load3(0));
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
  if (moving > 0) {
    const float3 mirror = 2 * dot(v, s.normal) * s.normal - v;
    const float3 dominant = normalize(lerp(s.normal, mirror, (1 - alpha) * (sqrt(1 - alpha) + alpha)));
    const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
    ProbesIrradiance(s.surface - pre, dominant, v, s.geometric, smooth_far);
  }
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
  ScreenProbes.Store(HitAt() + ReflectIndex(offset) * 4, asuint(hit));
}

#elif REFLECT_RR_OUT

#if !ACCUMULATE
RWByteAddressBuffer Output : register(u1);
#endif
[numthreads(8, 8, 1)] void ReflectRrOut(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect)) return;
  const uint idx = ReflectIndex(id.xy);
  const bool worked = Worked();
#if !ACCUMULATE
  const uint hit_pitch = rays_and_frame & 0xFFFFu;
  if (hit_pitch != 0) {
    const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
    const uint hit_at = (((out_pitch & 0xFFFFu) * (out_pitch >> 16) * 8 + 511) & ~511u);
    const float hit = worked ? asfloat(ScreenProbes.Load(HitAt() + idx * 4)) : kNoHit;
    if (pixel.x < hit_pitch && pixel.y < (out_pitch >> 16))
      Output.Store(hit_at + (pixel.y * hit_pitch + pixel.x) * 4, asuint(hit));
  }
#endif
  if (!worked) return;
  const uint2 s2 = ScreenProbes.Load2(FrameAt() + idx * 8);
  const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
  const float w = abs(sample.w);
  if (!(w > 0)) return;
#if ACCUMULATE
  AddReflection(id.xy, sample.w <= -1.5 ? float4(sample.rgb, 1.0) : float4(sample.rgb, w));
#else
  // sample.w <= -1.5: pre-normalized PathIndirect sample carrying exact fractional sky cubemap weight -(sample.w + 2).
  const bool frac_sky = sample.w <= -1.5;
  const float3 r = frac_sky ? sample.rgb : (sample.rgb / w);
  const float f = frac_sky ? saturate(-(sample.w + 2.0)) : (sample.w < 0 ? 1.0 : 0.0);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  const uint pitch = out_pitch & 0xFFFFu, rows = out_pitch >> 16;
  const float3 c = min(r * pre_exposure, 60000);
  const float alpha = SkyToComposite() ? 2 + f : 2;
  if (pixel.x < pitch && pixel.y < rows)
    Output.Store2((pixel.y * pitch + pixel.x) * 8,
                  uint2(f32tof16(c.r) | (f32tof16(c.g) << 16), f32tof16(c.b) | (f32tof16(alpha) << 16)));
#endif
}

#else  // REFLECT_REMEMBER

[numthreads(1, 1, 1)] void Remember() { RememberView(kPrevAt, Worked()); }

#endif
#endif
