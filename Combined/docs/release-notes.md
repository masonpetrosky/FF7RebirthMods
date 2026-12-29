<!-- The workflow publishes this text with the tag Combined-v<version>. A tag is a public step: only on the user's word
(docs/one-addon.md, step 5). Figures: two runs each, 2026-12-27, before hair was blended in layers: time the three
rows with the fixes again before publishing, and whenever a part or a default changes. Add the comparison pictures
before publishing. The lighting's draft notes are in RayTracing/docs/release-notes-draft.md, 0.1.0's text in 8a5bfaf. -->
**Five fixes for FINAL FANTASY VII REBIRTH in one ReShade add-on.** They clean up foliage, hair, moving characters, distant floors and loading stutter. The game's own lighting stays as it is.

<!-- The comparison pictures go here. -->

## What is in it

- **Vegetation and Hair Fix**: trees and grass without the grainy dithering, and soft edges on hair and fur. New since 0.3.1: hair and fur are blended strand by strand, as fine as they are painted and without the grain, in every frame and with DLSS Frame Generation too (the settings Solid above and Edge softness are gone); the hotkeys work only while the game is in front.
- **NPC Motion**: townspeople and other characters no longer smear under DLSS, and DLSS Balanced (58%) joins the game's resolution options. New since 0.2.0: NVIDIA's current DLSS models in place of the old one the game asks for (see below), Frame Generation's preset B with NVIDIA's newer Streamline, and HDR menus that look right in its generated frames, and a character fix that goes by the game's own frames, not the generated ones between them.
- **Streaming Fix** (new): fewer long frames while the game loads new areas. The game keeps its upload memory between bursts of streaming, and log lines no longer wait for the disk. It also prevents a rare crash of the game's own a few seconds after the start.
- **Frame Limit**: one limit on the frames your display shows, generated ones included, in place of the game's 120 FPS cap. NVIDIA Reflex stays on without frame generation.
- **Anisotropic Filtering**: 16x instead of the game's 4x, so floors and roads stay sharp further away.

Each fix has its own section in `FF7RebirthMods.ini`; `Load=0` leaves it out. The settings are also in ReShade's window: Add-ons, FF7 Rebirth Mods.

## DLSS models and NVIDIA's newer files

The game asks for DLSS model E, which NVIDIA has deprecated. NPC Motion asks for the one NVIDIA recommends: K at Quality, Balanced and native resolution, M at Performance, L at Ultra Performance. RTX 20 and 30 cards get K in every mode, and so does the game's own DLSS 310.3, which has no L or M. They hold the picture steadier in motion and cost frames, as the table shows. E is one setting away.

We recommend NVIDIA's newer files: DLSS 310.9.16, which has models L and M, and Streamline 2.14.16, the part that runs Frame Generation. Both are in the [Streamline 2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16) download, and `INSTALL.txt` says where they go and how to undo it. They are NVIDIA's, so they are not in our zip.

The newer Streamline allows Frame Generation's preset B, and generated frames no longer tear the scene around menu text. On its own it also shows the scene too strongly through the game's HDR menus in those frames. NPC Motion corrects that: in our test 0.01% of the Commands Menu was visibly off in generated frames, against 1.1% without the correction. Tested in HDR at 2x, with that menu and the minimap; not in battle, in SDR or above 2x.

## What it costs

RTX 5070 Ti (16 GB), 4K HDR, DLSS Performance with NVIDIA's 310.9.16 files, frame generation off. We timed the same 143 seconds of the Chapter 12 flight twice each way. ReShade, RenoDX and our frame limit stayed on. Each column averages the two runs; the last measures FPS over the slowest 1% of frames in each run.

| Mode | Average FPS | Slowest 1% |
| --- | ---: | ---: |
| Frame Limit alone (237 FPS cap) | 164.8 | 93.1 |
| All five fixes, the game's model E | 160.9 | 93.0 |
| All five fixes, model K | 141.5 | 83.9 |
| All five fixes as they come (model M here) | 130.3 | 78.9 |

## Installing

You need ReShade 6.9.1 **with full add-on support** (DirectX 12). Close the game and back up the files you replace. Extract the zip into `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade's `dxgi.dll`. Move our separate add-ons (Anisotropic, Frame Limit, NPC Motion, Vegetation and Hair Fix) and their folders out of there: this one has all of them. `INSTALL.txt` in the zip has the steps, the settings and how to undo it.

## Known limits

Tested on one PC, mostly in HDR. Not tested: a whole playthrough, and AMD or Intel graphics cards. If something looks wrong, [open an issue](https://github.com/masonpetrosky/FF7RebirthMods/issues) with the place, your settings and card, a screenshot, and `ReShade.log` if it crashed.

NVIDIA and DLSS are trademarks of NVIDIA Corporation; the third-party notices are in `FF7RebirthMods\licenses`.
