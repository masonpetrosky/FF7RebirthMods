// Stage 1's check in game (docs/plan.md): rays from the camera through the game's own depth samples against our TLAS.
// In two steps, because the characters and props are drawn in later command lists than the environment
// (docs/recon.md, "Which lists draw what"):
//   Sample  at the environment's base pass close, where the scene depth's depth plane is in DEPTH_READ |
//           NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE (Kalm, tools/rdc_depth_state.py) and already holds
//           everything (the prepass drew it): read as it is, with no barrier, every `step`-th pixel of the view rect's
//           device depth goes to our Frame buffer (at samples_offset), with the View rows 0-159 the check needs (at 0)
//           and $Globals' MassiveEnvironmentOrigin (at 4096) for the environment's instances.
//   Check   at the present, in a command list of ours after all of the frame's lists: per sample the game's surface
//           point is the pixel's centre at its device depth taken back to translated world with our copy of
//           View_ClipToTranslatedWorld (the jittered projection the depth was drawn with), and our ray goes from the
//           camera through it, so both distances are measured along the same line. Reverse Z: 0 is the sky.
// Counters (at stats_offset, uints): +0 marker, +4 samples, +8 sky in both, +12 ours hit where the game shows sky,
// +16 the game hit where ours missed, +20 within 1%, +24 ours farther, +28 ours nearer, +32 64 bins of |relative
// difference| where both hit (bin = clamp(floor(log2(|d|)) + 24, 0, 63): bin 24 holds 1-2, bin 17 1/128-1/64).
// The counts are of what our ray meets first, whatever it is and whichever way it faces (a mesh of ours around the
// camera shows, session 20's fault). Session 109, the camera inside a parasol's canopy: +kBehindAt, of ours nearer or
// hitting the sky, those that met a one-sided face from behind, which the game's rasterizer culls, and +kAsSeenAt, of
// ours nearer or hitting the sky, those that stay so seen as the game shows (scene_rays.hlsli, TraceSceneAsSeen, as
// the fit's judgement traces: from the game's near plane on, past culled faces, cut-out surfaces and the
// characters and props the game hides around its camera).
// Build 3 (7), after session 20's fault: at +kSuspectsAt the suspects, the TLAS instances behind ours nearer or hitting
// the sky: their count, then the first kSuspects of them (one sample in kSuspectEvery, by a hash of its place, so that
// they spread over the picture), for the log to name. Past them (kPlacedAt) the first kPlaced suspects' placing,
// kPlacedBytes each (2026-12-08: a prop of ours stood 10 cm before the camera, over the whole view): the instance, our
// distance, the triangle and the instance's ID; the point met in the instance's own space, in the world, the camera
// and the instance's origin in the world, and its three axes (the columns of its transform). The triangle's top bit:
// a one-sided face met from behind.
// Optional image (at image_offset, 16 bytes per sample): our distance, the game's (-1: miss or sky) and, build 40
// (session 73: a man whose floor shadow our lamps' rays lost), ours against what casts alone (kCasters, the sun's and
// the lamps' rays; -1: none met), in cm: a surface in our scene that casts nothing shows nearer than what casts. Then
// (2026-12-24: nets that stood solid) what our ray met, 8 * its mesh record's index + a kind (MetKind), a float.
// SPDX-License-Identifier: MIT

Texture2D<float> Depth : register(t0);  // Sample: the depth plane (our SRV, R32_FLOAT_X8X24_TYPELESS)
RaytracingAccelerationStructure Scene : register(t1);
ByteAddressBuffer Samples : register(t2);  // Check: our Frame buffer
RWByteAddressBuffer Stats : register(u0);
RWByteAddressBuffer Image : register(u1);
RWByteAddressBuffer Frame : register(u2);  // Sample: View rows at 0, the origin at 4096, device depths at samples_offset
ByteAddressBuffer Records : register(t3);  // Check: the environment's mesh records, UVs and masks (alpha.hlsli)
ByteAddressBuffer UvSoup : register(t4);
ByteAddressBuffer Masks : register(t5);

#include "gpu/view_layout.h"

cbuffer Globals : register(b0) {  // Sample: the game's $Globals at the base pass
  float4 MassiveEnvironmentOrigin;
};
cbuffer View : register(b1) {  // Sample: the game's View at the base pass; Check: our copy of it
  float4 ViewRows[FF7RT_VIEW_ROWS];  // the members in view_layout.h
};
cbuffer Constants : register(b0, space99) {
  uint stats_offset;
  uint image_offset;  // ~0: no image
  uint step;
  uint samples_x;
  uint samples_y;
  uint marker;
  uint samples_offset;  // in Frame / Samples
  uint alpha_records;   // alpha.hlsli's limits (build 3 (8))
  uint alpha_uv_slots;
  uint alpha_mask_slots;
  uint caster_image;  // bits 0..1 mode, then first animated foliage record + 1 or zero
  uint environment_instances;
  float3 to_sun;
};

static const uint kSuspectsAt = 384, kSuspects = 255, kSuspectEvery = 512;  // capture_manager.hpp
static const uint kPlacedAt = kSuspectsAt + 4 + 4 * kSuspects, kPlaced = 12, kPlacedBytes = 100;
static const uint kCasters = 0x01;  // InstanceMask bit of what casts (draws.hpp)

void Count(uint at) {
  uint previous;
  Stats.InterlockedAdd(stats_offset + at, 1, previous);
}

static const uint kAlphaOutOfRange = 288;  // its record's word after the bins: alpha.hlsli's reads out of range
static const uint kBehindAt = 292, kAsSeenAt = 296;
static bool g_count_alpha = true;           // the check's own rays' reads alone (not the image's casters ray)
void CountAlpha() {
  if (g_count_alpha) Count(kAlphaOutOfRange);
}
#define ALPHA_OUT_OF_RANGE() CountAlpha()
#include "lighting/alpha.hlsli"  // after its limits (Constants) and its counter
#include "lighting/scene_rays.hlsli"
ByteAddressBuffer LeafVertices : register(t6);
#include "lighting/leaf_keep.hlsli"

uint Hash(uint x) {  // lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// The sample's pixel, or false when it lies outside the view rect.
bool SamplePixel(uint2 id, out uint2 pixel) {
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  pixel = uint2(rect_min) + id * step + step / 2;
  return pixel.x < uint(rect_min.x + rect_size.x) && pixel.y < uint(rect_min.y + rect_size.y);
}

[numthreads(8, 8, 1)] void Sample(uint3 id : SV_DispatchThreadID) {
  if (id.x == 0 && id.y == 0) {
    for (uint r = 0; r < FF7RT_VIEW_ROWS; ++r) Frame.Store4(16 * r, asuint(ViewRows[r]));
    Frame.Store4(4096, asuint(MassiveEnvironmentOrigin));
  }
  if (id.x >= samples_x || id.y >= samples_y) return;
  uint2 pixel;
  const float device_z = SamplePixel(id.xy, pixel) ? Depth.Load(int3(pixel, 0)) : 0;
  Frame.Store(samples_offset + (id.y * samples_x + id.x) * 4, asuint(device_z));
}

[numthreads(64, 1, 1)] void Clear(uint3 thread : SV_DispatchThreadID) {
  if (thread.x < 32 + 64) Stats.Store(stats_offset + thread.x * 4, thread.x == 0 ? marker : 0);
  if (thread.x == 0) Stats.Store(stats_offset + kSuspectsAt, 0);
}

// What a ray met: 0 nothing, 1 a character or prop, else a mesh of the environment whose material has 2 no mask record
// (none captured yet), 3 a mask that keeps all, 4 one that keeps nothing, 5 a claim in flight, 6 a mask with holes.
float MetKind(bool hit, uint instance_id, uint geometry) {
  if (!hit) return 0;
  if ((instance_id & kAlphaNoRecord) != 0) return 1;
  const uint index = instance_id + geometry;
  const uint record = index < alpha_records ? Records.Load(index * 8 + 4) : 0;
  const uint top = record >> 30;
  return 8.0 * index + (top == 3 ? 6 : top == 2 ? 5 : top == 1 ? ((record & 1) != 0 ? 4 : 3) : 2);
}

[numthreads(8, 8, 1)] void Check(uint3 id : SV_DispatchThreadID) {
  if (id.x >= samples_x || id.y >= samples_y) return;
  uint2 pixel;
  if (!SamplePixel(id.xy, pixel)) return;
  const float device_z = asfloat(Samples.Load(samples_offset + (id.y * samples_x + id.x) * 4));
  const float2 rect_min = ViewRows[FF7RT_ROW_RECT_MIN].xy, rect_size = ViewRows[FF7RT_ROW_SIZE_AND_INV_SIZE].xy;
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  const float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
  const float3 camera = ViewRows[FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN].xyz;
  const bool sky = !(device_z > 0);
  const float3 surface = Unproject(ndc, sky ? 1.0 : device_z);  // reverse Z: 1 is the near plane
  const float3 to = surface - camera;
  const float t_game = length(to);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = to / max(t_game, 1e-6);
  ray.TMin = 1.0;  // cm
  ray.TMax = 1e8;
  // Candidates come only from environment instances not forced opaque (a mesh with a mask): kept as its mask says.
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(Scene, kAsDrawn, 0xFF, ray);
  float masked_t = -1;  // TraceScene, with the masked hit remembered: a masked surface is two-sided
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
        EnvironmentKeeps(query.CandidateInstanceID(), query.CandidateGeometryIndex(), query.CandidatePrimitiveIndex(),
                         query.CandidateTriangleBarycentrics())) {
      masked_t = query.CandidateTriangleRayT();
      query.CommitNonOpaqueTriangleHit();
    }
  }
  const bool hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
  const float t_ours = hit ? query.CommittedRayT() : -1.0;
  const bool behind = hit && !query.CommittedTriangleFrontFace() && t_ours != masked_t;
  Count(4);
  bool suspect = false;
  if (sky) {
    Count(hit ? 12 : 8);
    suspect = hit;
  } else if (!hit) {
    Count(16);
  } else {
    const float d = (t_ours - t_game) / t_game;
    Count(abs(d) <= 0.01 ? 20 : (d > 0 ? 24 : 28));
    const int bin = d == 0 ? 0 : clamp(int(floor(log2(abs(d)))) + 24, 0, 63);
    Count(32 + 4 * bin);
    suspect = d < -0.01;
  }
  if (suspect) {
    if (behind) Count(kBehindAt);
    g_count_alpha = false;
    RayQuery<RAY_FLAG_NONE> seen;
    uint first_passed;
    TraceSceneAsSeen(seen, ray, sky ? 1e8 : 0.99 * t_game, first_passed);
    g_count_alpha = true;
    if (seen.CommittedStatus() == COMMITTED_TRIANGLE_HIT && (sky || seen.CommittedRayT() < 0.99 * t_game))
      Count(kAsSeenAt);
  }
  if (suspect && Hash(id.y * samples_x + id.x + 0x9E3779B9u) % kSuspectEvery == 0) {
    uint n;
    Stats.InterlockedAdd(stats_offset + kSuspectsAt, 1, n);
    if (n < kSuspects) Stats.Store(stats_offset + kSuspectsAt + 4 + 4 * n, query.CommittedInstanceIndex());
    if (n < kPlaced) {
      const uint at = stats_offset + kPlacedAt + kPlacedBytes * n;
      const float3 met = ray.Origin + ray.Direction * t_ours;
      const float3x4 to_world = query.CommittedObjectToWorld3x4();
      const float3 pre = ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;  // translated world = world + this
      Stats.Store4(at, uint4(query.CommittedInstanceIndex(), asuint(t_ours),
                             query.CommittedPrimitiveIndex() | (behind ? 0x80000000u : 0u),
                             query.CommittedInstanceID()));
      Stats.Store3(at + 16, asuint(mul(query.CommittedWorldToObject3x4(), float4(met, 1))));
      Stats.Store3(at + 28, asuint(met - pre));
      Stats.Store3(at + 40, asuint(camera - pre));
      Stats.Store3(at + 52, asuint(float3(to_world[0][3], to_world[1][3], to_world[2][3]) - pre));
      Stats.Store3(at + 64, asuint(float3(to_world[0][0], to_world[1][0], to_world[2][0])));
      Stats.Store3(at + 76, asuint(float3(to_world[0][1], to_world[1][1], to_world[2][1])));
      Stats.Store3(at + 88, asuint(float3(to_world[0][2], to_world[1][2], to_world[2][2])));
    }
  }
  if (image_offset != 0xFFFFFFFFu) {
    if ((caster_image & 3u) == 2) {
      // Compare both methods on identical rays, including rejected candidates.
      // x,y,z are packed, visible and native distances. w holds bit flags.
      uint flags=0;
      float native_t=-1;
      g_count_alpha=false;
      if(!sky && t_game>1) {
        RayQuery<RAY_FLAG_NONE> native;
        LeafTrace(native,ray,0xff,pixel,device_z,0,false,environment_instances,flags);
        // Slots one through six identify actual animated hits, independent of native grass test flags.
        const uint poses = caster_image >> 2;
        if(native.CommittedStatus()==COMMITTED_TRIANGLE_HIT) {
          native_t=native.CommittedRayT();
          uint slot = native.CommittedInstanceID() - (poses - 1u);
          if (poses && slot < 6 && native.CommittedInstanceIndex() < environment_instances)
            flags |= (slot + 1u) << 21;
        }
        if(dot(to_sun,to_sun)>.99) {
          ray.Origin=surface;
          ray.Direction=to_sun;
          ray.TMin=1;
          ray.TMax=1.e7;
          RayQuery<RAY_FLAG_NONE> original, filtered;
          TraceScene(original,ray,kCasters);
          uint sun=0;
          LeafTrace(filtered,ray,kCasters,pixel,device_z,0,true,environment_instances,sun);
          flags|=(1u<<20)|(sun<<8);
          if(original.CommittedStatus()==COMMITTED_TRIANGLE_HIT)flags|=1u<<16;
          if(filtered.CommittedStatus()==COMMITTED_TRIANGLE_HIT) {
            flags |= 1u << 17;
            uint slot = filtered.CommittedInstanceID() - (poses - 1u);
            if (poses && slot < 6 && filtered.CommittedInstanceIndex() < environment_instances)
              flags |= (slot + 1u) << 24;
          }
        }
      }
      Image.Store4(image_offset+(id.y*samples_x+id.x)*16,
                   uint4(asuint(t_ours),asuint(sky?-1.0:t_game),asuint(native_t),flags));
      return;
    }
    if (caster_image != 0) {
      // One hard shadow ray from the raster surface. The committed instance's
      // translation identifies its placement independently of mesh record reuse.
      float4 blocker = float4(0, 0, 0, -1);
      if (!sky && dot(to_sun, to_sun) > 0.99) {
        g_count_alpha = false;
        ray.Origin = surface;
        ray.Direction = to_sun;
        ray.TMin = 1.0;
        RayQuery<RAY_FLAG_NONE> shadow;
        TraceScene(shadow, ray, kCasters);
        if (shadow.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
          float3 world = mul(shadow.CommittedObjectToWorld3x4(), float4(0, 0, 0, 1)).xyz -
                         ViewRows[FF7RT_ROW_PRE_VIEW_TRANSLATION].xyz;
          blocker = float4(world, MetKind(true, shadow.CommittedInstanceID(), shadow.CommittedGeometryIndex()));
        } else {
          blocker.w = 0;
        }
      }
      Image.Store4(image_offset + (id.y * samples_x + id.x) * 16, asuint(blocker));
      return;
    }
    float t_casters = -1.0;  // what casts is a part of the scene: where the whole meets nothing, so does it
    if (hit) {
      g_count_alpha = false;
      RayQuery<RAY_FLAG_NONE> casters;
      TraceScene(casters, ray, kCasters);
      if (casters.CommittedStatus() == COMMITTED_TRIANGLE_HIT) t_casters = casters.CommittedRayT();
    }
    const float met = MetKind(hit, query.CommittedInstanceID(), query.CommittedGeometryIndex());
    Image.Store4(image_offset + (id.y * samples_x + id.x) * 16,
                 asuint(float4(t_ours, sky ? -1.0 : t_game, t_casters, met)));
  }
}
