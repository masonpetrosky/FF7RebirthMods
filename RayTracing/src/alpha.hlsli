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
// (taken as not captured), or kMaskMasked | (height - 1) << 21 | (width - 1) << 12 | slot (survey.hpp).
// SPDX-License-Identifier: MIT

static const uint kAlphaSlotBytes = 32768;

#ifndef ALPHA_OUT_OF_RANGE
#define ALPHA_OUT_OF_RANGE()
#endif

// Whether the mask keeps the texel the record's mask has at `uv` (wrapped, as the game's sampler wraps).
bool MaskKeeps(uint record, float2 uv) {
  const uint kind = record >> 30;
  if (kind != 3) return record != 0x40000001u;  // only a transparent mask drops everything
  const uint slot = record & 0xFFFu, width = ((record >> 12) & 0x1FFu) + 1, height = ((record >> 21) & 0x1FFu) + 1;
  if (slot >= alpha_mask_slots) {
    ALPHA_OUT_OF_RANGE();
    return true;
  }
  const float2 f = frac(uv);
  const uint x = min(uint(f.x * width), width - 1), y = min(uint(f.y * height), height - 1);
  const uint t = y * width + x;
  return (Masks.Load(slot * kAlphaSlotBytes + (t >> 5) * 4) >> (t & 31) & 1u) != 0;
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

// Whether an environment instance's candidate triangle is kept (an instance with no record: always).
bool EnvironmentKeeps(uint instance_id, uint geometry, uint primitive, float2 bary) {
  if ((instance_id & kAlphaNoRecord) != 0) return true;
  const uint index = instance_id + geometry;
  if (index >= alpha_records) {
    ALPHA_OUT_OF_RANGE();
    return true;
  }
  const uint2 record = Records.Load2(index * 8);
  if ((record.y >> 30) != 3) return MaskKeeps(record.y, float2(0, 0));
  const uint soup_slot = record.x + primitive;
  if (soup_slot >= alpha_uv_slots || soup_slot < record.x) {
    ALPHA_OUT_OF_RANGE();
    return true;
  }
  return MaskKeeps(record.y, CandidateUv(soup_slot, bary));
}
