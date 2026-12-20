# FF7 Rebirth Mods

## Combined 0.2.0 candidate

The [Combined build](Combined) pairs ray-traced shadows and ambient occlusion with the five gameplay
and rendering fixes below. Unreal keeps its own ambient lighting and reflections. Set NVIDIA DLSS in
the game to use Ray Reconstruction. **F2** switches the lighting during play.

Install **ReShade 6.9.1 with full add-on support**. The [setup guide](Combined/INSTALL.txt) covers
upgrades, optional [RenoDX HDR](https://github.com/clshortfuse/renodx/releases/tag/snapshot), settings
and removal. This is a local test candidate. The public Nexus archive remains the older experiment.

## A note on the path tracing build

**Please don’t use the archived path tracing build for a playthrough.** I’ve stopped working on path tracing for Rebirth. I’m leaving the code and my development notes here as a resource for other modders.

I’ve spent the last few months modding FF7 Rebirth. My approach to path tracing was to work with the lighting the game already had. What impressed me about [Catalyst’s work](https://www.youtube.com/watch?v=roQR2Spj2j4) was seeing him go back into scenes, move lights and add new ones by hand. That’s the kind of care I’d want in a version I’d play myself. I think he’s going to do a better job than I could, and his is the mod I’ll be waiting for.

**[Renderer source](RayTracing/src) · [Development notes](RayTracing/docs/recon.md) · [Renderer map](RayTracing/docs/map.md)**

Some of the most useful work here may be outside the path tracer, including [Vegetation and Hair Fix](VegetationAndHairFix), [NPC Motion](NpcMotion), [DLSS Frame Generation Preset B](NpcMotion/src/dlss_fg.cpp) and [anisotropic filtering](Anisotropic).

Catalyst, if anything here saves you some work, I’d be glad to see you use it. That goes for anyone else working on Rebirth, too.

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
| [Streaming Fix](StreamingFix) | Ends two kinds of long frames while the game streams: the engine keeps its upload memory instead of creating it again at every burst (running into a new area), and ReShade's log lines no longer wait for the disk (a turn of the camera) | developer reference only | [2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) |
| [Texture Upscaler](TextureUpscaler) | AI texture upscaling that builds a `~mods` package from your own install | source only | [2440](https://www.nexusmods.com/finalfantasy7rebirth/mods/2440) |
| [Unfinished Path Tracing](RayTracing) | Path-traced lighting, shadows and reflections built from the game's own geometry, denoised by DLSS Ray Reconstruction through NPC Motion | developer reference only | [2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) |

For new builds install ReShade 6.9.1 with full add-on support. Extract each ReShade add-on ZIP
into `FINAL FANTASY VII REBIRTH\End\Binaries\Win64`. The add-ons work together and with RenoDX HDR and Shader
Injector. Each folder's README has the details, settings and default keys.

## Building

Visual Studio 2022 or newer with the C++ x64 tools (CMake and Ninja come with it) and the Windows SDK.

```powershell
.\build.ps1                 # every add-on: build\<Mod>\FF7Rebirth<Mod>.addon64 and each mod's test tools
.\package.ps1 Combined     # shadows, AO and all five non-RT components
.\package.ps1 NpcMotion     # one mod's release zip: dist\FF7RebirthNpcMotion-v<version>.zip
```

For offline lighting tests use `RayTracing\build.ps1` and see `RayTracing\tests`. The
Texture Upscaler is Python; see its README. A tag `<Mod>-v<version>`, such as `NpcMotion-v0.2.0`, builds that mod
on GitHub and publishes its zip as a release.

## Layout

- One folder per mod, with its source, `config\` (the shipped ini), `docs\` and its own tools.
- `third_party\`: the ReShade and Dear ImGui headers and the DXIL hash from the DirectX Shader Compiler, shared by the
  add-ons, each with its license.
- `tools\`: scripts for investigating the game itself: starting it under RenderDoc, reading frame captures, finding
  code in the executable, measuring screenshots.

## License

MIT; see [LICENSE](LICENSE). The third-party components carry their own licenses, listed in each mod's
`THIRD_PARTY_NOTICES.md`. FINAL FANTASY VII REBIRTH is a trademark of Square Enix; these mods are not affiliated with
or endorsed by Square Enix.
