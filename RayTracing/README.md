# FF7 Rebirth ray-traced shadows and ambient occlusion

The [0.2.0 candidate](../Combined) replaces sun shadows, shadows from local lights that
already cast them, and ambient occlusion. It leaves the game's indirect lighting, other
local lights and reflections alone. Set the game to NVIDIA DLSS. The renderer waits for
Ray Reconstruction from NPC Motion before enabling those effects. Use ReShade 6.9.1 with
full add-on support. **F2** compares the new lighting to the game's with RR still running.
See [current test results](docs/state.md) and [settings](docs/settings.md).

## Archived path tracing experiment

**Please don’t use the archived build for a playthrough.** I’ve stopped working on path tracing for Rebirth.
The [archived build on Nexus](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) is for developers reproducing issues.
See [my note on Catalyst’s work and the other modding resources](../README.md#a-note-on-the-path-tracing-build).

That [archived combined ReShade add-on](../Combined) builds a scene from the meshes FINAL FANTASY VII REBIRTH streams in.
It traces sunlight, local lights, indirect light and reflections on surfaces including water. [NPC Motion](../NpcMotion)
provides DLSS Ray Reconstruction. Press **F2** during play to compare with the game's lighting.

## Reproducing issues with the archived build

1. Use an NVIDIA RTX GPU with DXR 1.1 and [ReShade with full add-on support](https://reshade.me/).
2. With the game closed, back up existing FF7RebirthMods files and move this project's standalone add-ons
   and their folders out of `End\Binaries\Win64`. An older NPC Motion can prevent path tracing.
3. Extract the Nexus ZIP into `End\Binaries\Win64` next to `ff7rebirth_.exe`. Keep the folder with the add-on and INI.
4. Select NVIDIA DLSS as the game's upscaler and restart. If F2 has no effect, check `ReShade.log` for Ray Reconstruction.
   To uninstall, remove the two FF7RebirthMods files and matching folder with the game closed, then restore any backups.

The release was tested on an RTX 5070 Ti (16 GB) with ReShade 6.8.0 and Ray Reconstruction 310.9.16.
It uses your installed NVIDIA runtime. Older 310.3.0 can show more sparkle and pulsing. Expect substantial GPU and
VRAM use. Lighting can look too warm or cool indoors, moving geometry and shadows can drop out and cutscenes can
flicker. A GPU hang on an earlier build did not recur in testing after the UV decoder correction.
Testing covers selected scenes on one PC.

## For developers

Start with the [renderer map](docs/map.md), [current state](docs/state.md) and [investigation notes](docs/recon.md).
The [source for the archived binary](https://github.com/masonpetrosky/FF7RebirthMods/tree/a1c49f909d6a84cf3ac6eb08dd221428dc52d7e2)
is available under the [MIT license](../LICENSE) with [third-party terms](../Combined/THIRD_PARTY_NOTICES.md).
The Nexus ZIP uses the combined target and a [different preset from the default packaging script](../Combined).

`.\build.ps1` builds the add-on and its offline tests into `build\`. It needs Visual Studio 2022 or newer with the C++
x64 tools, and the DirectX Shader Compiler v1.10.2611 release, whose `bin\x64` the CMake cache entry `DXC_DIR` names.
The core tests run on synthetic scenes. Capture replay tests need RenderDoc dumps of the game, which are not in the repository.
