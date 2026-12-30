// SPDX-License-Identifier: MIT

#include "water/reflection_shared.h"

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
// Six passes a frame (src/water/reflections.cpp). At SampleGI's dispatch in the game (after the screen probes):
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
static const uint kCountAt = 0, kWorkedAt = 4, kPrevAt = kPreviousViewAt, kListAt = kSpecListOffset;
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
uint FrameAt() { return kListAt + ReflectPixels() * kListStride; }
uint HistoryAt(uint parity) { return FrameAt() + ReflectPixels() * (kReflectionSampleStride + parity * kReflectionHistoryStride); }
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
bool Fresh() { return (samples_pitch & (kReflectFresh)) != 0; }
bool Worked() { return WorkBuf.Load(kWorkedAt) != 0; }  // Begin's verdict
bool Characters() { return (samples_pitch & kReflectCharacters) != 0; }
bool SkyToComposite() { return (samples_pitch & (kReflectSky)) != 0; }
float FilterTarget() { return float((samples_pitch >> kFilterTargetShift) & 7u) * 4; }
bool VelocityBound() { return (samples_pitch & (kReflectVelocity)) != 0; }
