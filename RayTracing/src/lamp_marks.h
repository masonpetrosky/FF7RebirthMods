// The bits of a game lamp's mark (lamps::Lamp::marked, the 14th word of its record) and of its grid's cells, for
// lamps.cpp and the shaders that read the records. 0, a record no kept list made: lit in full. SPDX-License-Identifier:
// MIT

#ifndef FF7RT_LAMP_MARKS_H
#define FF7RT_LAMP_MARKS_H

// Its coming, its going or a change of its colour is recent: the probes its light reaches follow it faster.
#define FF7RT_LAMP_MARKED 1u
// It came, went, moved or gives another light a moment ago, by more than a flame's flicker: the bounce cache's cells it
// reaches forget sooner (bounce_watch.hlsli). A shorter while than the mark above.
#define FF7RT_LAMP_TELLS 2u
// The game did not draw it this frame: kept for the bounced light alone.
#define FF7RT_LAMP_NOT_DRAWN 4u
// A camera cut brought it, took it or gave it another light: bits 8-15 the count of the shots then (probes::NewShot).
#define FF7RT_LAMP_CUT 8u
#define FF7RT_LAMP_SHOT_SHIFT 8
// Bits 16-31: the share of its colour the record holds while its bounced light comes in, in 65535ths; 0: all of it.
#define FF7RT_LAMP_SHARE_SHIFT 16
#define FF7RT_LAMP_SHARE_WHOLE 65535

// The two words of a cell in the lamps' grid (lamps.hpp, BuildGrid): its first entry, and over it how many lamps' own
// light reaches it; then how many of those have no other light, how many lamps' light beside their own reaches it, and
// how many are gone (so many or more).
#define FF7RT_LAMP_CELL_OWN_SHIFT 16
// Top bit of the first word. A broad, bright lamp is changing here (PathIndirectChar).
#define FF7RT_LAMP_CELL_BROAD 0x80000000u
#define FF7RT_LAMP_CELL_LIFTED_SHIFT 11
#define FF7RT_LAMP_CELL_GONE_SHIFT 22
#define FF7RT_LAMP_CELL_MOST 2047u
#define FF7RT_LAMP_CELL_MOST_GONE 1023u

#endif
