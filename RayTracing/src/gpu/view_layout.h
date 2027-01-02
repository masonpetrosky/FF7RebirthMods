// The members of the game's View uniform buffer that our code reads, by byte offset: the same in every shader of the
// game (docs/recon.md, "The View uniform buffer"). C++ and HLSL both include this file. The add-on checks every one of
// them in the reflection of each game shader whose View it reads (game_passes.cpp: ViewLayoutMatches, at the base
// pass, the characters' and props' vertex shaders and the sun's light pixel shader) and leaves a pipeline alone when
// one differs; tests/view_layout_test.cpp runs the same checks on the shaders dumped from the Kalm capture.
// SPDX-License-Identifier: MIT

#ifndef FF7RT_VIEW_LAYOUT_H
#define FF7RT_VIEW_LAYOUT_H

#define FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP 0           // float4x4 (stage 5's lamps: the view's frustum, on the CPU)
#define FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD 768         // float4x4 (the jittered projection, inverted)
#define FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN 1216  // float3
#define FF7RT_VIEW_PRE_VIEW_TRANSLATION 1248            // float3: world + this = translated world
#define FF7RT_VIEW_RECT_MIN 2528                        // float4
#define FF7RT_VIEW_TEMPORAL_SAMPLER_BIAS 2480           // float4: the masked prepass reads .w
#define FF7RT_VIEW_TEMPORAL_AA_JITTER \
  2464  // float4: the projection's jitter in clip space, .xy this frame's, .zw the last's
#define FF7RT_VIEW_SIZE_AND_INV_SIZE 2544  // float4
#define FF7RT_VIEW_PRE_EXPOSURE 2628       // float (read on the CPU at SampleGI's dispatch; by the lamps' shadows)
#define FF7RT_VIEW_STATE_FRAME_INDEX 2800  // uint: the frame the View belongs to
#define FF7RT_VIEW_CAMERA_CUT 2812         // float: not 0 in the first frame after a camera cut (read on the CPU)
#define FF7RT_VIEW_AMBIENT_MODIFIER 3008   // float View_LightModifierEnvironmentLight (read on the CPU at SampleGI)
// What the game's sun shader scales its light by (sun_scale.hlsli and .hpp; the sun's light pixel shader alone is asked
// for them).
#define FF7RT_VIEW_WORLD_CAMERA_ORIGIN 1200  // float3
#define FF7RT_VIEW_SUN_MODIFIER 3012         // float View_LightModifierDirectionalLight
#define FF7RT_VIEW_FOG_CONTEXTS 3524         // int View_NumberOfFogContext
#define FF7RT_VIEW_FOG_REGIONS 3792          // float4[4] View_FogContextRegionContext: centre in the world, radius
#define FF7RT_VIEW_FOG_LIGHTS 3856           // float4[4] View_FogContextLightContext: x the sun's scale within
// Where in the game's volume of mist a point of the view lies (mist.hlsl; its fog pass alone is asked for them).
#define FF7RT_VIEW_MIST_GRID 4384    // float3 View_VolumetricFogGridSize: points across, down and deep
#define FF7RT_VIEW_MIST_DEPTHS 4416  // float3 View_VolumetricFogGridZParameter: slice = log2(depth * x + y) * z
#define FF7RT_VIEW_MIST_SCALE 4448   // float3 View_VolumetricFogGridCoordinateSolver: the part of the texture in use
#define FF7RT_VIEW_MIST_LEAST 4464   // float3 View_VolumetricFogGridCoordinateMinimum
#define FF7RT_VIEW_MIST_MOST 4480    // float3 View_VolumetricFogGridCoordinateMaximum

// The same as rows of float4: our shaders declare the View as `float4 ViewRows[FF7RT_VIEW_ROWS]` (the check copies
// those rows).
#define FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP (FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP / 16)  // rows 0-3 (the screen probes')
#define FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD (FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD / 16)  // rows 48-51
#define FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN (FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN / 16)
#define FF7RT_ROW_PRE_VIEW_TRANSLATION (FF7RT_VIEW_PRE_VIEW_TRANSLATION / 16)
#define FF7RT_ROW_RECT_MIN (FF7RT_VIEW_RECT_MIN / 16)
#define FF7RT_ROW_TEMPORAL_SAMPLER_BIAS (FF7RT_VIEW_TEMPORAL_SAMPLER_BIAS / 16)
#define FF7RT_ROW_TEMPORAL_AA_JITTER (FF7RT_VIEW_TEMPORAL_AA_JITTER / 16)
#define FF7RT_ROW_SIZE_AND_INV_SIZE (FF7RT_VIEW_SIZE_AND_INV_SIZE / 16)
#define FF7RT_VIEW_ROWS 160
// And as the shaders that read the exposure declare it.
#define FF7RT_ROW_PRE_EXPOSURE (FF7RT_VIEW_PRE_EXPOSURE / 16)  // .y
#define FF7RT_VIEW_ROWS_EXPOSED 165
// And as the shaders that read the sun's scales declare it.
#define FF7RT_ROW_WORLD_CAMERA_ORIGIN (FF7RT_VIEW_WORLD_CAMERA_ORIGIN / 16)
#define FF7RT_ROW_FOG_CONTEXTS (FF7RT_VIEW_FOG_CONTEXTS / 16)  // .y
#define FF7RT_ROW_FOG_REGIONS (FF7RT_VIEW_FOG_REGIONS / 16)    // rows 237-240
#define FF7RT_ROW_FOG_LIGHTS (FF7RT_VIEW_FOG_LIGHTS / 16)      // rows 241-244
#define FF7RT_VIEW_ROWS_SUN 245
// And as mist.hlsl declares it.
#define FF7RT_ROW_MIST_GRID (FF7RT_VIEW_MIST_GRID / 16)
#define FF7RT_ROW_MIST_DEPTHS (FF7RT_VIEW_MIST_DEPTHS / 16)
#define FF7RT_ROW_MIST_SCALE (FF7RT_VIEW_MIST_SCALE / 16)
#define FF7RT_ROW_MIST_LEAST (FF7RT_VIEW_MIST_LEAST / 16)
#define FF7RT_ROW_MIST_MOST (FF7RT_VIEW_MIST_MOST / 16)
#define FF7RT_VIEW_ROWS_MIST 281

#if FF7RT_VIEW_ROWS <= FF7RT_ROW_SIZE_AND_INV_SIZE || FF7RT_VIEW_ROWS <= FF7RT_ROW_RECT_MIN || \
    FF7RT_VIEW_ROWS <= FF7RT_ROW_TEMPORAL_AA_JITTER || FF7RT_VIEW_ROWS < FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 4
#error "FF7RT_VIEW_ROWS must hold every row our shaders read"
#endif
#if FF7RT_VIEW_ROWS_EXPOSED <= FF7RT_ROW_PRE_EXPOSURE
#error "FF7RT_VIEW_ROWS_EXPOSED must hold the exposure's row"
#endif
#if FF7RT_VIEW_ROWS_SUN < FF7RT_ROW_FOG_LIGHTS + 4
#error "FF7RT_VIEW_ROWS_SUN must hold every row sun_scale.hlsli reads"
#endif
#if FF7RT_VIEW_ROWS_MIST <= FF7RT_ROW_MIST_MOST
#error "FF7RT_VIEW_ROWS_MIST must hold every row mist.hlsl reads"
#endif

#endif
