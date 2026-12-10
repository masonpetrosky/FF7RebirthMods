// The glow lights' find (src/glow.hlsl) and its reading on the CPU (src/glow.cpp): the work buffer's layout, shared
// by HLSL and C++.
//   [0, 16)        the header: the glowing instances found (a counter: may pass FF7RT_GLOW_MAX_FOUND), the find's
//                  stamp (its frame), the pieces made (a counter: may pass FF7RT_GLOW_MAX_PIECES), -
//   FOUND_AT       the found list: uint4 each {instance (from the scene's first character or prop), section slot
//                  (bit 31: a cut-out material, two-sided), first soup triangle, triangles}
//   OUT_AT         the pieces, FF7RT_GLOW_PIECE_BYTES each (a found instance cut into at most FF7RT_GLOW_CELLS):
//                    +0   its centre (world, cm: the centroid of its area), its radius (cm: to its farthest corner)
//                    +16  its section's glow (absolute nits), its area (cm^2, the instance's scale in it)
//                    +32  its axis (unit: the most distinct direction of its faces' normals), the area it shows along
//                         the axis (cm^2: its front faces' projected area, seen from the axis's side)
//                    +48  the area it shows against the axis, the mean of what it shows across it (cm^2), its key
//                         (the section's slot << 6 | its cell), its found instance (an index into the found list)
//                    +64  how open it is along its axis, against it and across it (glow_open.hlsl: 0-1; 1 where
//                         the find had no scene to look in), -
//                    +80  its box (world, cm): its least corner, -, its most corner, - (glow.hpp's Box: the bounds of
//                         its surface in its cell, a margin out within the cell; a hit on its section is its light
//                         where it is in the box; the cells part the instance's box, whose outer sides stand
//                         FF7RT_GLOW_BOX_MARGIN out: a flat prop lies on one)
// The readback ring's slot is the header then the pieces (FF7RT_GLOW_SLOT_BYTES).
// The glow lights in the lamps' upload slot (probes::UploadLamps; glow_lights.hlsli reads them): after the lamps and
// their grid, from FF7RT_GLOW_BOXES_AT (lamps::kMaxGiven x 64 + lamps::kGridMaxBytes: probes.cpp asserts it), their
// pieces' boxes, FF7RT_GLOW_BOX_BYTES a light (room for FF7RT_GLOW_MAX_LIGHTS); from FF7RT_GLOW_LIGHTS_AT the
// lights, at most FF7RT_GLOW_MAX_LIGHTS of 64 bytes (glow.hpp's form; over its inv_radius, which no shader reads,
// its learned factor: probes::UploadLamps's glow_scale), then their tree (glow::BuildTree: 2 n - 1
// nodes of FF7RT_GLOW_NODE_BYTES for n lights, the root first, a node's two children side by side):
//   +0   its sphere: its centre (world, cm), its radius (cm; round its lights' spheres)
//   +16  its light (the sum of its lights' most: glow luminance x the most a light shows x its most open side's
//        openness; nits cm^2), the axis of its cone (three unorm10, x low: q / 511.5 - 1), its cone's term (the
//        sine of the half angle of the directions its lights' faces show, past 90 degrees 1 + the excess in right
//        angles: 2 every way; with margins for the axis's rounding and the cones' arithmetic: glow_lights.hlsli's
//        GlowImportance), its child word: bit 31 a leaf, its light's index
//        in the low 30 bits; else its first child's index there (the second the next); bit 30 two-sided (the cone
//        mirrored too).
// The tree's pairs of children start 64-byte aligned (FF7RT_GLOW_LIGHTS_AT is 32 past a multiple of 64 and the pairs
// start at node 1).
// What the pixel pass's glow samples met (R4, docs/plan.md: in its work buffer, floor.hlsli's kGlowSeenAt; copied
// into glow.cpp's readback ring, FF7RT_GLOW_SEEN_BYTES): a header {the frame's low 16 bits | 0x10000 (PixelBegin's
// mark), the glow lights given, -, -}, then for each light by its index {the samples that picked it, those of them
// whose direction met its box over the horizon, those that met it}, at the base pass's floor-fit stride (a sixteenth
// of the pixels), in FF7RT_GLOW_SEEN_STRIPES copies, a pixel's by its place: copy s of light i's at
// 16 + (s * FF7RT_GLOW_MAX_LIGHTS + i) * 12 (session 111, by turns on 9367: one copy cost the glow pass 0.01-0.02 ms
// more than four or sixteen, which cost alike; the add-on sums every copy of each given light it reads, a frame, so
// four). A section glows from FF7RT_GLOW_MIN_NITS
// (luminance, absolute nits): the find's and the rays' rule (a ray's first hit on such a prop takes none of its glow
// while glow lights are given: their light is added at the pixel).
// SPDX-License-Identifier: MIT

#ifndef FF7RT_GLOW_SHARED_H
#define FF7RT_GLOW_SHARED_H

#define FF7RT_GLOW_MAX_FOUND 1024
#define FF7RT_GLOW_MAX_PIECES 2048
#define FF7RT_GLOW_CELLS 64
#define FF7RT_GLOW_FOUND_AT 16
#define FF7RT_GLOW_OUT_AT (FF7RT_GLOW_FOUND_AT + FF7RT_GLOW_MAX_FOUND * 16)
#define FF7RT_GLOW_PIECE_BYTES 112
#define FF7RT_GLOW_WORK_BYTES (FF7RT_GLOW_OUT_AT + FF7RT_GLOW_MAX_PIECES * FF7RT_GLOW_PIECE_BYTES)
#define FF7RT_GLOW_SLOT_BYTES (16 + FF7RT_GLOW_MAX_PIECES * FF7RT_GLOW_PIECE_BYTES)
#define FF7RT_GLOW_MAX_LIGHTS 1024
#define FF7RT_GLOW_BOXES_AT 163872
#define FF7RT_GLOW_BOX_BYTES 32
#define FF7RT_GLOW_LIGHTS_AT (FF7RT_GLOW_BOXES_AT + FF7RT_GLOW_MAX_LIGHTS * FF7RT_GLOW_BOX_BYTES)
#define FF7RT_GLOW_BOX_MARGIN 1.0f  // cm
#define FF7RT_GLOW_NODE_BYTES 32
#define FF7RT_GLOW_TREE_MAX_BYTES ((2 * FF7RT_GLOW_MAX_LIGHTS - 1) * FF7RT_GLOW_NODE_BYTES)
#define FF7RT_GLOW_LEAF 0x80000000u
#define FF7RT_GLOW_TWO_SIDED 0x40000000u
#define FF7RT_GLOW_INDEX 0x3FFFFFFFu
#define FF7RT_GLOW_MIN_NITS 5.0f
#define FF7RT_GLOW_OPEN_RAYS 16      // glow_open.hlsl: rays a side of a piece
#define FF7RT_GLOW_OPEN_REACH 30.0f  // cm: ... out to its radius, at most this
#define FF7RT_GLOW_SEEN_STRIPES 4
#define FF7RT_GLOW_SEEN_BYTES (16 + FF7RT_GLOW_SEEN_STRIPES * FF7RT_GLOW_MAX_LIGHTS * 12)

#endif
