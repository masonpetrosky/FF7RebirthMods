// Stage 4: the diffuse albedo where a ray hits (docs/plan.md, "Stage 4"): an environment triangle's from its
// material's tile (game_survey.hlsl "Albedo": the game's base colour and metallic, 64 x 64 texels) at the
// triangle's UV, bilinear with wrap (as the game's sampler wraps), filtered in linear: base colour x (1 - metallic).
// Characters and props, and an environment mesh whose material has no tile yet, a neutral grey. Include after
// alpha.hlsli; the includer declares, before including:
//   ByteAddressBuffer AlbedoRecords;  // uint per mesh record (as Records): 0, kAlbedoNone, or kAlbedoTile | tile
//   ByteAddressBuffer AlbedoTiles;    // kAlbedoTileBytes a tile: per texel the base colour sRGB-encoded, 8 bits a
//                                     // channel, metallic in the top 8 bits, row-major
//   uint albedo_tiles;                // the tiles' count
//   uint environment_instances;       // the scene's environment instances: those before this instance index
// The reads are checked against the buffers' sizes as alpha.hlsli's are (a read that would leave its buffer is not
// made: the neutral grey instead).
// SPDX-License-Identifier: MIT

static const float3 kNeutralAlbedo = float3(0.35, 0.35, 0.35);
static const uint kAlbedoSide = 64, kAlbedoTileBytes = kAlbedoSide * kAlbedoSide * 4;

float3 AlbedoFromSrgb(float3 c) { return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4)); }

// A texel of a tile: its base colour (linear) and metallic.
float4 AlbedoTexel(uint tile, uint2 t) {
  const uint texel = (t.y % kAlbedoSide) * kAlbedoSide + t.x % kAlbedoSide;
  const uint v = AlbedoTiles.Load(tile * kAlbedoTileBytes + texel * 4);
  const float4 q = float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) / 255.0;
  return float4(AlbedoFromSrgb(q.rgb), q.a);
}

// The tile a hit's albedo comes from, or ~0 for none (a character or prop, an environment mesh whose material has no
// tile yet, or a read that would leave its buffer); with `soup_slot` its triangle's UV soup slot. The hit: its
// instance's index in the scene's TLAS, its InstanceID, geometry and primitive (a committed hit's, or a candidate's).
uint HitAlbedoTile(uint instance_index, uint instance_id, uint geometry, uint primitive, out uint soup_slot) {
  soup_slot = 0;
  if (instance_index >= environment_instances || (instance_id & kAlphaNoRecord) != 0) return ~0u;
  const uint index = instance_id + geometry;
  if (index >= alpha_records || index < instance_id) return ~0u;
  const uint record = AlbedoRecords.Load(index * 4);
  const uint tile = record & 0x3FFFFFFFu;
  if ((record >> 30) != 3 || tile >= albedo_tiles) return ~0u;
  soup_slot = Records.Load(index * 8) + primitive;
  return soup_slot >= alpha_uv_slots || soup_slot < primitive ? ~0u : tile;
}

// The diffuse albedo of a hit (as HitAlbedoTile's, with its barycentrics): its tile's, or the neutral grey.
float3 HitAlbedo(uint instance_index, uint instance_id, uint geometry, uint primitive, float2 bary) {
  uint soup_slot;
  const uint tile = HitAlbedoTile(instance_index, instance_id, geometry, primitive, soup_slot);
  if (tile == ~0u) return kNeutralAlbedo;
  const float2 f = frac(CandidateUv(soup_slot, bary)) * kAlbedoSide - 0.5;
  const float2 i = floor(f), w = f - i;
  const uint2 t = uint2(int2(i) + kAlbedoSide);  // >= 0: the wrap below
  const float4 a = lerp(AlbedoTexel(tile, t), AlbedoTexel(tile, t + uint2(1, 0)), w.x);
  const float4 b = lerp(AlbedoTexel(tile, t + uint2(0, 1)), AlbedoTexel(tile, t + uint2(1, 1)), w.x);
  const float4 texel = lerp(a, b, w.y);
  return texel.rgb * (1 - texel.a);
}
