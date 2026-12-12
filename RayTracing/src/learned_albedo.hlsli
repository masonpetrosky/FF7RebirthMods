// An environment mesh's albedo learned where the game shows it (docs/plan.md, "A place first seen"): while its material
// has no tile (its record's kind 0, not captured yet, or 1, captured without a base colour: survey.hpp), the mesh's
// record carries the G-buffer's base colour x (1 - metallic) at its pixels, blended over the samplings
// (section_albedo.hlsli, LearnEnvironmentAlbedo), and our rays take that in place of the neutral grey: a place first
// seen stands in its own colours from its first frame on screen, not in a grey that is brighter than most of the
// game's until its capture lands. Bit 29 marks a learned colour; three 9-bit channels, square-root coded (finer steps
// at the dark colours most of the game's are), in bits 0-26. albedo.hlsli reads it; section_albedo.hlsli writes it.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LEARNED_ALBEDO_HLSLI
#define FF7RT_LEARNED_ALBEDO_HLSLI

static const uint kAlbedoLearned = 0x20000000u;  // survey.hpp kAlbedoLearned

// Whether `record` (a mesh's albedo record) carries a learned colour: a record without a tile, its bit 29 set.
bool AlbedoLearned(uint record) { return (record >> 30) < 2 && (record & kAlbedoLearned) != 0; }

// The learned colour (linear) of a record AlbedoLearned names.
float3 LearnedAlbedo(uint record) {
  const float3 c = float3(record & 511u, (record >> 9) & 511u, (record >> 18) & 511u) * (1.0 / 511.0);
  return c * c;
}

// A record of kind `kind_bits` (its top two bits, as they were) carrying the learned colour `albedo` (linear).
uint LearnedRecord(uint kind_bits, float3 albedo) {
  const uint3 c = uint3(sqrt(saturate(albedo)) * 511.0 + 0.5);
  return (kind_bits & 0xC0000000u) | kAlbedoLearned | c.x | (c.y << 9) | (c.z << 18);
}

#endif  // FF7RT_LEARNED_ALBEDO_HLSLI
