<!-- The workflow publishes this text with the tag Combined-v<version>. A tag is a public step: only on the user's word
(docs/one-addon.md, step 5). Before it: time every mode on the build that ships (tools/time_arms.sh; the figures
below are single runs of 2026-12-26, those with a star older) and put the pictures in. 0.1.0's text is in the history
(8a5bfaf). -->
**Ray tracing and path tracing for FINAL FANTASY VII REBIRTH**, cleaned up by DLSS Ray Reconstruction, in one ReShade add-on. It traces the game's own world, with the game's own sun and lamps, and adds no light that follows the player.

**This is a first release.** It was tested on one PC, in the openings of Chapters 2 to 14. We expect you will find things we haven't, and we will work through what you report in updates: [open an issue](https://github.com/masonpetrosky/FF7RebirthMods/issues) with the place, your settings and card, a screenshot, and `ReShade.log` if it crashed.

<!-- The comparison pictures go here. -->

## What it costs

RTX 5070 Ti (16 GB), 4K HDR, DLSS Performance, frame generation off. The same flight in Chapter 12 every time, 145 seconds (* on an earlier, slower build):

| | Average fps | Slowest 1% |
|---|---:|---:|
| Original game, its frame limit lifted | 165 | 95 |
| Mod on, lighting switched off (F2) | 155 | 87 |
| Ray-traced shadows and AO (the default) | 74 | 37 |
| Path tracing | 55 | 29 |
| Ray tracing, all four effects | 55 | 29 |
| Path tracing, Quality* | 40 | 20 |
| Ray tracing, all four effects, Quality* | 39 | 19 |

Other places are heavier. Averages taken on that earlier build while the videos were recorded, which itself costs about 10%:

| First minute of | Original (held to 120) | Default | Path tracing |
|---|---:|---:|---:|
| Kalm (Chapter 2) | 118 | 59 | 42 |
| Mythril Mine (Chapter 3) | 120 | 51 | 39 |
| Costa del Sol (Chapter 6) | 116 | 56 | 41 |
| Corel Desert (Chapter 9) | 117 | 52 | 34 |

- Expect short drops at camera cuts and after loads.
- **F2** shows what the lighting costs: it switches the lighting off, and Ray Reconstruction with it, so the game runs its own DLSS as it does without the mod. For the other fixes alone, set `Load=0` under `[FF7RebirthRayTracing]` in `FF7RebirthMods.ini`: the lighting then takes no video memory either.
- Video memory: the game takes about 10.4 GB in 4K on this card. The default adds about 1.5 GB, path tracing and full ray tracing about 2 GB; the most we saw was 13.3 GB.

## Two lighting modes, one at a time

- **Ray tracing**: shadows, ambient occlusion, reflections and global illumination, each with its own switch and its own Performance and Quality setting. Shadows and ambient occlusion are on to start with. Global illumination and reflections together shade creases by themselves, without the ambient occlusion setting.
- **Path tracing**: the sun, the lamps, bounced light and reflections traced together.

With path tracing, reflections or global illumination on, bounced light comes from the rays, over a third of the light the game's artists placed by hand. Light and shade are more distinct than in the game and some rooms are darker. **Bounced light** in the settings brightens them. In open daylight the difference can be small; rooms, vehicles, caves, faces and water change the most.

**F2** switches the chosen mode off and on while you play. The settings are in ReShade's window: Add-ons, FF7 Rebirth Mods, Ray Tracing and Path Tracing.

## What it needs

- An NVIDIA RTX card, with NVIDIA DLSS chosen as the upscaler in the game's graphics settings. Without DLSS Ray Reconstruction the game keeps its own lighting.
- ReShade 6.9.1 **with full add-on support** (DirectX 12).

**Install.** Close the game and back up the files you replace. Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade's `dxgi.dll`. Move our separate add-ons (Anisotropic, Frame Limit, NPC Motion, Vegetation and Hair Fix, Streaming Fix) and their folders out of there: this one has all of them. `INSTALL.txt` in the zip has the steps, the settings and how to undo it.

## Our other fixes, included

- **NPC Motion**: clean outlines on townspeople under DLSS. New: DLSS Ray Reconstruction, on by itself with the lighting, at every render size from Ultra Performance to DLAA; the view before a camera cut is kept, so a scene that cuts back and forth starts clean; DLSS models chosen apart for Super Resolution (the game's own unless you pick a newer one) and Ray Reconstruction; separate HUD handling asked for with DLSS Frame Generation. The fix for townspeople now goes by the game's own frames, not the generated ones between them.
- **Vegetation and Hair Fix**: foliage without dithering and soft-edged hair. New: hair keeps its soft edges in every frame, with DLSS Frame Generation too; the hotkeys work only while the game is in front.
- **Streaming Fix** (new): the game keeps its upload memory between bursts of streaming, and log lines no longer wait for the disk.
- **Frame Limit** (one limit that counts generated frames) and **Anisotropic Filtering** (16x) as before.

## Known limits

Our scene holds what the game has drawn: something never seen since a load can be missing from a reflection for a moment. During loads and in some cutscenes the game's own lighting stays. Not tested: a whole playthrough, and cards with less than 16 GB. Tested mostly in HDR, with a shorter check in SDR.

NVIDIA and DLSS are trademarks of NVIDIA Corporation; the third-party notices are in `FF7RebirthMods\licenses`.
