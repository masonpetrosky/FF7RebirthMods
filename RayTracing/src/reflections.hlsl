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
// history and the game form are the last section's (Begin, Classify, ListRays, Accumulate, Remember).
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
// over a metal's lobe, so the weights barely depend on it).
float ReflectF0(uint2 offset) {
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  const float4 a = GBufferA.Load(int3(pixel, 0)), b = GBufferB.Load(int3(pixel, 0));
  return GameF0(a.a, b.r, uint(round(saturate(b.a) * 255)) & 15u, 0.7).x;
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
      value.rgb = value.w * GatherRay(s.origin, s.bias, l, REFLECT_HITS, asfloat(SkyLevelIn.Load3(0)), state);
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

#elif REFLECT_BEGIN || REFLECT_CLASSIFY || REFLECT_RAYS || REFLECT_ACCUMULATE || REFLECT_REMEMBER

// "Reflections at budget" (docs/plan.md, stage 6), B and C, and their game form ("Reflections, the game form"): each
// pixel traces its own ray at a rate by its roughness (every frame, every other in a checkerboard, or one frame in four
// or eight), the pixels that trace this frame packed into a list first so the ray pass runs full waves (a thread a 2 x 2
// block tracing its pixels due, no list, ran 5-15% slower); each pixel's history keeps the sums of its own rays' w L and
// w over frames (w = F G2 / G1, as Trace's), so its R, their ratio, is the ratio of sums Trace converges to. (Neighbours'
// rays reused, Stachowiak's way, brightened the contact detail: a deck's seams took their planks' light, +18-37% at the
// 90th percentile tile; 2026-11-23.) As the camera moves the history follows the surface, as the screen probes' does
// (the last view kept by Remember; the point's four history pixels there that agree in distance and normal, bilinear),
// its weight cut by how far the view direction at the point turned against the reflection lobe's width (a mirror's
// reflection moves with the camera: past its lobe the history holds another reflection); a pixel with no history traces
// this frame whatever its rate (else a disocclusion would wait up to 8 frames for its first ray).
// Five passes a frame (src/reflections.cpp). At SampleGI's dispatch in the game (after the screen probes):
//   Begin (REFLECT_BEGIN): the list's count 0, and whether the probes work this frame (ProbesWork) kept for the passes
//       after it, so that those later in the frame read neither the scene's fit nor the sky's level.
//   Classify (REFLECT_CLASSIFY): a thread a pixel of the view rect: its history reprojected and decayed, written as this
//       frame's (marked where the pixel traces), and the pixel listed where it traces (a wave's at a time).
//   ListRays (REFLECT_RAYS): a thread a listed pixel: its ray (ReflectRay), its sample (half4: w L, w) stored.
// Then (in the game at the composite's dispatch, after the game's SSR, which the add-on has copied into the output):
//   Accumulate (REFLECT_ACCUMULATE): a thread a pixel: this frame's sample added into its history; R pre-exposed with our
//       marker (alpha 2: composite_patch.hpp) into the output (the game form: what the SSR texture takes), or float4(R w,
//       w) added into Out (ACCUMULATE, the tests'). The sky's pixels, and every pixel in a frame the probes do not work
//       in, keep what the output holds (the game's SSR).
//   Remember (REFLECT_REMEMBER): this frame's view kept and the histories' parity turned (none kept in a frame the
//       probes did not work in: the next frame starts afresh).
// The u9 buffer (ScreenProbes' register; the reflections' own bound there): the list's count and the frame's verdict (16
// bytes), the last view (RememberView's, 128), the list (a word a pixel of the view rect: x | y << 16), this frame's
// samples (8 bytes a pixel; read only where the history marks a trace), two histories (16 bytes a pixel: R as halves
// rounded at random (RandomHalf, so a long history keeps its small steps; as float4s the pass over the sums alone cost
// 0.23 ms a frame at 1080p, its memory), the sum of w as a half, the distance from the camera in metres as a half (below
// 0: the sky) | kTraced where the pixel traces this frame, the shading normal packed), each over the view rect's pixels
// in rows. The output (u1, the game form): half4 a pixel of the SSR texture, in rows of out_pitch pixels.
// samples_pitch: the rates, the smooth pixels' (bits 0-1), the rough's below kReflectRougher (bits 2-3), the rougher's
// (bits 24-25): 0 every frame, 1 every other in a checkerboard, 2 one frame in four (a 2 x 2 block's pixels in turn), 3
// one in eight (a 2 x 4 block's); one traced hit (else two) for the smooth (bit 4), the rough (bit 5), the rougher (bit
// 6); the history's length in frames, the smooth pixels' (bits 8-15) and the rough's and rougher's (bits 16-23): its
// sums decay by 1 - 1 / it (0: this frame's alone); bit 26: no history taken this frame (the add-on's first frame after
// frames without ours).
static const float kReflectCutoff = 0.4, kReflectRougher = 0.6;
static const uint kCountAt = 0, kWorkedAt = 4, kPrevAt = 16, kListAt = kPrevAt + 128;
static const uint kTraced = 1u << 16;  // in a history's third word: the pixel traces this frame

uint2 RectSize() { return uint2(ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy); }
uint ReflectPixels() { return RectSize().x * RectSize().y; }
uint FrameAt() { return kListAt + ReflectPixels() * 4; }
uint HistoryAt(uint parity) { return FrameAt() + ReflectPixels() * (8 + parity * 16); }
uint ReflectIndex(uint2 offset) { return offset.y * RectSize().x + offset.x; }
// The history this frame writes: the one Remember did not mark as written last.
uint WriteParity() { return (ScreenProbes.Load(kPrevAt + 96) & 1) ^ 1; }
bool Fresh() { return (samples_pitch & (1u << 26)) != 0; }
bool Worked() { return ScreenProbes.Load(kWorkedAt) != 0; }  // Begin's verdict

// This frame's sample at a pixel, as halves.
void StoreSample(uint2 offset, float4 value) {
  value = all(isfinite(value)) ? min(value, 60000) : 0;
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

// The pixel's ray this frame: float4(w L, w), w = F G2 / G1 (0 below the shading surface; L 0 below the geometric).
float4 ReflectRay(uint2 offset) {
  SurfaceRays s;
  float roughness, nov;
  float3 v;
  if (!ReflectSurface(offset, s, roughness, v, nov)) return 0;
  const uint hit_bit = roughness >= kReflectRougher ? 6 : roughness >= kReflectCutoff ? 5 : 4;
  const float alpha = max(roughness * roughness, 1e-4);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + offset;
  uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0x7E1Fu)));
  const float2 u = float2(Random(state), Random(state));
  const float3 h_local = SampleGgxVndf(float3(dot(v, s.tangent), dot(v, s.bitangent), nov), alpha, u);
  const float3 h = h_local.x * s.tangent + h_local.y * s.bitangent + h_local.z * s.normal;
  const float voh = dot(v, h);
  const float3 l = 2 * voh * h - v;
  const float nol = dot(s.normal, l);
  float4 value = 0;
  if (nol > 0) {
    value.w = GgxSampleWeight(ReflectF0(offset), alpha, nov, nol, voh).x;
    if (dot(l, s.geometric) > 0) {
      const uint hits = ((samples_pitch >> hit_bit) & 1u) != 0 ? 1 : 2;
      value.rgb = value.w * GatherRay(s.origin, s.bias, l, hits, asfloat(SkyLevelIn.Load3(0)), state);
    }
  }
  return value;
}

#if REFLECT_BEGIN

[numthreads(1, 1, 1)] void Begin() { ScreenProbes.Store2(kCountAt, uint2(0, ProbesWork() ? 1 : 0)); }

#elif REFLECT_CLASSIFY

// The last frames' R and the sum of their weights w at the surface point `world` (world, cm; its shading normal `n`,
// `v` toward the camera, `roughness` the composite's): the history written last, at its four pixels round where the
// last view saw the point that agree with it (HistoryAgrees), bilinear over the sums (R w and w: a pixel without weight
// lends no R); w then times what the view direction's turn since leaves of the reflection lobe's width. False where no
// pixel agrees.
bool ReflectHistory(float3 world, float3 n, float3 v, float roughness, out float3 r, out float w) {
  r = 0;
  w = 0;
  float2 f;
  float expected;
  uint parity;
  if (Fresh() || !LastViewPixel(kPrevAt, world, f, expected, parity)) return false;
  const uint2 rect = RectSize();
  const int2 base = int2(floor(f));
  const float2 a = f - float2(base);
  const uint read_at = HistoryAt(parity);
  float3 sum = 0, plain = 0;
  float weights = 0;
  [unroll] for (uint i = 0; i < 4; ++i) {
    const int2 corner = int2(i & 1, i >> 1);
    const int2 q = base + corner;
    if (any(q < 0) || any(q >= int2(rect))) continue;
    const uint4 h = ScreenProbes.Load4(read_at + (q.y * rect.x + q.x) * 16);
    if (!HistoryAgrees(f16tof32(h.z) * 100, expected, UnpackDirection(h.w), n)) continue;  // kept in metres
    const float2 bilinear = lerp(1 - a, a, float2(corner));
    const float b = bilinear.x * bilinear.y;
    const float3 kept = float3(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y));
    const float kept_w = f16tof32(h.y >> 16);
    sum += b * kept_w * kept;
    plain += b * kept;
    w += b * kept_w;
    weights += b;
  }
  if (!(weights > 0.05)) return false;
  r = w > 0 ? sum / w : plain / weights;
  w /= weights;
  // The view direction's turn at the point since the last view (the camera's move: its turn alone changes none), against
  // the lobe's width: twice the half-angle holding 75% of GGX's normals (atan(3 alpha): Frostbite's course notes, NRD's
  // GetSpecularLobeHalfAngle), the reflected directions spreading twice as far as the normals.
  const float3 last_camera = asfloat(ScreenProbes.Load3(kPrevAt + 80));
  const float3 last_v = normalize(last_camera - (world + asfloat(ScreenProbes.Load3(kPrevAt + 64))));
  const float turned = 2 * asin(saturate(0.5 * length(last_v - v)));
  const float alpha = roughness * roughness;
  w *= saturate(1 - turned / max(2 * atan(3 * alpha), 1e-4));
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
      float3 r;
      float w;
      const bool kept = ReflectHistory(surface - ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz, n, v, roughness, r, w);
      const uint frames = (samples_pitch >> (roughness >= kReflectCutoff ? 16 : 8)) & 0xFFu;
      w *= frames > 0 ? 1 - 1.0 / frames : 0;
      traces = !kept || ReflectTraces(id.xy, roughness);
      uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xC1A5u)));
      ScreenProbes.Store4(write_at, uint4(RandomHalf(r.r, state) | (RandomHalf(r.g, state) << 16),
                                          RandomHalf(r.b, state) | (f32tof16(min(w, 60000)) << 16),
                                          f32tof16(distance / 100) | (traces ? kTraced : 0u), PackDirection(n)));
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
  StoreSample(offset, ReflectRay(offset));
}

#elif REFLECT_ACCUMULATE

#if !ACCUMULATE
// The game form: half4 a pixel of the SSR texture; out_pitch its pixels a row (low 16 bits) and its rows (high 16).
RWByteAddressBuffer Output : register(u1);
#endif

[numthreads(8, 8, 1)] void Accumulate(uint3 id : SV_DispatchThreadID) {
  const uint2 rect = RectSize();
  if (any(id.xy >= rect) || !Worked()) return;  // the output keeps what it holds (the game's SSR)
  const uint at = HistoryAt(WriteParity()) + ReflectIndex(id.xy) * 16;
  const uint3 h = ScreenProbes.Load3(at);
  if (!(f16tof32(h.z) > 0)) return;  // the sky
  float3 r = float3(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y));
  float w = f16tof32(h.y >> 16);
  const uint2 pixel = uint2(ViewRows[FF7RT_ROW_RECT_MIN].xy) + id.xy;
  if ((h.z & kTraced) != 0) {
    const uint2 s2 = ScreenProbes.Load2(FrameAt() + ReflectIndex(id.xy) * 8);
    const float4 sample = float4(f16tof32(s2.x), f16tof32(s2.x >> 16), f16tof32(s2.y), f16tof32(s2.y >> 16));
    const float weights = w + sample.w;
    if (weights > 0) r = (r * w + sample.rgb) / weights;
    w = weights;
    uint state = Hash(pixel.x * 0x8DA6B343u ^ Hash(pixel.y * 0xD8163841u ^ Hash((rays_and_frame >> 16) * 0xCB1AB31Fu ^ 0xA11Cu)));
    ScreenProbes.Store2(at, uint2(RandomHalf(r.r, state) | (RandomHalf(r.g, state) << 16),
                                  RandomHalf(r.b, state) | (f32tof16(min(w, 60000)) << 16)));
  }
#if ACCUMULATE
  AddReflection(id.xy, float4(r * w, w));  // the tests' form: the sums, their ratio R
#else
  const uint pitch = out_pitch & 0xFFFFu, rows = out_pitch >> 16;
  const float3 c = min(r * pre_exposure, 60000);
  if (pixel.x < pitch && pixel.y < rows)  // a view rect past the texture: its pixels there not written
    Output.Store2((pixel.y * pitch + pixel.x) * 8,
                  uint2(f32tof16(c.r) | (f32tof16(c.g) << 16), f32tof16(c.b) | (f32tof16(2.0) << 16)));
#endif
}

#else  // REFLECT_REMEMBER

[numthreads(1, 1, 1)] void Remember() { RememberView(kPrevAt, Worked()); }

#endif
#endif
