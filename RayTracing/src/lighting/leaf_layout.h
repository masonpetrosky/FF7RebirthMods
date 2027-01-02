// Opacity copies follow the alpha slots and lamp patterns in the mask pool.
// Rows must align to 256 bytes and level offsets to 512 bytes.
// SPDX-License-Identifier: MIT
#ifndef FF7RT_LEAF_LAYOUT_H
#define FF7RT_LEAF_LAYOUT_H
#include "lamps/lamp_pattern.h"
#define FF7RT_LEAF_HEAD 32768u
#define FF7RT_LEAF_BLADE_AT 5636096u
#define FF7RT_LEAF_BLADE_BYTES 393216u
#define FF7RT_LEAF_LEVELS 0x03ff0fffu
#define FF7RT_LEAF_TAG 0x4c46010bu
#define FF7RT_BLADE_TAG 0x4c460200u
#endif
