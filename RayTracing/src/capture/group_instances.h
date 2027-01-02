// How a scene's environment is handed to the GPU and what comes back (group_instances.hlsl; capture_scene.cpp,
// RecordEnvironment and ReadEnvironment). SPDX-License-Identifier: MIT

#ifndef FF7RT_GROUP_INSTANCES_H
#define FF7RT_GROUP_INSTANCES_H

// The scene's table region starts with its groups, 32 bytes each: the group's first block (rising), its control points,
// their byte offset in our copies, its first prefab entry, its prefabs, its origin (three floats). Behind the room for
// all of them the prefab entries, 32 bytes each: its BLAS (two words, 0: none), its first mesh record, its meshes, its
// bounding sphere's centre (three floats, the prefab's space) and the square of its reach (FF7RT_REACH_FOREVER).
// For the verified Gongaga blade only, bit 31 of the mesh count tags a single mesh and the low bits give
// its MeshInfo byte offset in Copies. Three alternatives follow the group's last real prefab. The first
// alternative's unused centre.x carries the culling scale. Only Place can select these private entries.
#define FF7RT_GROUPS 1024
#define FF7RT_GROUP_BYTES 32
#define FF7RT_PREFABS_AT (FF7RT_GROUPS * FF7RT_GROUP_BYTES)
#define FF7RT_PREFAB_BYTES 32
// A sphere's reach is how far off, in cm and for a view whose projection scales x by 1, the game still draws it: its
// culling pass keeps a control point while 4 r^2 (8/9 M00)^2 / max(1, d^2) is over a least size of the pass's own
// (docs/recon.md, "What the instance table holds"). A prefab whose size is not known reaches everywhere.
#define FF7RT_REACH_FOREVER 1e30f

// Control points are counted and placed in blocks of 64, one thread group each. Per block, in bytes: how many of its
// points are kept to each step and no further (16 counts of a byte), each point's last step (four bits), and the
// block's first instance.
#define FF7RT_BLOCK_POINTS 64
#define FF7RT_BLOCKS 65535
#define FF7RT_BLOCK_BYTES 52
#define FF7RT_BLOCK_LAST_STEPS 16
#define FF7RT_BLOCK_FIRST 48
// Where not every point the game would draw has room, the smallest on screen are left out: at step s those under
// 2^((s - 1) / 2) times the least size. Step 1 is the game's own rule; what has room at no step is cut off.
#define FF7RT_STEPS 16

// What comes back, in the work buffer: the step, the instances placed, the points the game's rule keeps, one word
// unused; then per group its first instance and how many of its points were no rigid placement.
#define FF7RT_ENVIRONMENT_HEADER 16
#define FF7RT_ENVIRONMENT_GROUP 8

#endif
