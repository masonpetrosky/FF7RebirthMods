# FF7 Rebirth Mods

## Combined 0.3.0 candidate

The [combined add-on](Combined) puts five fixes in one file: clean foliage and soft-edged hair, characters that no
longer smear under DLSS, 16x anisotropic filtering, a frame limit that counts generated frames, and fewer long frames
while the game loads new areas. The game's own lighting stays as it is.

Use **ReShade 6.9.1 with full add-on support**. The [setup guide](Combined/INSTALL.txt) covers settings and removal.
0.3.0 is a private candidate.

## Lighting preview in development

The separate six-part build adds ray tracing and path tracing. It requires NVIDIA RTX hardware,
DLSS Ray Reconstruction and NPC Motion for traced lighting. For a lighter setup, choose **Use shadows and AO only**
in the lighting panel. The five-part Combined candidate above keeps the game's lighting.

The [0.1 roadmap](RayTracing/docs/roadmap.md) tracks vegetation, scene transitions, performance
and playthrough testing. See the [setup guide](RayTracing/docs/setup.txt) for hardware limits and
earlier benchmarks, and the [test notes](RayTracing/docs/lighting-tests.md) for individual scenes. The
[older experiment on Nexus](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627)
is for reproducing issues. Avoid that build for playthroughs.

[Catalyst's work](https://www.youtube.com/watch?v=roQR2Spj2j4) explores lighting Rebirth
with hand-placed lights. This project uses the game's own lights and environments.
Other modders are welcome to use the [renderer source](RayTracing/src),
[development notes](RayTracing/docs/recon.md) and [code map](RayTracing/docs/map.md).
See also [DLSS Frame Generation Preset B](NpcMotion/src/dlss_fg.cpp) and
[anisotropic filtering](Anisotropic).

## Standalone fixes and developer resources

The individual fixes below have their own pages. The [combined build on Nexus](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627)
is archived for developers who want to reproduce the [renderer’s issues](RayTracing).
You can use the standalone fixes without installing it.

| Mod | What it does | Version | Nexus Mods |
|---|---|---|---|
| [Vegetation and Hair Fix](VegetationAndHairFix) | Removes the grainy dithering on foliage under DLSS, DLAA and FSR, and gives hair and fur soft edges | 0.3.1 | [2443](https://www.nexusmods.com/finalfantasy7rebirth/mods/2443) |
| [NPC Motion](NpcMotion) | Fixes the stale motion vectors that smear crowds under DLSS, plus DLSS settings checked against NVIDIA's guide | 0.2.0 | [2441](https://www.nexusmods.com/finalfantasy7rebirth/mods/2441) |
| [Anisotropic Filtering](Anisotropic) | 16x anisotropic filtering instead of the game's fixed 4x | 0.1.0 | [2442](https://www.nexusmods.com/finalfantasy7rebirth/mods/2442) |
| [Frame Limit](FrameLimit) | Replaces the game's 30/60/90/120 limit on rendered frames with one limit on the frames the display shows, frame generation included (3 below the refresh rate by default), and NVIDIA Reflex without frame generation | 0.1.0 | [2498](https://www.nexusmods.com/finalfantasy7rebirth/mods/2498) |
| [Streaming Fix](StreamingFix) | Ends two kinds of long frames while the game streams: the engine keeps its upload memory instead of creating it again at every burst (running into a new area), and ReShade's log lines no longer wait for the disk (a turn of the camera). Prevents a rare crash of the game's own at the start | developer reference only | [2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) |
| [Texture Upscaler](TextureUpscaler) | AI texture upscaling that builds a `~mods` package from your own install | source only | [2440](https://www.nexusmods.com/finalfantasy7rebirth/mods/2440) |
| [Unfinished Path Tracing](RayTracing) | Path-traced lighting, shadows and reflections built from the game's own geometry, denoised by DLSS Ray Reconstruction through NPC Motion | developer reference only | [2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) |

For new builds install ReShade 6.9.1 with full add-on support. Extract each ReShade add-on ZIP
into `FINAL FANTASY VII REBIRTH\End\Binaries\Win64`. The add-ons work together and with RenoDX HDR and Shader
Injector. Each folder's README has the details, settings and default keys.

## Building

Visual Studio 2022 or newer with the C++ x64 tools (CMake and Ninja come with it) and the Windows SDK.

```powershell
# From a fresh checkout in PowerShell 7, download the SDK and pinned shader compiler.
.\tools\fetch_dlss_sdk.ps1 -BuildOnly
.\tools\fetch_dxc.ps1
.\build.ps1                 # every add-on: build\<Mod>\FF7Rebirth<Mod>.addon64 and each mod's test tools
.\package.ps1 Combined     # the five fixes in one add-on
.\package.ps1 NpcMotion     # one mod's release zip: dist\FF7RebirthNpcMotion-v<version>.zip
```

For offline lighting tests use `RayTracing\build.ps1` and see `RayTracing\tests`. The
Texture Upscaler is Python; see its README. A tag `<Mod>-v<version>`, such as `NpcMotion-v0.2.0`, runs verification on that commit before building and publishing the requested release.

## Development

Use the [developer guide](docs/development.md) to build, choose tests and locate the relevant code.
The [tools index](tools/README.md) covers shared utilities and the [lighting map](RayTracing/docs/map.md) covers renderer passes.

## Layout

- Each add-on has its own folder for source, docs and tools. Shipped INI files live in `config\` within each add-on except [the lighting INI](RayTracing/FF7RebirthRayTracing.ini), which lives directly in `RayTracing\`.
- `third_party\`: the ReShade and Dear ImGui headers and the DXIL hash from the DirectX Shader Compiler, shared by the
  add-ons, each with its license.
- `tools\`: scripts for investigating the game itself: starting it under RenderDoc, reading frame captures, finding
  code in the executable, measuring screenshots.

## License

MIT; see [LICENSE](LICENSE). The third-party components carry their own licenses, listed in each mod's
`THIRD_PARTY_NOTICES.md`. FINAL FANTASY VII REBIRTH is a trademark of Square Enix; these mods are not affiliated with
or endorsed by Square Enix.
