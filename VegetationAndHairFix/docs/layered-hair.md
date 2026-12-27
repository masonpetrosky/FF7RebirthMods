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
  more opaque than 0.02, 0.20, 0.45 or 0.75, with base colour, exact opacity, normal, the draw's ID and depth. And once
  for what the game's own draw left visible.
- The four layers are the samples of 4x multisampled targets, with all samples placed at the pixel's centre
  (`SetSamplePositions`). The pixel shader runs once and its `SV_Coverage` says which layers the fragment is opaque
  enough for. Depth state changes, clears and draws of these targets all need the same sample positions set.
- After fog, `Light` takes the light of every visible hair pixel (its colour over its base colour) and `Resolve` puts
  each pixel together front to back: each layer's exact share, lit as the 5x5 pixels round it are that show the same draw
  at that depth and lie. What is behind the hair comes from the pixel itself or from neighbours that show no hair.

## How it is judged

The true picture can be made: with the pose frozen (`tools/game_clock.py`), ten plain opacity cuts from 0.05 to 0.95 go
through DLSS one after another, and their mean in linear light is what the dithering stands for. The score is the mean
difference from it over the hair, in PQ x 10,000. The game lights dithered hair a little brighter than cut hair, over
broad areas; that level is the game's own and we keep it, so the second number leaves it out.

| View (4K, DLSS Performance) | The game | Soft edges | Without the level: the game | Soft edges |
| --- | --- | --- | --- | --- |
| Cloud's face, the game's lighting | 201 | 148 | 160 | 93 |
| Tifa and Aerith, further away (five layers) | 296 | 170 | 235 | 133 |
| Cloud's face, path tracing (five layers) | 237 | 154 | 157 | 84 |
| Cloud's face, ray tracing (five layers) | 239 | 143 | 159 | 84 |

The method before it scored 289 in the first view, worse than the game's own dithering. The finest detail is 99% of the
true picture's (the game's grain: 122%).

The reference has one fault: plain cuts open gaps in Tifa's hair at the back of the head, which the game draws solid. We
follow the game there.

## What it costs

RTX 5070 Ti, 4K with DLSS Performance (1920x1080 inside), frames with soft edges against frames without:

| View | GPU time a frame |
| --- | --- |
| Cloud walking in a room in Kalm | 0.21 ms |
| All seven of the party on screen (16 hair draws) | 0.58 ms |

Each step for the seven, 2026-12-27: five layers drawn one by one 1.16 ms, five in one draw (eight samples) 0.76 ms,
four in one draw 0.58 ms. The fifth layer was worth 3% of the score and twice the memory. The targets take 56 bytes a
pixel of the render resolution and the light levels about 12: 140 MB at 1920x1080, 560 MB at 3840x2160.

Not measured: a street with a crowd.

## Traps

- "Behind" must never be hair of the same lock a hair deeper: beads of grain at the tips. Only pixels that show no hair
  count.
- A hard rule that drops hair hidden behind a face draws a skin-coloured line beside it. Neighbours vote instead.
- Scene depth has to be the exact one. Half precision mixes up strands that lie close together.
- NVIDIA's driver 32.0.16.2147 leaves old depth behind when only some rectangles of the layers' depth buffer are cleared
  (`softedges_test` found it). The add-on clears all of it.
- A few faint flecks of the ribbon's colour are left in Aerith's hair.
