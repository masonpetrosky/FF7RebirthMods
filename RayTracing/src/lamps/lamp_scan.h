// The buffer in which lamp_scan.hlsl finds what glows in a picture and lamp_scan.cpp reads it. In bytes:
//   0   how many cells of the table have something in them; the frame; how many places were looked at; the GPU's mark
//       when all of it is written
//   LIST   where in the table those cells are, a word each
//   TABLE  the cells (a hash table by the cell's number):
//     word 0      the cell of the world, CELL cm wide, by its number along x, y, z: 10 bits each, and bit 30 set
//     word 1      how many pixels
//     words 2-4   their light toward the camera, r g b (cd; UNIT_CD a cd)
//     word 5      their area as the camera sees it (m^2; UNIT_AREA a m^2)
//     words 6-8   the place within the cell (0 to 1) times the light's luminance, x y z (UNIT_CD)
//     words 9-11  the way the surface faces times that luminance (UNIT_CD, signed)
//   SEEN   for each place looked at how many of its points the camera sees, of FF7RT_SCAN_POINTS
//   COPIES of the lamp asked about: which of the scene's instances its glass is of (its number + 1; 0: none, or it was
//          not seen), and how many others there are of that one's mesh; which of the game's props that is, where it is
//          one (its number in scene_places.h's table under a mark that is never 0; 0: none of them); a word to spare;
//          then where the lamp is in each copy, FF7RT_SCAN_MOST_COPIES at most, and the way it faces (world, cm: six
//          floats)
// The places to look at come in a buffer of their own: LOOKS of them, 16 bytes each, then the lamp asked about at ASK:
// its place and how far round it its glass is, the way it faces, and how far from the camera a copy counts.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_LAMP_SCAN_H
#define FF7RT_LAMP_SCAN_H

#define FF7RT_SCAN_CELLS 2048u
#define FF7RT_SCAN_MOST_CELLS 1536u  // with more of them in use nothing is added: a picture of the sky from close by
#define FF7RT_SCAN_CELL_BYTES 48u
#define FF7RT_SCAN_LOOKS 256u
#define FF7RT_SCAN_POINTS 16u
#define FF7RT_SCAN_LIST_AT 16u
#define FF7RT_SCAN_TABLE_AT (FF7RT_SCAN_LIST_AT + FF7RT_SCAN_CELLS * 4u)
#define FF7RT_SCAN_SEEN_AT (FF7RT_SCAN_TABLE_AT + FF7RT_SCAN_CELLS * FF7RT_SCAN_CELL_BYTES)
#define FF7RT_SCAN_MOST_COPIES 128u
#define FF7RT_SCAN_COPY_BYTES 24u
#define FF7RT_SCAN_COPIES_AT (FF7RT_SCAN_SEEN_AT + FF7RT_SCAN_LOOKS * 4u)
#define FF7RT_SCAN_BYTES (FF7RT_SCAN_COPIES_AT + 16u + FF7RT_SCAN_MOST_COPIES * FF7RT_SCAN_COPY_BYTES)
#define FF7RT_SCAN_ASK_AT (FF7RT_SCAN_LOOKS * 16u)
#define FF7RT_SCAN_ASK_BYTES 32u
// Each side of the picture is gone over in steps of so many pixels, in turn from another one of them.
#define FF7RT_SCAN_STEP 2u
#define FF7RT_SCAN_CELL 50.0          // cm
#define FF7RT_SCAN_UNIT_CD 1048576.0  // (a cell full of MOST_NITS has 1,300 cd)
#define FF7RT_SCAN_UNIT_AREA 268435456.0
#define FF7RT_SCAN_MOST_NITS 3000.0

#endif
