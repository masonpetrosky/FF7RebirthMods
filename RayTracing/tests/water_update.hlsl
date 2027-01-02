// SPDX-License-Identifier: MIT
#include "water/water_update.hlsli"

RWByteAddressBuffer Cells : register(u0);
cbuffer Step : register(b0) { uint step, tick; };

// Start just before stamp wrap. Dispatch writers, then shade a ray against
// the expected surface in a separate dispatch after a UAV barrier.
[numthreads(10, 8, 1)]
void Exercise(uint3 id : SV_DispatchThreadID) {
  const uint i = id.x, frame = step >> 1;
  const uint cell = i * 16;
  const bool legacy = i == 5;
  const bool replaced = frame && (i == 1 || i == 2 || i == 4 || i == 5 || i == 7 ||
                                 (i == 3 && (frame & 1)) || (i == 6 && frame != 16));
  const uint key = (i == 4 && frame) ? 0x88223344 : 0x11223344;
  const float3 face = float3(0, 0, 1);
  const float3 n = i == 2 && replaced ? -face : face;
  const float3 offset = (replaced ? -5 : 5) * face;
  const float3 red = float3(1, 0, 0), blue = float3(0, 0, 1);
  if (!(step & 1)) {
    // Two cells go out of view. One returns partway through the fade.
    if (i >= 8 && frame != 0 && !(i == 9 && frame == 360)) return;
    // In cell seven 64 writers contend for the same surface.
    if (i == 7 || !id.y)
      UpdateWaterCell(Cells, uint2(cell, key), tick, offset, n, replaced ? blue : red, legacy);
    return;
  }
  if (id.y) return;
  const uint4 record = Cells.Load4(cell);
  float3 albedo = 0, normal = n;
  const float trust = ApplyWaterMaterial(record, key, tick, i == 3 ? 5 * face : offset, legacy, n, albedo, normal);
  Cells.Store4(160 + (frame * 10 + i) * 16, uint4(WaterAge(tick, record.x), asuint(float3(trust, albedo.rb))));
}
