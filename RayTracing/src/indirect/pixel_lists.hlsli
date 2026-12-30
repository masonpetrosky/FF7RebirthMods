// The lists of pixels that a pass leaves for the ones after it, in a buffer of their own (u9; probes.cpp, MakeLists):
// their counts at kPixelListCountAt (16 bytes), then the pixels, packed, from kPixelListAt on (probes.cpp's
// kPixelListOffset the same). RT's GI has one list (probes.hlsl, PixelLight -> PixelLightExtra), the path-traced passes
// two of as many words as there are pixels (path_indirect.hlsl).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_PIXEL_LISTS_HLSLI
#define FF7RT_PIXEL_LISTS_HLSLI

static const uint kPixelListCountAt = 0;
static const uint kPixelListAt = 16;
// After those two lists where each pixel's ray starts in PathAdded, 8 bytes: that start less its surface, x and y in
// halves; z in a half, and in the high half our light there over the exposure (AddedAgainst), bit 31 set where the pixel has a
// start (none: 0).
uint AddedStartAt(uint n_pixels, uint idx) { return kPixelListAt + n_pixels * 8u + idx * 8u; }

#endif
