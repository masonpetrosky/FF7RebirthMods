// The lists of pixels that a pass leaves for the ones after it, in a buffer of their own (u9; probes.cpp, MakeLists):
// their counts at kPixelListCountAt (16 bytes), the pixel passes' glow counts at kGlowSeenAt (glow_shared.h), then the
// pixels, packed, from kPixelListAt on (probes.cpp's kPixelListOffset the same). RT's GI has one list (probes.hlsl,
// PixelLight -> PixelLightExtra), the path-traced passes two of as many words as there are pixels (path_indirect.hlsl).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_PIXEL_LISTS_HLSLI
#define FF7RT_PIXEL_LISTS_HLSLI

#include "glow_shared.h"

static const uint kPixelListCountAt = 0;
static const uint kGlowSeenAt = 16;
static const uint kPixelListAt = kGlowSeenAt + FF7RT_GLOW_SEEN_BYTES;
// After those two lists each pixel's start for the glow pass (PathGlow), 8 bytes: its rays' start less its surface, x
// and y in halves; z in a half, and in the high half the bake's luminance over the exposure, bit 31 set where the pixel
// takes a glow sample (none: 0).
uint GlowStartAt(uint n_pixels, uint idx) { return kPixelListAt + n_pixels * 8u + idx * 8u; }

#endif
