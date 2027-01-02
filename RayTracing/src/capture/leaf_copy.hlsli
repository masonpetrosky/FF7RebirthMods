// SPDX-License-Identifier: MIT
// Identify only the two masks independently qualified against the RenderDoc dump.
// No images from disk, no assumed descriptor indexes. One bank per mip chain.
#include "lighting/leaf_layout.h"
static const uint kLeafTail = FF7RT_PATTERN_SLOTS * FF7RT_PATTERN_BYTES;
// Offset within a chain, indexed by log2(side) from 1 through 2048.
static const uint kLeafMip[12] = {0, 512, 1024, 2048, 4096, 8192, 16384, 32768, 65536, 131072, 393216, 1441792};
uint LeafTag(Texture2D<float4> mask, uint mip) {
  uint w0, h0, levels;
  mask.GetDimensions(0, w0, h0, levels);
  bool accepted = false;
  if (w0 == 2048 && h0 == w0 && mip == 2 && levels == 12) {
    accepted = uint(round(mask.Load(int3(499, 481, 2)).x * 65535.0)) == 13364u &&
               uint(round(mask.Load(int3(410, 321, 2)).x * 65535.0)) == 13824u &&
               uint(round(mask.Load(int3(403, 71, 2)).x * 65535.0)) == 45541u &&
               uint(round(mask.Load(int3(503, 493, 2)).x * 65535.0)) == 27364u &&
               uint(round(mask.Load(int3(480, 460, 2)).x * 65535.0)) == 26354u &&
               uint(round(mask.Load(int3(346, 254, 2)).x * 65535.0)) == 8553u;
    if (accepted) return FF7RT_LEAF_TAG;
  }
  if (w0 == 64 && h0 == w0 && mip == 0 && levels == 7) {
    accepted = uint(round(mask.Load(int3(19, 7, 0)).x * 65535.0)) == 10280u &&
               uint(round(mask.Load(int3(19, 17, 0)).x * 65535.0)) == 53970u &&
               uint(round(mask.Load(int3(63, 22, 0)).x * 65535.0)) == 8928u &&
               uint(round(mask.Load(int3(39, 28, 0)).x * 65535.0)) == 41120u &&
               uint(round(mask.Load(int3(33, 37, 0)).x * 65535.0)) == 27524u &&
               uint(round(mask.Load(int3(41, 49, 0)).x * 65535.0)) == 22324u &&
               uint(round(mask.Load(int3(17, 56, 0)).x * 65535.0)) == 11051u &&
               uint(round(mask.Load(int3(57, 63, 0)).x * 65535.0)) == 18758u;
    if (accepted) return FF7RT_BLADE_TAG | 6u;
  }
  if (w0 == 128 && h0 == w0 && mip == 0 && levels == 8) {
    accepted = uint(round(mask.Load(int3(39, 15, 0)).x * 65535.0)) == 9509u &&
               uint(round(mask.Load(int3(108, 36, 0)).x * 65535.0)) == 46631u &&
               uint(round(mask.Load(int3(25, 47, 0)).x * 65535.0)) == 22616u &&
               uint(round(mask.Load(int3(13, 58, 0)).x * 65535.0)) == 41877u &&
               uint(round(mask.Load(int3(66, 76, 0)).x * 65535.0)) == 36548u &&
               uint(round(mask.Load(int3(26, 101, 0)).x * 65535.0)) == 50886u &&
               uint(round(mask.Load(int3(78, 113, 0)).x * 65535.0)) == 26680u &&
               uint(round(mask.Load(int3(115, 126, 0)).x * 65535.0)) == 8738u;
    if (accepted) return FF7RT_BLADE_TAG | 7u;
  }
  if (w0 == 256 && h0 == w0 && mip == 0 && levels == 9) {
    accepted = uint(round(mask.Load(int3(80, 31, 0)).x * 65535.0)) == 12079u &&
               uint(round(mask.Load(int3(232, 75, 0)).x * 65535.0)) == 34181u &&
               uint(round(mask.Load(int3(189, 96, 0)).x * 65535.0)) == 17362u &&
               uint(round(mask.Load(int3(51, 118, 0)).x * 65535.0)) == 45595u &&
               uint(round(mask.Load(int3(132, 155, 0)).x * 65535.0)) == 56283u &&
               uint(round(mask.Load(int3(58, 205, 0)).x * 65535.0)) == 37384u &&
               uint(round(mask.Load(int3(226, 228, 0)).x * 65535.0)) == 10794u &&
               uint(round(mask.Load(int3(228, 252, 0)).x * 65535.0)) == 9252u;
    if (accepted) return FF7RT_BLADE_TAG | 8u;
  }
  if (w0 == 512 && h0 == w0 && mip == 0 && levels == 10) {
    accepted = uint(round(mask.Load(int3(331, 63, 0)).x * 65535.0)) == 12336u &&
               uint(round(mask.Load(int3(417, 153, 0)).x * 65535.0)) == 10989u &&
               uint(round(mask.Load(int3(333, 195, 0)).x * 65535.0)) == 10224u &&
               uint(round(mask.Load(int3(172, 237, 0)).x * 65535.0)) == 41985u &&
               uint(round(mask.Load(int3(456, 315, 0)).x * 65535.0)) == 10387u &&
               uint(round(mask.Load(int3(417, 413, 0)).x * 65535.0)) == 45625u &&
               uint(round(mask.Load(int3(459, 459, 0)).x * 65535.0)) == 53971u &&
               uint(round(mask.Load(int3(85, 504, 0)).x * 65535.0)) == 13260u;
    if (accepted) return FF7RT_BLADE_TAG | 9u;
  }
  return 0;
}
groupshared uint g_leafTag;
groupshared uint g_leafWrites;
void LeafCopy(Texture2D<float4> mask, uint slot, uint capacity, uint3 level, uint tid) {
  const uint head = capacity * kSlotBytes + kLeafTail;
  if (tid == 0) {
    g_leafTag = LeafTag(mask, level.z);
    Masks.Store(head + slot * 4, g_leafTag);
    g_leafWrites = 0;
    if (g_leafTag != 0) {
      // Each chain level has one writer across all possible duplicate claims.
      for (uint l = 0; l <= (g_leafTag & 15u); l++) {
        uint old;
        uint at = head + 16384 + ((g_leafTag & 0x200u) != 0 ? 64u : 0u) + 4 * l;
        Masks.InterlockedCompareExchange(at, 0u, 1u, old);
        if (old == 0) g_leafWrites |= 1u << l;
      }
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (g_leafWrites == 0) return;
  uint base = head + FF7RT_LEAF_HEAD + ((g_leafTag & 0x200u) != 0 ? FF7RT_LEAF_BLADE_AT : 0u);
  uint m0 = g_leafTag & 15u;
  [loop] for (uint m = 0; m <= m0; m++) {
    if ((g_leafWrites & (1u << (m0 - m))) == 0) continue;
    uint dim = 1u << (m0 - m);
    uint at = base + kLeafMip[m0 - m];
    const uint words = (dim + 3u) / 4u;
    [loop] for (uint t = tid; t < words * dim; t += 256u) {
      uint2 p = uint2((t % words) * 4, t / words);
      uint v = 0;
      [unroll] for (uint i = 0; i < 4; i++) {
        const uint x = min(p.x + i, dim - 1);
        v |= uint(round(saturate(mask.Load(int3(x, p.y, m)).x) * 255.0)) << (8 * i);
      }
      Masks.Store(at + p.y * max(dim, 256u) + p.x, v);
    }
  }
}
