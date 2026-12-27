# Layered hair

How soft edges work since 2026-12-27, how they were judged, and what they cost. The code: `src/soft_edges.hlsl` (the
method, in its head comment), `src/soft_edges.cpp`, `MakeLayersDisassembly` in `src/dxil_patcher.cpp`, `DrawLayers` in
`src/addon.cpp`.

## The problem

The game's hair is cards painted with see-through strands. It keeps a pixel of a card where
`opacity > noise.x * 255/256 + 1/512`, with one noise value a pixel for all cards. Averaged over the noise that is right
layered transparency. But the noise goes with the upscaler's jitter, so in a still scene the same pixels fall out again
and again and DLSS keeps them as grain. In motion the grain mostly averages out: the gain is largest where the camera
rests on a face (cutscenes, conversations, menus).

The fix before this one drew hair solid above an opacity of 0.40 and blended the thinner parts over it. That is no
transparency between the strands, and its edges were heavier than painted.

## The method

- The game draws and lights hair with its own dithering. We change nothing in that.
- Beside each hair draw the same geometry is drawn twice more. Once into four layers: a layer keeps the nearest fragment
  more opaque than 0.02, 0.16, 0.36 or 0.58, with base colour, exact opacity, normal, the draw's ID and depth. And once
  for what the game's own draw left visible.
- The four layers are the samples of 4x multisampled targets, with all samples placed at the pixel's centre
  (`SetSamplePositions`). The pixel shader runs once and its `SV_Coverage` says which layers the fragment is opaque
  enough for. Depth state changes, clears and draws of these targets all need the same sample positions set.
- After fog, `Light` takes the light of every visible hair pixel (its colour over its base colour) and `Resolve` puts
  each pixel together front to back: each layer's exact share, lit as the 5x5 pixels round it are that show the same draw
  at that depth and lie. What is behind the hair comes from the pixel itself or from neighbours that show no hair.

## How it is judged

With the pose frozen (`tools/game_clock.py`), ten plain opacity cuts from 0.05 to 0.95 go through DLSS one after another.
Their mean in linear light is layered transparency without grain.

**Which cuts count.** The mean of all ten is too thin. Yuffie's hair is painted 80 to 85% opaque nearly everywhere: the
mean lets a fifth of the wall through and draws a pale halo, where the game shows solid hair. Pixel by pixel, the cuts
that show hair against the density the game's picture has there, in six captures (bright and dark hair, the game's
lighting, ray tracing and path tracing):

| Painted opacity | 0.1 | 0.2 | 0.3 | 0.4 | 0.5 | 0.6 | 0.7 | 0.8 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Shown by the game | 0.13 | 0.24 | 0.38 | 0.51 | 0.64 | 0.75 | 0.88 | 1.00 |

That is the opacity over 0.78, solid from there on. Why is not known (the noise's range or what DLSS makes of rare
pixels). The reference is the mean of the cuts up to 0.78, and `Resolve` divides by the same number (`g_solid`).

The score is the mean difference from the reference over the hair, in PQ x 10,000. The second pair of numbers leaves out
differences in brightness over broad areas (the game lights dithered hair a little differently from cut hair, and that
light is the game's to choose).

| View (4K, DLSS Performance) | The game | Soft edges | Without the level: the game | Soft edges |
| --- | --- | --- | --- | --- |
| Cloud's face, the game's lighting | 172 | 94 | 157 | 76 |
| Tifa before a bright wall | 371 | 140 | 293 | 117 |
| Yuffie before a bright wall | 247 | 170 | 206 | 155 |
| Cloud's face, path tracing | 173 | 125 | 144 | 73 |

Ray tracing was scored with an earlier version (five layers, all ten cuts as the reference): 159 for the game, 84 for
soft edges. In Cloud's close-up the finest detail is 98.5% of the reference's (the game's grain: 114%). Under path
tracing the flicker from frame to frame is about half the game's.

## What it costs

RTX 5070 Ti, 4K with DLSS Performance (1920x1080 inside), frames with soft edges against frames without:

| View | GPU time a frame |
| --- | --- |
| Cloud in a room in Kalm | 0.21 ms |
| Cloud's face filling the picture's height | 0.28 ms |
| All seven of the party on screen (16 hair draws) | 0.58 ms |
| Kalm's square: eleven people close by, watching the dancers | 0.53 ms |
| Kalm's square, from the fruit stall to the arch: about twenty people, most of them far off | 0.74 ms |
| Kalm's square: the audience close by and the square behind it, about thirty people | 0.95 ms |

The time from frame to frame grows a little less: by 0.53, 0.52 and 0.83 ms in the three views of the square, which is
118 to 111, 102 to 97 and 97 to 90 frames a second (the clock frozen, soft edges on and off by turns). The number of
heads decides it more than their size: small heads far away cost nearly as much as close ones.

Each step for the seven, 2026-12-27: five layers drawn one by one 1.16 ms, five in one draw (eight samples) 0.76 ms,
four in one draw 0.58 ms. The fifth layer was worth 3% of the score, for twice the memory. The targets take 56 bytes a
pixel of the render resolution and the light levels about 12: 140 MB at 1920x1080, 560 MB at 3840x2160.

Not measured: this version's cost with our lighting on.

## Traps

- "Behind" must never be hair of the same lock a hair deeper: beads of grain at the tips. Only pixels that show no hair
  count.
- A hard rule that drops hair hidden behind a face draws a skin-coloured line beside it. Neighbours vote instead.
- Scene depth has to be the exact one. Half precision mixes up strands that lie close together.
- NVIDIA's driver 32.0.16.2147 leaves old depth behind when only some rectangles of the layers' depth buffer are cleared
  (`softedges_test` found it). The add-on clears all of it.
- A few faint flecks of the ribbon's colour are left in Aerith's hair.
