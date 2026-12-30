// The alpha test at a ray query's candidate on our environment (docs/plan.md, stage 0 "Foliage and other masked
// materials", design 4), shared by the depth check and its offline test. The includer declares, before including:
//   ByteAddressBuffer Records;  // uint2 per mesh (mesh_records.hlsl): its first triangle's UV soup slot, its mask record
//   ByteAddressBuffer UvSoup;   // 12 bytes per soup slot: three half2 UVs (the decode's)
//   ByteAddressBuffer Masks;    // the mask pool: kMaskSlotBytes per slot, one bit a texel, row-major, 32 a word
//   uint alpha_records, alpha_uv_slots, alpha_mask_slots;  // their sizes: records, UV soup slots, mask slots
// Build 3 (8), after session 27's fault: the buffers are root views (no bounds checks), so an index from a record is
// checked against them first; a read that would leave its buffer is not made, the candidate is kept (opaque: no light
// through it), and ALPHA_OUT_OF_RANGE(), when the includer defines it, counts it.
// An environment instance's ID is its prefab's first mesh record (group_instances.hlsl); its BLAS has one geometry per
// mesh, the mesh's triangles in soup order. Records: 0 not captured, kMaskOpaque, kMaskTransparent, a claim in flight
// (taken as not captured), or kMaskMasked | (height - 1) << 21 | (width - 1) << 12 | slot (survey.hpp). The first word's
// top three bits are a character's alone (kAlphaClothes, kAlphaStrands, kAlphaHair); a soup has far fewer slots.
// SPDX-License-Identifier: MIT

static const uint kAlphaSlotBytes = 32768;

#ifndef ALPHA_OUT_OF_RANGE
#define ALPHA_OUT_OF_RANGE()
#endif

// What a mask has where a ray meets it: whether it keeps the texel there, and all or none of the word that texel is in,
// 32 of them beside one another.
struct MaskTexel {
  bool kept, whole, bare;
};

// The texel the record's mask has at `uv` (wrapped, as the game's sampler wraps).
MaskTexel MaskAt(uint record, float2 uv) {
  MaskTexel texel;
  texel.kept = record != 0x40000001u;  // (only a transparent mask drops everything)
  texel.whole = texel.kept;
  texel.bare = !texel.kept;
  if ((record >> 30) != 3) return texel;
  const uint slot = record & 0xFFFu, width = ((record >> 12) & 0x1FFu) + 1, height = ((record >> 21) & 0x1FFu) + 1;
  if (slot >= alpha_mask_slots) {
    ALPHA_OUT_OF_RANGE();
    return texel;
  }
  const float2 f = frac(uv);
  const uint x = min(uint(f.x * width), width - 1), y = min(uint(f.y * height), height - 1);
  const uint t = y * width + x, word = Masks.Load(slot * kAlphaSlotBytes + (t >> 5) * 4);
  texel.kept = ((word >> (t & 31)) & 1u) != 0;
  texel.whole = word == 0xFFFFFFFFu;
  texel.bare = word == 0;
  return texel;
}

// The candidate's UV: its triangle's three UVs (the decode's halves) at its barycentrics.
float2 CandidateUv(uint soup_slot, float2 bary) {
  const uint3 h = UvSoup.Load3(soup_slot * 12);
  const float2 a = f16tof32(uint2(h.x, h.x >> 16)), b = f16tof32(uint2(h.y, h.y >> 16)),
               c = f16tof32(uint2(h.z, h.z >> 16));
  return a * (1 - bary.x - bary.y) + b * bary.x + c * bary.y;
}

// A character's or prop's instance with no mesh record: bit 23 of its ID (capture_manager.cpp, ProcessDraws). Its BLAS
// is built opaque, but a scene may take an instance written before its section's BLAS was rebuilt non-opaque.
static const uint kAlphaNoRecord = 0x800000u;

// What a mesh record's first word has over the soup slot: a character's cut-out section that the game does not shade as
// hair (draw_pipelines.hpp, DrawLayout::model). That is its clothes, a hood or a coat with a frayed hem, but its fur
// too, its brows, lashes and stubble. The mask tells them apart: strands are a few texels wide with nothing between
// them, and cloth is there all over. Of what the masks keep of 14 such sections, whole words are 87 to 100% on cloth,
// and 0 to 2% on fur, brows and stubble (docs/recon.md, "Cut-out cloth is no hair").
static const uint kAlphaClothes = 0x80000000u;

// ... and one that a second texture cuts out too: fur, whose cards the mask alone leaves whole, and cloth of the same
// material (draw_pipelines.hpp, CutOut). Its opacity is mask * lerp(1, strands, where). It has three masks in slots one
// after the other, the mask, where the strands are and the atlas they are in, and two UV slots a triangle, the first UVs
// and the atlas's (draw_geometry.hlsl).
static const uint kAlphaStrands = 0x40000000u, kAlphaSoupSlot = 0x1FFFFFFFu;

// A hair section with four more slots after its ordinary mask. CopyMask stores 512 x 512 four-bit opacities,
// eight per word. Sample across texel boundaries so a moving lock doesn't project the grid onto the skin.
static const uint kAlphaHair = 0x20000000u;
float HairTexel(uint base, int2 cell) {
  const uint2 p = uint2(cell) & 511u;
  const uint word = Masks.Load(base + p.y * 256 + (p.x >> 3) * 4);
  return float((word >> ((p.x & 7u) * 4)) & 15u) * (1.0 / 15.0);
}

float HairOpacity(uint slot, float2 uv) {
  const uint base = (slot + 1) * kAlphaSlotBytes;
  const float2 pos = frac(uv) * 512 - 0.5;
  const int2 cell = int2(floor(pos));
  const float2 f = frac(pos);
  return lerp(lerp(HairTexel(base, cell), HairTexel(base, cell + int2(1, 0)), f.x),
              lerp(HairTexel(base, cell + int2(0, 1)), HairTexel(base, cell + int2(1, 1)), f.x), f.y);
}

// An instance's candidate triangle where a ray meets it.
struct CutOut {
  MaskTexel texel;  // its mask's (an instance with no record: all there)
  bool clothes;     // kAlphaClothes
  float hair_opacity;  // negative unless this ray asks for coverage and the section supplies it
};

CutOut CutOutAt(uint instance_id, uint geometry, uint primitive, float2 bary, bool coverage = false) {
  CutOut cut;
  cut.hair_opacity = -1;
  cut.texel.kept = cut.texel.whole = true;
  cut.texel.bare = cut.clothes = false;
  if ((instance_id & kAlphaNoRecord) != 0) return cut;
  const uint index = instance_id + geometry;
  if (index >= alpha_records) {
    ALPHA_OUT_OF_RANGE();
    return cut;
  }
  const uint2 record = Records.Load2(index * 8);
  cut.clothes = (record.x & kAlphaClothes) != 0;
  if ((record.y >> 30) != 3) {
    cut.texel = MaskAt(record.y, 0);
    return cut;
  }
  const bool has_strands = (record.x & kAlphaStrands) != 0;
  const uint first = record.x & kAlphaSoupSlot, soup_slot = first + (has_strands ? 2 * primitive : primitive);
  if (soup_slot + 1 >= alpha_uv_slots + (has_strands ? 0 : 1) || soup_slot < first) {
    ALPHA_OUT_OF_RANGE();
    return cut;
  }
  const float2 uv = CandidateUv(soup_slot, bary);
  if (coverage && (record.x & kAlphaHair) != 0) {
    const uint slot = record.y & 0xFFFu;
    if (slot + 4 < alpha_mask_slots) {
      cut.hair_opacity = HairOpacity(slot, uv);
      cut.texel.kept = cut.hair_opacity > 0;
      return cut;
    }
    ALPHA_OUT_OF_RANGE();  // fall back to the ordinary mask
  }
  cut.texel = MaskAt(record.y, uv);
  if (has_strands) {
    const MaskTexel where = MaskAt(record.y + 1, uv), strands = MaskAt(record.y + 2, CandidateUv(soup_slot + 1, bary));
    cut.texel.kept = cut.texel.kept && (strands.kept || !where.kept);
    cut.texel.whole = cut.texel.whole && (strands.whole || where.bare);
    cut.texel.bare = cut.texel.bare || (strands.bare && where.whole);
  }
  return cut;
}

// Whether a candidate triangle is kept. `cloth`: it is a character's, and its clothes'.
bool EnvironmentKeeps(uint instance_id, uint geometry, uint primitive, float2 bary, out bool cloth) {
  const CutOut cut = CutOutAt(instance_id, geometry, primitive, bary);
  cloth = cut.clothes && cut.texel.whole;
  return cut.texel.kept;
}

bool EnvironmentKeeps(uint instance_id, uint geometry, uint primitive, float2 bary) {
  bool cloth;
  return EnvironmentKeeps(instance_id, geometry, primitive, bary, cloth);
}

// Whether light goes on through a cut-out surface that a ray from a character's skin, eyes or strands meets
// (hair_light.hlsli): another of its strands. `contribution`: its instance's (bit 0 a character's: draw_geometry.hlsl);
// `cloth`: EnvironmentKeeps'.
bool StrandsAt(uint contribution, bool cloth) { return (contribution & 1u) != 0 && !cloth; }
