<!-- The release notes as they stood with the lighting in the release (2026-12-27, before it was taken out). A draft
for the day it comes back, nothing publishes it. Figures from 2727c41, two runs per mode. If the renderer or
defaults change, repeat on the shipping build. -->
**Ray tracing and path tracing for FINAL FANTASY VII REBIRTH**, cleaned up by DLSS Ray Reconstruction, in one ReShade add-on. It traces the game's own world, with the game's own sun and lamps, and adds no light that follows the player.

**This is a first release.** It was tested on one PC, in the openings of Chapters 2 to 14. We expect you will find things we haven't, and we will work through what you report in updates: [open an issue](https://github.com/masonpetrosky/FF7RebirthMods/issues) with the place, your settings and card, a screenshot, and `ReShade.log` if it crashed.

<!-- The comparison pictures go here. -->

## What it costs

RTX 5070 Ti (16 GB), 4K HDR, DLSS Performance, frame generation off. We timed the same 143 seconds of the Chapter 12 flight twice per mode, reversing the order on the second pass. ReShade and RenoDX stayed on. Each column averages the two runs. The last column measures FPS over the slowest 1% of frames in each run.

| Mode | Average FPS | Slowest 1% |
| --- | ---: | ---: |
| Frame Limit alone (237 FPS cap) | 165.4 | 89.7 |
| Mod on, lighting off (F2) | 161.5 | 95.1 |
| Shadows and AO | 76.5 | 39.5 |
| Path tracing, Performance (default) | 53.8 | 28.8 |
| All four RT effects, Performance | 54.5 | 28.7 |
| Path tracing, Quality | 45.1 | 23.0 |
| All four RT effects, Quality | 44.9 | 22.1 |

Other places are heavier. We measured these four openings on an earlier build while recording the videos. Recording itself costs about 10%.

| First minute of | Original (held to 120) | Shadows and AO | Path tracing |
|---|---:|---:|---:|
| Kalm (Chapter 2) | 118 | 59 | 42 |
| Mythril Mine (Chapter 3) | 120 | 51 | 39 |
| Costa del Sol (Chapter 6) | 116 | 56 | 41 |
| Corel Desert (Chapter 9) | 117 | 52 | 34 |

- Expect short drops at camera cuts and after loads.
- **F2** shows what the lighting costs: it switches the lighting off, and Ray Reconstruction with it, so the game runs its own DLSS as it does without the mod. For the other fixes alone, set `Load=0` under `[FF7RebirthRayTracing]` in `FF7RebirthMods.ini`: the lighting then takes no video memory either.
- Video memory: the game takes about 10.4 GB in 4K on this card. Shadows and AO add about 1.5 GB, path tracing and full ray tracing about 2 GB; the most we saw was 13.3 GB.

## Two lighting modes, one at a time

- **Ray tracing**: shadows, ambient occlusion, reflections and global illumination, each with its own switch and its own Performance and Quality setting. A fresh profile has shadows and ambient occlusion ready when you switch to ray tracing. Global illumination and reflections together shade creases by themselves, without the ambient occlusion setting.
- **Path tracing** (default, Performance): the sun, the lamps, bounced light and reflections traced together.

With path tracing, reflections or global illumination on, bounced light comes from the rays, and lamps and fires light what is near them as strongly as they look. A room without lamps or windows of its own keeps part of the light the game's artists gave it. Light and shade are more distinct than in the game and some rooms are darker. **Bounced light** in the settings brightens them. In open daylight the difference can be small; rooms, vehicles, caves, faces and water change the most.

**F2** switches the chosen mode off and on while you play. The settings are in ReShade's window: Add-ons, FF7 Rebirth Mods, Ray Tracing and Path Tracing.

## What it needs

- An NVIDIA RTX card, with NVIDIA DLSS chosen as the upscaler in the game's graphics settings. Without DLSS Ray Reconstruction the game keeps its own lighting.
- ReShade 6.9.1 **with full add-on support** (DirectX 12).

At 4K on our test card, start with both resolution limits at 50% and Ray Reconstruction on **Auto**. We recommend [DLSS 310.9.16](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16) for preset F. The game's 310.3 works with preset D. You do not need a developer SDK. With lighting off, use **Game** for speed or **Auto** for image quality under NPC Motion → Super Resolution preset. Restart after changing presets.

**Install.** Close the game and back up the files you replace. Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade's `dxgi.dll`. Move our separate add-ons (Anisotropic, Frame Limit, NPC Motion, Vegetation and Hair Fix, Streaming Fix) and their folders out of there: this one has all of them. `INSTALL.txt` in the zip has the steps, the settings and how to undo it.

## Our other fixes, included

- **NPC Motion**: clean outlines on townspeople under DLSS. New: DLSS Ray Reconstruction, on by itself with the lighting, at every render size from Ultra Performance to DLAA; the view before a camera cut is kept, so a scene that cuts back and forth starts clean; DLSS models chosen apart for Super Resolution (the game's own unless you pick a newer one) and Ray Reconstruction; separate HUD handling asked for with DLSS Frame Generation. The fix for townspeople now goes by the game's own frames, not the generated ones between them.
- **Vegetation and Hair Fix**: foliage without dithering and soft-edged hair. New: hair keeps its soft edges in every frame, with DLSS Frame Generation too; the hotkeys work only while the game is in front.
- **Streaming Fix** (new): the game keeps its upload memory between bursts of streaming, and log lines no longer wait for the disk.
- **Frame Limit** (one limit that counts generated frames) and **Anisotropic Filtering** (16x) as before.

## Known limits

Our scene holds what the game has drawn: something never seen since a load can be missing from a reflection for a moment. During loads and in some cutscenes the game's own lighting stays. Not tested: a whole playthrough, and cards with less than 16 GB. Tested mostly in HDR, with a shorter check in SDR.

NVIDIA and DLSS are trademarks of NVIDIA Corporation; the third-party notices are in `FF7RebirthMods\licenses`.
