# FF7 Rebirth Mods

A [ReShade](https://reshade.me) add-on for **FINAL FANTASY VII REBIRTH** (PC): our add-ons as one file,
`FF7RebirthMods.addon64`. Each is a part of it and works as its separate add-on does. Downloads: this repository's
releases (`Combined-v<version>`).

| Part | What it does | Its README |
|---|---|---|
| Anisotropic Filtering | 16x anisotropic filtering in place of the game's 4x | [Anisotropic](../Anisotropic/README.md) |
| Frame Limit | one limit on the frames the display shows, frame generation included | [FrameLimit](../FrameLimit/README.md) |
| NPC Motion | motion vectors of characters whose animation the game skipped, DLSS settings | [NpcMotion](../NpcMotion/README.md) |
| Ray Tracing | not released yet, off (`Load=0`): ray-traced sun shadows, AO, ambient light and reflections, denoised by DLSS Ray Reconstruction (NPC Motion's, off too) | [RayTracing](../RayTracing/README.md) |
| Streaming Fix | no long frames while the game streams: the engine keeps its upload memory, and ReShade's log lines no longer wait for the disk | [StreamingFix](../StreamingFix/README.md) |
| Vegetation and Hair Fix | no dithered foliage, soft-edged hair and fur | [VegetationAndHairFix](../VegetationAndHairFix/README.md) |

## Installation

Install ReShade with add-on support for the game, then copy `FF7RebirthMods.addon64`, `FF7RebirthMods.ini` and the
`FF7RebirthMods` folder (its `dxcompiler.dll` and licences) to
`FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade's `dxgi.dll`.

Remove the separate add-ons (`FF7RebirthNpcMotion.addon64` and the others) and their folders
(`FF7RebirthNpcMotion\`, `FF7RebirthVegetationAndHairFix\`) from that folder; leave their inis for the first start
(below), after which they can go too. A separate add-on still there is loaded by ReShade as before, and its part in
`FF7RebirthMods.addon64` stays off, with a warning in `ReShade.log`. The Vegetation and Hair Fix part keeps its cache
of patched shaders in `FF7RebirthMods\cache`: move the old `FF7RebirthVegetationAndHairFix\cache` folder there to keep
it, or the part patches the shaders again over the first seconds of play. The add-on also keeps there what its parts
learn from the game's shaders (`shader-answers.bin`, added to as new shaders appear), so a later start does not read
them again; deleting it costs only that.

## Settings

`FF7RebirthMods.ini` holds every part's settings, each in its own section, with the same names and keys as the
separate add-on's ini (`[NpcMotion]`, `[FF7RebirthRayTracing]` and so on); the parts' READMEs describe them.
`Load=0` in a part's section leaves the part out from the next start. Ray Tracing ships with `Load=0`: it is a work
in progress, for testing only.

At its first start the add-on takes over the settings of the separate add-ons' inis next to it
(`FF7RebirthNpcMotion.ini` and the others), key by key, and writes `ImportedOldInis=1` in `[FF7RebirthMods]` so that
happens once; `ReShade.log` says how many settings it took from each. The old inis are left as they were.

The ReShade overlay's Add-ons tab shows one entry, FF7 Rebirth Mods, with each part's settings under its own header.
