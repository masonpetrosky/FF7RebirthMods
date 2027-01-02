# FF7 Rebirth ray tracing and path tracing

The six-part Lighting preview traces the scene the game streams in.
The [five-part Combined package](../Combined) keeps the game's lighting.
They share the same installed file names. Choose one package.

Path tracing and ray-traced global illumination replace the game's diffuse
probe light where tracing succeeds. The game still controls exposure and
supplies some local lights and material shading. [The lighting tests](docs/lighting-tests.md#where-the-original-lighting-remains)
explain the inputs. Shadows and AO alone keep the original indirect light. Water
rays that miss the traced scene still use the game's environment capture.
When the scene or upscaler is unavailable the game supplies its own lighting.
See [lighting rules and tests](docs/look.md).

Open **ReShade → Add-ons → FF7 Rebirth Mods → Ray Tracing and Path Tracing**.
Enable **Ray tracing** to switch global illumination, reflections, shadows and ambient
occlusion on or off individually. Each has Performance and Quality settings.
Enable **Path tracing** to trace direct and indirect light together with a single
Performance or Quality setting. Your ray tracing choices are remembered.

Uncheck the active mode to save both as off. **F2** compares against the game's lighting
for this session. Ray Reconstruction goes off with it. If neither mode works, check that the
game uses NVIDIA DLSS and [NPC Motion](../NpcMotion) reports Ray Reconstruction.

See [setup](docs/setup.txt), [current test results](docs/state.md)
and [settings](docs/settings.md). This is a development build.

## Archived path tracing experiment

**Avoid the [archived build on Nexus](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627)
for playthroughs.** Its settings and limitations below apply to that version.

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
