# FF7 Rebirth Mods

**Developer reference only. Please don’t use this build for a playthrough.** Path tracing development has stopped.
The [archived ZIP](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) combines six ReShade add-ons in `FF7RebirthMods.addon64`.
For the [standalone fixes and my note on Catalyst’s work](../README.md), start at the repository home page.
See [Path Tracing](../RayTracing) for the NVIDIA RTX and DLSS requirements and known limitations.

| Part | What it does | Its README |
|---|---|---|
| Anisotropic Filtering | 16x anisotropic filtering in place of the game's 4x | [Anisotropic](../Anisotropic/README.md) |
| Frame Limit | one limit on the frames the display shows, frame generation included | [FrameLimit](../FrameLimit/README.md) |
| NPC Motion | motion vectors of characters whose animation the game skipped, DLSS settings | [NpcMotion](../NpcMotion/README.md) |
| Ray Tracing | Path-traced lighting and reflections with DLSS Ray Reconstruction through NPC Motion | [RayTracing](../RayTracing/README.md) |
| Streaming Fix | no long frames while the game streams: the engine keeps its upload memory, and ReShade's log lines no longer wait for the disk | [StreamingFix](../StreamingFix/README.md) |
| Vegetation and Hair Fix | no dithered foliage, soft-edged hair and fur | [VegetationAndHairFix](../VegetationAndHairFix/README.md) |

## Test setup for developers

Install ReShade with add-on support for the game, then copy `FF7RebirthMods.addon64`, `FF7RebirthMods.ini` and the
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
separate add-on's ini (`[NpcMotion]`, `[FF7RebirthRayTracing]` and so on); the parts' READMEs describe them.
`Load=0` in a part's section leaves the part out from the next start. The archived Nexus build loads all six parts.
Keep NPC Motion and Ray Tracing enabled together. Press F2 to switch lighting.

The default `package.ps1 Combined` still prepares the older draft preset. For the Nexus preset, set `Load=1`,
`PathTraced=1` and `SurveyEvery=5` under `[FF7RebirthRayTracing]`, keep `RayReconstruction=-1` under `[NpcMotion]`,
and skip old settings imports with `ImportedOldInis=1` under `[FF7RebirthMods]` and `ImportedOldSettings=1`
under `[VegetationAndHairFix]`. The archive contains no ReShade or NVIDIA runtime.

The ReShade overlay's Add-ons tab shows one entry, FF7 Rebirth Mods, with each part's settings under its own header.
