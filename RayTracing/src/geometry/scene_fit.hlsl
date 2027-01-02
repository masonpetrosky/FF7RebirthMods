// Does our scene fit the view? (docs/plan.md, stage 5, "Build 2 of the probes"; session 38: in the pause menu our
// scene, the ship, stood in front of the menu's stage on 56% of the depth check's samples, and our sun shadows, AO and
// ambient light there were the ship's.) Rays from the camera to a kGridX x kGridY grid of the view's scene depth, as
// depth_check.hlsl's Check: among the points the game shows nearer than kNear (farther ones may lie past what our scene
// holds), ours within 1% of the game's distance, nearer, farther, or no hit, each ray seen as the game shows along it
// (scene_rays.hlsli, TraceSceneAsSeen: from the game's near plane on, and nearer than the game's depth past the
// characters and props, which the game hides around its camera, past the faces its rasterizer culls and past cut-out
// surfaces; session 109, the camera inside a parasol's canopy and through a palm's fronds: so "nearer" is an opaque
// face of the environment met from the front, beyond the near plane). A thread a point, a thread group a row of
// the grid; each group adds its counts into Fit, and the last group to finish judges the frame by the share of those
// points within, with a band so a view near the line does not switch our light every frame: a fitting view stops
// fitting under kUnfitShare%, a view that does not fit fits again from kFitShare% (in play 97-100%, the menu 44%, a
// scene still building 32%: session 38's log); with fewer than kMinPoints of them (the sky, a far view) the last
// verdict stays. Our passes read Fit's first word and leave the frame to the game's light where it is not 0.
// Build 61 (session 93: the pause menu's stage left in our scene after the menu): each row of the grid also names one
// of the environment's instances our rays meet nearer than the game's depth there, the row's such point nearest a
// column that turns with the frame (so a run of frames names them all), for the capture manager to find the groups
// the game no longer draws in view (Manager::NoteFit).
// Session 109 (the camera inside a parasol's canopy): a culled face or a cut-out surface of the environment passed
// so is named like one met nearer (the stage left in our scene may stand around the camera with its back to it), and
// the points seen past a culled face, a cut-out surface or a hidden character or prop are counted: a judgement with
// more than kNearerUnfit% of them is one the camera stood inside a mesh in. Each row also says where on its ray its
// named instance was met and how far the game shows there: a drop's note (Manager::NoteFit) then tells a leaf at the
// lens from scenery of another place.
// Fit (u0, our buffer, scene_fit.hpp's kWords words, zeroed when made: fits):
//   [0] the verdict (0 fits, 1 does not), [1] the points judged, [2] within, [3] nearer, [4] farther, [5] no hit,
//   [6] runs that judged it to fit, [7] runs that judged it not to, [8] this run's groups done, [9]-[13] its sums,
//   [14] the scene's serial and [15] the frame (the run's constants), [16]-[51] per row the instance named
//   (0xFFFFFFFF: none), [52] the verdict before this run's, [53] the points seen past what the game does not show
//   (a culled face, a cut-out surface, a hidden character or prop), [54] this run's sum of them, [55] the runs
//   with more than kNearerUnfit% of their points so, [56] the pixels of the view before this one whose rays started
//   over a copy of ours (ray_lift.hlsl), [57] this view's sum of them, [64]-[135] per row two floats: where on its ray
//   the named instance was met and the game's distance there, in cm.
// SPDX-License-Identifier: MIT

#include "gpu/view_layout.h"

Texture2D<float> Depth : register(t0);  // the scene depth's depth plane (reverse Z): the game's descriptor
RaytracingAccelerationStructure Scene : register(t1);
ByteAddressBuffer Records : register(t2);  // alpha.hlsli
ByteAddressBuffer UvSoup : register(t3);
ByteAddressBuffer Masks : register(t4);
globallycoherent RWByteAddressBuffer Fit : register(u0);

cbuffer View : register(b1) {
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {
  uint alpha_records;  // alpha.hlsli's limits
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint environment_instances;  // the TLAS's first instances, the environment's (the rest are characters and props)
  uint scene_serial;           // the scene's (Manager::SceneView::serial), written back with the names
  uint judged_frame;           // the capture manager's frame, likewise; it turns the rows' named columns
};

#include "lighting/alpha.hlsli"
#include "indirect/ray_lift.h"
ByteAddressBuffer LeafVertices : register(t5);
#define FF7RT_FOLIAGE_FIT
#include "lighting/scene_rays.hlsli"

static const uint kGridX = 64, kGridY = 36;  // scene_fit.hpp's
static const float kNear = 10000;            // cm
static const uint kMinPoints = 64;
static const uint kFitShare = 70, kUnfitShare = 60;   // percent within: to fit again, to stop fitting (allows ocean/water)
static const uint kNearerUnfit = 15, kNearerFit = 8;  // percent nearer: wrong/menu scene sitting in front (with hysteresis)
static const uint kSums = 9;                 // Fit's word of the run's first sum
static const uint kSerialAt = 14, kFrameAt = 15, kNamesAt = 16;  // scene_fit.hpp's
static const uint kPrevVerdictAt = 52;                           // Fit[0] prior to this run's update
static const uint kThroughAt = 53, kThroughSumAt = 54, kInsideAt = 55;  // scene_fit.hpp's
static const uint kMetAt = 64;                                          // scene_fit.hpp's
static const uint kNone = 0xFFFFFFFFu;

groupshared uint g_counts[6];  // points, within, nearer, farther, no hit; seen past what the game does not show
groupshared uint g_pick;       // the row's named point: its column's distance from the turning column << 8 | column

[numthreads(kGridX, 1, 1)] void FitView(uint3 group : SV_GroupID, uint x : SV_GroupIndex) {
  if (x < 6) g_counts[x] = 0;
  if (x == 0) g_pick = kNone;
  GroupMemoryBarrierWithGroupSync();
  uint named = kNone;  // this point's environment instance, where ours is nearer than the game's depth
  float2 met = 0;      // where on the ray it was met, and the game's distance there
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const int2 pixel = int2(rect_min + (float2(x, group.y) + 0.5) / float2(kGridX, kGridY) * rect_size);
  const float device_z = Depth.Load(int3(pixel, 0));
  if (device_z > 0) {  // reverse Z: 0 is the sky
    const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
    const float3 to = SurfaceAt(pixel, device_z) - camera;
    const float t_game = length(to);
    if (t_game < kNear) {
      RayDesc ray;
      ray.Origin = camera;
      ray.Direction = to / max(t_game, 1e-6);
      ray.TMin = 1.0;  // cm, as the depth check's
      ray.TMax = 1e8;
      RayQuery<RAY_FLAG_NONE> query;
      uint first_passed;
      float first_passed_t;
      const bool passed = TraceSceneAsSeen(query, ray, 0.99 * t_game, first_passed, first_passed_t, pixel, device_z) != 0 ||
                          HiddenOnRay(ray, 0.99 * t_game);
      uint kind = 4;  // no hit
      if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        const float d = (query.CommittedRayT() - t_game) / t_game;
        kind = abs(d) <= 0.01 ? 1 : (d < 0 ? 2 : 3);
        if (kind == 2 && query.CommittedInstanceIndex() < environment_instances) {
          named = query.CommittedInstanceIndex();
          met = float2(query.CommittedRayT(), t_game);
        }
      }
      if (named == kNone && first_passed < environment_instances) {
        named = first_passed;
        met = float2(first_passed_t, t_game);
      }
      uint before;
      InterlockedAdd(g_counts[0], 1, before);
      InterlockedAdd(g_counts[kind], 1, before);
      if (passed) InterlockedAdd(g_counts[5], 1, before);
      if (named != kNone) {
        const uint turning = (judged_frame * 37u + group.y * 11u) % kGridX;
        InterlockedMin(g_pick, (((x + kGridX - turning) % kGridX) << 8) | x, before);
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (g_pick != kNone ? (g_pick & 0xFF) == x : x == 0) {
    Fit.Store((kNamesAt + group.y) * 4, named);
    Fit.Store2((kMetAt + 2 * group.y) * 4, asuint(met));
  }
  if (x != 0) return;
  uint before;
  for (uint i = 0; i < 5; ++i) Fit.InterlockedAdd((kSums + i) * 4, g_counts[i], before);
  Fit.InterlockedAdd(kThroughSumAt * 4, g_counts[5], before);
  DeviceMemoryBarrier();
  uint done;
  Fit.InterlockedAdd(8 * 4, 1, done);
  if (done != kGridY - 1) return;
  // The last group: the frame's verdict from the run's sums, which it takes and clears for the next run.
  uint sums[5];
  for (uint j = 0; j < 5; ++j) Fit.InterlockedExchange((kSums + j) * 4, 0, sums[j]);
  uint through;
  Fit.InterlockedExchange(kThroughSumAt * 4, 0, through);
  uint lifted;
  Fit.InterlockedExchange(FF7RT_RAY_LIFTS_SUM * 4, 0, lifted);
  Fit.Store(FF7RT_RAY_LIFTS_SEEN * 4, lifted);
  Fit.Store(8 * 4, 0);
  const uint prev_verdict = Fit.Load(0);
  uint verdict = prev_verdict;
  if (sums[0] >= kMinPoints) {
    const uint share = sums[1] * 100 / sums[0];         // at most 2,304 points: no overflow
    const uint nearer_share = sums[2] * 100 / sums[0];  // wrong scene / pause stage sitting in front of camera
    verdict = verdict == 0 ? ((share < kUnfitShare || nearer_share > kNearerUnfit) ? 1 : 0)
                           : ((share >= kFitShare && nearer_share <= kNearerFit) ? 0 : 1);
  }
  Fit.Store(0, verdict);
  Fit.Store(kPrevVerdictAt * 4, prev_verdict);
  for (uint k = 0; k < 5; ++k) Fit.Store((1 + k) * 4, sums[k]);
  Fit.Store(kSerialAt * 4, scene_serial);
  Fit.Store(kFrameAt * 4, judged_frame);
  Fit.Store(kThroughAt * 4, through);
  if (sums[0] >= kMinPoints && through * 100 / sums[0] > kNearerUnfit) Fit.InterlockedAdd(kInsideAt * 4, 1, before);
  Fit.InterlockedAdd((verdict == 0 ? 6 : 7) * 4, 1, before);
}
