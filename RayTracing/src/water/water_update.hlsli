// Shared by the real camera samples and the multi-frame water test.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_WATER_UPDATE
#define FF7RT_WATER_UPDATE
#include "water/water_material.hlsli"

void UpdateWaterCell(RWByteAddressBuffer cells, uint2 address, uint tick, float3 offset,
                     float3 n, float3 diffuse, bool legacy) {
  const uint cell = address.x, key = address.y;
  const uint next = WaterStamp(tick, key);
  uint prev, winner;
  cells.InterlockedOr(cell, 0, prev);
  if (!WaterCanClaim(prev, next, legacy) || next == 0) return;
  cells.InterlockedCompareExchange(cell, prev, next, winner);
  if (winner != prev) return;
  const uint3 old = cells.Load3(cell + 4);
  float3 colour = sqrt(diffuse), normal = normalize(n);
  const bool active = prev && WaterAge(next, prev) < kWaterLifetime;
  uint plane = WaterPlane(offset, normal);
  if (active && old.x == key) {
    const float3 previous = UnpackWaterRGB(old.z) * 2 - 1;
    const float agreement = dot(previous, normal);
    if (!legacy || agreement > 0.4) {
      const uint old_plane = WaterPlaneBits(old.yz);
      const float trust = WaterPlaneTrust(offset, previous, old_plane);
      const float weight = legacy ? 0.125 : 0.0625 * smoothstep(0.25, 0.75, agreement) * trust;
      // A different surface in this cell contributed nothing. Renewing the
      // stamp here would keep the old plane alive indefinitely after an LOD
      // change. The decision depends on all three payload words. Release
      // the claim without touching them so a matching sample can still win.
      if (weight == 0) {
        cells.InterlockedCompareExchange(cell, next, prev, winner);
        return;
      }
      plane = old_plane;
      normal = normalize(lerp(previous, normal, weight));
      colour = lerp(UnpackWaterRGB(old.y), colour, weight);
    }
  }
  cells.Store3(cell + 4, uint3(key, PackWaterRGB(colour) | (plane << 30),
                                PackWaterRGB(normal * 0.5 + 0.5) | ((plane >> 2) << 30)));
}

#endif
