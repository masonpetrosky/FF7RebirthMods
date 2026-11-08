// Stage 1's check in game (docs/plan.md): rays from the camera through the game's own depth samples against our TLAS.
// At the base pass the scene depth's depth plane is in DEPTH_READ | NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE
// (Kalm capture, tools/rdc_depth_state.py), so it is read here as it is, with no barrier. Every `step`-th pixel of the
// view rect: the game's surface point is the pixel's centre at its device depth taken back to translated world with
// View_ClipToTranslatedWorld (the jittered projection the depth was drawn with), and our ray goes from the camera
// through that point, so both distances are measured along the same line. Reverse Z: device depth 0 is the sky.
// Counters (at stats_offset, uints): +0 marker, +4 samples, +8 sky in both, +12 ours hit where the game shows sky,
// +16 the game hit where ours missed, +20 within 1%, +24 ours farther, +28 ours nearer, +32 64 bins of |relative
// difference| where both hit (bin = clamp(floor(log2(|d|)) + 24, 0, 63): bin 24 holds 1-2, bin 17 1/128-1/64).
// Optional image (at image_offset, 8 bytes per sample): our distance and the game's (-1: miss or sky), in cm.
// SPDX-License-Identifier: MIT

Texture2D<float> Depth : register(t0);  // the depth plane (our SRV, R32_FLOAT_X8X24_TYPELESS)
RaytracingAccelerationStructure Scene : register(t1);
RWByteAddressBuffer Stats : register(u0);
RWByteAddressBuffer Image : register(u1);

cbuffer View : register(b1) {  // the game's View at the base pass
  float4 ViewRows[160];  // ClipToTranslatedWorld rows 48-51, TranslatedWorldCameraOrigin 76, ViewRectMin 158, size 159
};
cbuffer Constants : register(b0, space99) {
  uint stats_offset;
  uint image_offset;  // ~0: no image
  uint step;
  uint samples_x;
  uint samples_y;
  uint marker;
  uint check_unused0;
  uint check_unused1;
};

void Count(uint at) {
  uint previous;
  Stats.InterlockedAdd(stats_offset + at, 1, previous);
}

float3 Unproject(float2 ndc, float device_z) {
  const float4 h = ndc.x * ViewRows[48] + ndc.y * ViewRows[49] + device_z * ViewRows[50] + ViewRows[51];
  return h.xyz / h.w;
}

[numthreads(64, 1, 1)] void Clear(uint3 thread : SV_DispatchThreadID) {
  if (thread.x < 32 + 64) Stats.Store(stats_offset + thread.x * 4, thread.x == 0 ? marker : 0);
}

[numthreads(8, 8, 1)] void Check(uint3 id : SV_DispatchThreadID) {
  if (id.x >= samples_x || id.y >= samples_y) return;
  const float2 rect_min = ViewRows[158].xy, rect_size = ViewRows[159].xy;
  const uint2 pixel = uint2(rect_min) + id.xy * step + step / 2;
  if (pixel.x >= uint(rect_min.x + rect_size.x) || pixel.y >= uint(rect_min.y + rect_size.y)) return;
  const float device_z = Depth.Load(int3(pixel, 0));
  const float2 uv = (float2(pixel) + 0.5 - rect_min) / rect_size;
  const float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
  const float3 camera = ViewRows[76].xyz;
  const bool sky = !(device_z > 0);
  const float3 surface = Unproject(ndc, sky ? 1.0 : device_z);  // reverse Z: 1 is the near plane
  const float3 to = surface - camera;
  const float t_game = length(to);
  RayDesc ray;
  ray.Origin = camera;
  ray.Direction = to / max(t_game, 1e-6);
  ray.TMin = 1.0;  // cm
  ray.TMax = 1e8;
  RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
  query.TraceRayInline(Scene, RAY_FLAG_NONE, 0xFF, ray);
  while (query.Proceed()) {
  }
  const bool hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
  const float t_ours = hit ? query.CommittedRayT() : -1.0;
  Count(4);
  if (sky) {
    Count(hit ? 12 : 8);
  } else if (!hit) {
    Count(16);
  } else {
    const float d = (t_ours - t_game) / t_game;
    Count(abs(d) <= 0.01 ? 20 : (d > 0 ? 24 : 28));
    const int bin = d == 0 ? 0 : clamp(int(floor(log2(abs(d)))) + 24, 0, 63);
    Count(32 + 4 * bin);
  }
  if (image_offset != 0xFFFFFFFFu)
    Image.Store2(image_offset + (id.y * samples_x + id.x) * 8, asuint(float2(t_ours, sky ? -1.0 : t_game)));
}
