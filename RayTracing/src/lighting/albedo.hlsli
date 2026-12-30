// Stage 4: the diffuse albedo where a ray hits (docs/plan.md, "Stage 4"), by the hit's albedo record (beside its mesh
// record: InstanceID + geometry):
//   - an environment mesh's material tile (game_survey.hlsl "Albedo": the game's base colour and metallic, 64 x 64
//     texels) at the triangle's UV, bilinear with wrap (as the game's sampler wraps), filtered in linear: base colour
//     x (1 - metallic);
//   - a character's or prop's section: its average as the G-buffer shows it (section_albedo.hlsli), once it was seen;
//   - an environment mesh whose material has no tile (not captured yet, or captured without a base colour): its own
//     colour as the G-buffer showed it where it was seen (learned_albedo.hlsli), once it was;
//   - otherwise (no record, such a mesh not seen yet, a section not seen yet) a neutral grey.
// Include after alpha.hlsli; the includer declares, before including:
//   ByteAddressBuffer AlbedoRecords;  // uint per mesh record (as Records): 0, kAlbedoNone, kAlbedoTile | tile, or
//                                     // kAlbedoSection | slot
//   ByteAddressBuffer AlbedoTiles;    // kAlbedoTileBytes a tile: per texel the base colour sRGB-encoded, 8 bits a
//                                     // channel, metallic in the top 8 bits, row-major
//   ByteAddressBuffer SectionAlbedo;  // section_albedo.hlsli's slots (64 bytes: albedo average+sums, emissive average+sums)
//   uint albedo_tiles, section_slots; // their counts
// The reads are checked against the buffers' sizes as alpha.hlsli's are (a read that would leave its buffer is not
// made: the neutral grey instead).
// SPDX-License-Identifier: MIT

static const float3 kNeutralAlbedo = float3(0.35, 0.35, 0.35);
static const uint kAlbedoSide = 64, kAlbedoTileBytes = kAlbedoSide * kAlbedoSide * 4;
static const uint kAlbedoKindSection = 2, kAlbedoKindTile = 3;  // a record's top two bits (survey.hpp)
#include "geometry/learned_albedo.hlsli"

float3 AlbedoFromSrgb(float3 c) { return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)); }

// A texel of a tile: its base colour (linear) and metallic.
float4 AlbedoTexel(uint tile, uint2 t) {
  const uint texel = (t.y % kAlbedoSide) * kAlbedoSide + t.x % kAlbedoSide;
  const uint v = AlbedoTiles.Load(tile * kAlbedoTileBytes + texel * 4);
  const float4 q = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;
  return float4(AlbedoFromSrgb(q.rgb), q.a);
}

// A hit's albedo record (its InstanceID and geometry: a committed hit's, or a candidate's); 0 for none.
uint HitAlbedoRecord(uint instance_id, uint geometry) {
  if ((instance_id & kAlphaNoRecord) != 0) return 0;
  const uint index = instance_id + geometry;
  if (index >= alpha_records || index < instance_id) return 0;
  return AlbedoRecords.Load(index * 4);
}

// The diffuse albedo of a hit: its InstanceID, geometry, primitive and barycentrics.
float3 HitAlbedo(uint instance_id, uint geometry, uint primitive, float2 bary) {
  const uint record = HitAlbedoRecord(instance_id, geometry);
  const uint kind = record >> 30, index = record & 0x3FFFFFFFu;
  if (kind == kAlbedoKindSection) {
    if (index >= section_slots) return kNeutralAlbedo;
    const float4 average = asfloat(SectionAlbedo.Load4(index * 64));
    return average.w > 0 ? average.rgb : kNeutralAlbedo;
  }
  if (AlbedoLearned(record)) return LearnedAlbedo(record);
  if (kind != kAlbedoKindTile || index >= albedo_tiles) return kNeutralAlbedo;
  const uint soup_slot = Records.Load((instance_id + geometry) * 8) + primitive;
  if (soup_slot >= alpha_uv_slots || soup_slot < primitive) return kNeutralAlbedo;
  const float2 f = frac(CandidateUv(soup_slot, bary)) * kAlbedoSide - 0.5;
  const float2 i = floor(f), w = f - i;
  const uint2 t = uint2(int2(i) + kAlbedoSide);  // >= 0: the wrap below
  const float4 a = lerp(AlbedoTexel(index, t), AlbedoTexel(index, t + uint2(1, 0)), w.x);
  const float4 b = lerp(AlbedoTexel(index, t + uint2(0, 1)), AlbedoTexel(index, t + uint2(1, 1)), w.x);
  const float4 texel = lerp(a, b, w.y);
  return texel.rgb * saturate(1 - texel.a);  // (255 of 255 comes to a hair over 1)
}

// Fast 1-tap nearest material fetch returning diffuse albedo, linear base_color, and metallic (zero extra loads
// over HitAlbedoFast) so glossy reflection hits on metals can launch a 2nd specular bounce with true F0.
float3 HitMaterialFast(uint instance_id, uint geometry, uint primitive, float2 bary, out float3 base_color,
                       out float metallic, out bool learned_section) {
  learned_section = false;
  base_color = kNeutralAlbedo;
  metallic = 0.0;
  const uint record = HitAlbedoRecord(instance_id, geometry);
  const uint kind = record >> 30, index = record & 0x3FFFFFFFu;
  if (kind == kAlbedoKindSection) {
    if (index >= section_slots) return kNeutralAlbedo;
    const float4 average = asfloat(SectionAlbedo.Load4(index * 64));
    learned_section = average.w > 0;
    base_color = average.w > 0 ? average.rgb : kNeutralAlbedo;
    return base_color;
  }
  if (AlbedoLearned(record)) {
    base_color = LearnedAlbedo(record);
    return base_color;
  }
  if (kind != kAlbedoKindTile || index >= albedo_tiles) return kNeutralAlbedo;
  const uint soup_slot = Records.Load((instance_id + geometry) * 8) + primitive;
  if (soup_slot >= alpha_uv_slots || soup_slot < primitive) return kNeutralAlbedo;
  const float2 uv = frac(CandidateUv(soup_slot, bary));
  const uint2 t = min(uint2(uv * kAlbedoSide), kAlbedoSide - 1);
  const uint v = AlbedoTiles.Load(index * kAlbedoTileBytes + (t.y * kAlbedoSide + t.x) * 4);
  const float4 q = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) * (1.0 / 255.0);
  base_color = q.rgb * (q.rgb * (0.305306011 * q.rgb + 0.682171111) + 0.012522878);
  metallic = q.a;
  return base_color * saturate(1.0 - metallic);  // (255 of 255 comes to a hair over 1: light below 0)
}

float3 HitMaterialFast(uint instance_id, uint geometry, uint primitive, float2 bary, out float3 base_color,
                       out float metallic) {
  bool learned_section;
  return HitMaterialFast(instance_id, geometry, primitive, bary, base_color, metallic, learned_section);
}

// Fast 1-tap nearest albedo with cubic sRGB-to-linear fit (max error ~0.0005, zero pow() calls, 1 load instead of 4)
// for Monte Carlo bounce hits (GatherRayAt). Exact HitAlbedo stays for albedo_test and path_trace.hlsli.
float3 HitAlbedoFast(uint instance_id, uint geometry, uint primitive, float2 bary) {
  float3 base_color;
  float metallic;
  return HitMaterialFast(instance_id, geometry, primitive, bary, base_color, metallic);
}

// Learned average emitted radiance (linear absolute nits) for a character/prop section; 0 for environment or unlit.
float3 HitEmissive(uint instance_id, uint geometry) {
  const uint record = HitAlbedoRecord(instance_id, geometry);
  if ((record >> 30) != kAlbedoKindSection) return 0;
  const uint index = record & 0x3FFFFFFFu;
  if (index >= section_slots) return 0;
  const float4 em = asfloat(SectionAlbedo.Load4(index * 64 + 32));
  return em.w > 0 ? em.rgb : 0;
}
