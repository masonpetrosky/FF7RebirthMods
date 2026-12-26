// The bits of a game lamp's mark (lamps::Lamp::marked, the 14th word of its record), for lamps.cpp and the shaders
// that read the records. 0, a record no kept list made: lit in full, and nothing known of the frame before.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LAMP_MARKS_H
#define FF7RT_LAMP_MARKS_H

// Its coming, its going or a change of its colour is recent: the probes its light reaches follow it faster.
#define FF7RT_LAMP_MARKED 1u
// The game drew it the frame before too, and it has not changed since.
#define FF7RT_LAMP_STEADY 2u
// The game did not draw it this frame: kept for the bounced light alone.
#define FF7RT_LAMP_NOT_DRAWN 4u
// A camera cut brought it, took it or gave it another light: bits 8-15 the count of the shots then (probes::NewShot).
#define FF7RT_LAMP_CUT 8u
#define FF7RT_LAMP_SHOT_SHIFT 8
// Bits 16-31: the share of its colour the record holds while its bounced light comes in, in 65535ths; 0: all of it.
#define FF7RT_LAMP_SHARE_SHIFT 16
#define FF7RT_LAMP_SHARE_WHOLE 65535

#endif
