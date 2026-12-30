// Private tail of the mask buffer, outside all alpha-mask allocations. A slot
// holds the lamp's two axes and a stamp, followed by a square RGB16F image.
// The stamp changes every time a different lamp takes a slot.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_LAMP_PATTERN_H
#define FF7RT_LAMP_PATTERN_H

#define FF7RT_PATTERN_BIT 0x80000000u
#define FF7RT_PATTERN_SLOTS 256u
#define FF7RT_PATTERN_EDGE 64u
#define FF7RT_PATTERN_BYTES (32u + FF7RT_PATTERN_EDGE * FF7RT_PATTERN_EDGE * 8u)

#endif
