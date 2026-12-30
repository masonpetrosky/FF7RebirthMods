// Static surfaces only. Cache material, never light. The sample point is absolute
// world space in cm so visibility, camera motion and exposure do not move a cell.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_WATER_MATERIAL
#define FF7RT_WATER_MATERIAL
static const uint kWaterCells = 1u << 21;
static const uint kWaterLifetime = 480u;

// Claim a slot using a short fingerprint and time in one atomic word.
// A matching fingerprint only permits a write. Readers always check the full key.
static const uint kWaterTimeMask = 0x00ffffffu;
uint WaterStamp(uint tick, uint key) {
  return (tick & kWaterTimeMask) | ((key * 0x9e3779b1u) & ~kWaterTimeMask);
}
uint WaterAge(uint tick, uint stored) { return (tick - stored) & kWaterTimeMask; }
bool WaterCanClaim(uint before, uint next, bool legacy) {
  const uint age = WaterAge(next, before);
  return before == 0 || (age != 0 && (legacy || age >= 16u ||
                         ((before ^ next) & ~kWaterTimeMask) == 0));
}

#if WATER_MATERIAL
// Independent address and identity: a table collision must not pass a short tag check.
uint2 WaterKey(float3 world, uint mesh) {
  const uint3 cell = asuint(int3(floor(world / 16.0)));
  const uint slot = Hash(cell.x * 0x8DA6B343u ^ cell.y * 0xD8163841u ^ cell.z * 0xCB1AB31Fu ^ Hash(mesh));
  const uint tag = cell.x * 0x9E3779B1u + cell.y * 0x85EBCA77u + cell.z * 0xC2B2AE3Du + mesh;
  return uint2((slot & (kWaterCells - 1)) * 16, tag);
}

#endif
uint PackWaterRGB(float3 c) {
  const uint3 q = uint3(saturate(c) * 1023 + 0.5);
  return q.x | (q.y << 10) | (q.z << 20);
}
float3 UnpackWaterRGB(uint v) { return float3(v & 1023, (v >> 10) & 1023, (v >> 20) & 1023) / 1023.0; }

// The scene rebuilds its mesh record ranges as the view changes. For a static
// hit, match its position on the stored surface instead of the transient index.
// A 16 cm cube projects to at most +/-13.86 cm along a unit normal.
float3 WaterLocal(float3 world) { return frac(world / 16.0) * 16.0 - 8.0; }
uint WaterPlane(float3 local, float3 n) {
  return uint(clamp(round(dot(local, n) * 0.5) + 7, 0, 14));
}
float WaterPlaneTrust(float3 local, float3 n, uint plane) {
  const float error = abs(dot(local, n) - (float(plane) - 7) * 2);
  return 1 - smoothstep(3.0, 7.0, error);
}
uint WaterPlaneBits(uint2 packed) { return (packed.x >> 30) | ((packed.y >> 30) << 2); }

float ApplyWaterMaterial(uint4 record, uint key, uint stamp, float3 local, bool legacy, float3 geometric, inout float3 albedo, inout float3 shading) {
  const uint age = WaterAge(stamp, record.x);
  if (record.x == 0 || record.y != key || age >= kWaterLifetime) return 0;
  const float3 n = UnpackWaterRGB(record.w) * 2 - 1;
  const float plane = legacy ? 1 : WaterPlaneTrust(local, n, WaterPlaneBits(record.zw));
  const float trust = plane * smoothstep(0.25, 0.65, dot(geometric, n)) * (1 - smoothstep(0.5 * kWaterLifetime, kWaterLifetime, float(age)));
  const float3 root = UnpackWaterRGB(record.z);
  albedo = lerp(albedo, root * root, trust);
  shading = normalize(lerp(geometric, n, trust));
  return trust;
}
#endif
