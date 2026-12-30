// Our copy of the game's table of its props (View_PrimitiveSceneData), drawn or not: where each one stands, and the box
// of its mesh, by which the props of one mesh are known. draw_geometry.hlsl (ScenePlaces) writes it, lamp_scan.hlsl
// asks it. In bytes:
//   0    how many entries it has
//   AT   the entries: the mesh's x, y and z axis in the world, a row of four floats each, their fourth the place's x, y
//        and z; then the least and the greatest corner of the mesh's box, in the mesh's space (cm)
// SPDX-License-Identifier: MIT

#ifndef FF7RT_SCENE_PLACES_H
#define FF7RT_SCENE_PLACES_H

#define FF7RT_PLACES_MOST 16384u
#define FF7RT_PLACES_AT 16u
#define FF7RT_PLACE_BYTES 72u
#define FF7RT_PLACES_BYTES (FF7RT_PLACES_AT + FF7RT_PLACES_MOST * FF7RT_PLACE_BYTES)
// The game's own table: so many rows of four floats an entry (Unreal 4.26's FPrimitiveSceneShaderData, with one row of
// the material's own numbers), LocalToWorld from the first on, LocalObjectBoundsMin and Max from this one.
#define FF7RT_PRIMITIVE_ROWS 28u
#define FF7RT_PRIMITIVE_BOX 23u

#endif
