# FF7 Rebirth Mods

## Ray tracing and path tracing (0.3.0)

The [installation guide](INSTALL.txt) covers the private candidate. It uses ReShade 6.9.1
with full add-on support. [The public archive](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627)
contains the old path tracing experiment. For that build, see [the reproduction notes](../RayTracing).

| Part | What it does | Its README |
|---|---|---|
| Anisotropic Filtering | 16x anisotropic filtering in place of the game's 4x | [Anisotropic](../Anisotropic/README.md) |
| Frame Limit | one limit on the frames the display shows, frame generation included | [FrameLimit](../FrameLimit/README.md) |
| NPC Motion | motion vectors of characters whose animation the game skipped, DLSS settings | [NpcMotion](../NpcMotion/README.md) |
| Ray Tracing | Independent GI, reflections, shadows and AO, or a joint path tracer, both with DLSS Ray Reconstruction | [RayTracing](../RayTracing/README.md) |
| Streaming Fix | no long frames while the game streams: the engine keeps its upload memory, and ReShade's log lines no longer wait for the disk | [StreamingFix](../StreamingFix/README.md) |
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
separate add-on's ini (`[NpcMotion]`, `[FF7RebirthRayTracing]` and so on); the parts' READMEs describe them.
`Load=0` in a part's section leaves the part out from the next start. The candidate loads all six parts.
`RayReconstruction=-1` runs the model while Ray Tracing's lighting is on. Without RR the
renderer retains game lighting. **F2** switches lighting for this session, and RR with it, so it
compares against the game with its own DLSS. `Load=0` leaves the whole RT component out from
the next start.

Run `./package.ps1 Combined` from the repository root. The new ZIP opts out of automatic
migration to avoid importing old lighting settings. Port personal choices manually.
`tools/check_combined_package.ps1` checks the actual ZIP, DXC hash, hotkeys and profile.
The game supplies the NVIDIA libraries.

### Lighting

**Ray tracing** starts with shadows and ambient occlusion. Global illumination and
reflections can each be used alone or combined with the other effects. **Path tracing**
switches to a single integrator for direct light, bounce and reflection. It keeps
the four ray tracing settings for your return. With path tracing, global illumination or
reflections on, the bounced light is what the rays bring, over a third of the game's own baked
light. Light and shade are more distinct than in the game and some rooms are darker.
**Bounced light** brightens them.
Turn both modes off for the game's lighting.

Choose Performance or Quality for each effect and separately for path tracing.
The overlay saves changes. Old experimental keys such as `Gi`, `GiOn` and
`PathTraced` cannot select the new modes. See [the settings reference](../RayTracing/docs/settings.md).

The ReShade overlay's Add-ons tab shows one entry, FF7 Rebirth Mods, with each part's settings under its own header.
