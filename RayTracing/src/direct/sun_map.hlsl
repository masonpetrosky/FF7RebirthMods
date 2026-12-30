// The game's shadow map of the whole level, as its own MainStaticShadowPS reads it (docs/recon.md, "The sun's shadow
// map of the level"), copied round the camera into the sky's buffer (sun_map.h) at the draw that has it bound. Our
// scene knows what the game has drawn since the load; this map knows every building there is, so the shade of one the
// player has not come by yet falls as it should (sun_map.hlsli).
// A texel of ours holds the farthest the light comes at 3 x 3 points over it and its neighbours' halves: where it says
// shade, the game's map says it all round.
// SPDX-License-Identifier: MIT

#include "direct/sun_map.h"

Buffer<uint> Loaded : register(t0);    // StaticShadowLoadedTileData: a bit a tile, whether it is in memory
Buffer<int> Tiles : register(t1);      // StaticShadowDepthTileIndices: where a tile's depths are, -1 when it has none
Buffer<uint> Depths : register(t2);    // StaticShadowDepthTileData: 16 bits a texel
Buffer<float2> Ranges : register(t3);  // StaticShadowDepthRanges: a tile's first depth and how far they go (cm)
RWByteAddressBuffer Map : register(u0);

cbuffer Constants : register(b0, space99) {
  float4 to_map[3];  // the header's
  int2 camera;
  float2 fade;
  int4 range;        // StaticShadowDepthTileRange: the first tile and the one past the last, x and y
  int2 first;        // the part's first block, in the level's blocks
  uint level;
  uint with_header;  // the frame's first part writes the header
};

// How far along its way the light comes at a texel of the game's map.
float DepthAt(int2 texel) {
  const int2 tile = int2(texel.x >> kSunMapTileLog2, -(texel.y >> kSunMapTileLog2));  // (its rows go the other way)
  if (any(tile < range.xy) || any(tile >= range.zw)) return kSunMapOpen;
  const uint index = uint((tile.y - range.y) * (range.z - range.x) + tile.x - range.x);
  if (((Loaded[index >> 5] >> (index & 31u)) & 1u) == 0) return kSunMapOpen;
  const int at = Tiles[index];
  if (at < 0) return kSunMapOpen;
  const uint2 inner = uint2(texel) & ((1u << kSunMapTileLog2) - 1u);
  const uint place = (uint(at) << (2u * kSunMapTileLog2)) + (inner.y << kSunMapTileLog2) + inner.x;
  const uint depth = (Depths[place >> 1] >> ((place & 1u) * 16u)) & 0xFFFFu;
  if (depth == 0xFFFFu) return kSunMapOpen;
  const float2 r = Ranges[uint(at)];
  return r.x + r.y * (float(depth) / 65535.0);
}

[numthreads(kSunMapBlock, kSunMapBlock, 1)] void Fill(uint3 id : SV_DispatchThreadID) {
  if (with_header != 0 && all(id == 0)) {
    [unroll] for (uint i = 0; i < 3; ++i) Map.Store4(kSunMapAt + 16u * i, asuint(to_map[i]));
    Map.Store4(kSunMapAt + 48u, uint4(asuint(camera), asuint(fade)));
  }
  const int2 texel = first * int(kSunMapBlock) + int2(id.xy);
  const int size = int(1u << (kSunMapCoarserLog2 * level));  // in the game's texels
  const int2 middle = texel * size + size / 2;
  const int apart = max(size / 2, 1);
  float farthest = -kSunMapOpen;
  [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x) farthest = max(farthest, DepthAt(middle + int2(x, y) * apart));
  Map.Store(SunMapTexelAt(level, texel), asuint(farthest));
}
