# FF7 Rebirth Mods

Our five fixes for FINAL FANTASY VII REBIRTH in one add-on, `FF7RebirthMods.addon64`. The game's own lighting stays as
it is. The [installation guide](INSTALL.txt) covers 0.3.0, a private candidate for ReShade 6.9.1 with full add-on
support. [The public archive](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) contains the old path tracing
experiment. For that build, see [the reproduction notes](../RayTracing).

| Part | What it does | Its README |
|---|---|---|
| Anisotropic Filtering | 16x anisotropic filtering in place of the game's 4x | [Anisotropic](../Anisotropic/README.md) |
| Frame Limit | one limit on the frames the display shows, frame generation included | [FrameLimit](../FrameLimit/README.md) |
| NPC Motion | motion vectors of characters whose animation the game skipped, DLSS settings | [NpcMotion](../NpcMotion/README.md) |
| Streaming Fix | fewer long frames while the game streams: the engine keeps its upload memory, and ReShade's log lines no longer wait for the disk | [StreamingFix](../StreamingFix/README.md) |
| Vegetation and Hair Fix | no dithered foliage, soft-edged hair and fur | [VegetationAndHairFix](../VegetationAndHairFix/README.md) |

## Setup

Install ReShade 6.9.1 with full add-on support for the game, then copy `FF7RebirthMods.addon64`, `FF7RebirthMods.ini` and the
`FF7RebirthMods` folder (its `dxcompiler.dll` and licences) to
`FINAL FANTASY VII REBIRTH\End\Binaries\Win64`, next to ReShade's `dxgi.dll`.

Back up existing files and move the standalone add-ons and their folders out of Win64 before installing.
A separate add-on still there is loaded by ReShade as before, and its part in
`FF7RebirthMods.addon64` stays off, with a warning in `ReShade.log`. The Vegetation and Hair Fix part keeps its cache
of patched shaders in `FF7RebirthMods\cache`: move the old `FF7RebirthVegetationAndHairFix\cache` folder there to keep
it, or the part patches the shaders again over the first seconds of play. The add-on also keeps there what its parts
learn from the game's shaders (`shader-answers.bin`, added to as new shaders appear), so a later start does not read
them again; deleting it costs only that.

## Settings

`FF7RebirthMods.ini` holds every part's settings, each in its own section, with the same names and keys as the
separate add-on's ini (`[NpcMotion]` and so on); the parts' READMEs describe them. `Load=0` in a part's section leaves
the part out from the next start. The ReShade overlay's Add-ons tab shows one entry, FF7 Rebirth Mods, with each
part's settings under its own header.

Run `./package.ps1 Combined` from the repository root. The ZIP opts out of automatic migration of the separate
add-ons' settings. Port personal choices manually. `tools/check_combined_package.ps1` checks the actual ZIP: its
files, DXC hash, hotkeys and defaults, and that the lighting is not in it. The game supplies the NVIDIA libraries.

## The build with the lighting

The six-part Lighting preview adds [ray tracing and path tracing](../RayTracing) to the five fixes in Combined.
Both builds install under the same filename and share the Windows version from this directory's CMake project.
Install only one at a time. Choose five-part Combined to leave lighting entirely to the game.

The Lighting ZIP has its own [release version](lighting-version.txt). The older `0.1.0-exp1` experiment has different
settings. See the [upgrade and rollback guide](../RayTracing/docs/setup.txt) and [settings](../RayTracing/docs/settings.md).

Build locally with `./build.ps1 FF7RebirthModsLighting load_trace`. The lighting build goes in
`build/CombinedLighting/`. For in-game development use `./tools/install.ps1 -Lighting`. The offline
[release check](../tools/lighting_release.ps1) verifies the add-on hash and tests the extracted profile across restarts.
Lighting tags run verification only.
