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
#define FF7RT_VIEW_TEMPORAL_AA_JITTER \
  2464  // float4: the projection's jitter in clip space, .xy this frame's, .zw the last's
#define FF7RT_VIEW_SIZE_AND_INV_SIZE 2544  // float4
#define FF7RT_VIEW_PRE_EXPOSURE 2628       // float (stage 5: read on the CPU at SampleGI's dispatch)
#define FF7RT_VIEW_STATE_FRAME_INDEX 2800  // uint: the frame the View belongs to
#define FF7RT_VIEW_CAMERA_CUT 2812         // float: not 0 in the first frame after a camera cut (read on the CPU)

// The same as rows of float4: our shaders declare the View as `float4 ViewRows[FF7RT_VIEW_ROWS]` (the check copies
// those rows).
#define FF7RT_ROW_TRANSLATED_WORLD_TO_CLIP (FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP / 16)  // rows 0-3 (the screen probes')
#define FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD (FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD / 16)  // rows 48-51
#define FF7RT_ROW_TRANSLATED_WORLD_CAMERA_ORIGIN (FF7RT_VIEW_TRANSLATED_WORLD_CAMERA_ORIGIN / 16)
#define FF7RT_ROW_PRE_VIEW_TRANSLATION (FF7RT_VIEW_PRE_VIEW_TRANSLATION / 16)
#define FF7RT_ROW_RECT_MIN (FF7RT_VIEW_RECT_MIN / 16)
#define FF7RT_ROW_TEMPORAL_AA_JITTER (FF7RT_VIEW_TEMPORAL_AA_JITTER / 16)
#define FF7RT_ROW_SIZE_AND_INV_SIZE (FF7RT_VIEW_SIZE_AND_INV_SIZE / 16)
#define FF7RT_VIEW_ROWS 160

#if FF7RT_VIEW_ROWS <= FF7RT_ROW_SIZE_AND_INV_SIZE || FF7RT_VIEW_ROWS <= FF7RT_ROW_RECT_MIN || \
    FF7RT_VIEW_ROWS <= FF7RT_ROW_TEMPORAL_AA_JITTER || FF7RT_VIEW_ROWS < FF7RT_ROW_CLIP_TO_TRANSLATED_WORLD + 4
#error "FF7RT_VIEW_ROWS must hold every row our shaders read"
#endif

#endif
