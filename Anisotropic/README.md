# FF7 Rebirth Anisotropic Filtering

A [ReShade](https://reshade.me) add-on for **FINAL FANTASY VII REBIRTH** (PC) that raises the anisotropic filtering
of the game's textures from its fixed 4x to 16x. Anisotropic filtering keeps textures sharp on surfaces seen at a
shallow angle, such as floors and roads; at 4x they blur a short way from the camera.

## The problem

Rebirth (Unreal Engine 4.26) has no anisotropic filtering option, and nothing in its configuration sets
`r.MaxAnisotropy` (Square Enix's scalability settings leave it out), so its texture samplers get Unreal's default of
4x. So do the two samplers Square Enix added to the View uniform buffer, `SharedAnisotropic4XWrappedSampler` and
`SharedAnisotropic4XClampedSampler`, through which the materials sample their textures. Logged over a short play
session, every anisotropic sampler the game created asked for 4x (with wrap, clamp and mirror addressing in various
combinations) except one at 8x and one at 1x, and no root signature carried an anisotropic static sampler.

## What the add-on does

The add-on handles ReShade's `create_sampler` event, which sees every sampler the game creates, in descriptor heaps and
as static samplers in root signatures. An anisotropic sampler that asks for 2x or more gets `MaxAnisotropy` (16 by
default) instead. Samplers the game creates at 1x (anisotropic filtering off) and samplers without anisotropic
filtering are left alone, and the mip bias, addressing and LOD range stay as the game set them.

The add-on reads the level when the game starts, and Unreal reuses each sampler it has created for the rest of the
session, so a new level applies from the next start. `ReShade.log` lists the first 64 distinct anisotropic sampler descriptions as the game creates them, for example

    [Anisotropic] The game asked for 4x, wrap/wrap/wrap, mip bias +0.00, filter 0x55; set to 16x.

The Add-ons tab shows the creation count for each retained description and a combined count of
creations outside that set. Filtering still applies to every eligible sampler. Simultaneous devices
share the counters, which reset when the last device goes away. The overlay reuses its snapshot
until a sampler is recorded or the counters reset.

Tested with ReShade 6.8.0 alongside [RenoDX](https://github.com/clshortfuse/renodx)'s FF7 Rebirth add-on, the
[FF7 Rebirth Vegetation and Hair Fix](../VegetationAndHairFix) and
[FF7 Rebirth NPC Motion](../NpcMotion).

The cost is small. In a town scene at 4K with DLSS Performance on an RTX 5070 Ti, the median GPU time per frame was
11.27 ms at 16x and 11.13 ms at the game's 4x, about 1% (15 seconds each, measured with PresentMon).

## Installation

1. Install **ReShade 6.9.1 with full add-on support** (the "with full add-on support" download from
   [reshade.me](https://reshade.me)). Point it at
   `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ff7rebirth_.exe` and choose **DirectX 12**.
2. Download the latest `FF7RebirthAnisotropic-v*.zip` from
   [Nexus Mods](https://www.nexusmods.com/finalfantasy7rebirth/mods/2442) or
   [Releases](https://github.com/masonpetrosky/FF7RebirthMods/releases) (0.1.0 is in the
   [former repository](https://github.com/masonpetrosky/FF7RebirthAnisotropic/releases)) and extract it into the same
   `Win64` folder, so you end up with:
   ```
   Win64\FF7RebirthAnisotropic.addon64
   Win64\FF7RebirthAnisotropic.ini
   Win64\FF7RebirthAnisotropic\licenses\...
   ```

Tested with game build 23447986 (Steam, October 2026). To uninstall, delete `FF7RebirthAnisotropic.addon64`,
`FF7RebirthAnisotropic.ini` and the `FF7RebirthAnisotropic` folder.

## Settings

`FF7RebirthAnisotropic.ini`:

| Key | Default | Meaning |
| --- | --- | --- |
| `MaxAnisotropy` | 16 | Level for the game's anisotropic samplers, 1-16; 0 = leave the game's samplers alone. The overlay's Add-ons tab offers 2x, 4x, 8x and 16x and saves the choice here. Applies from the next start. |

## Building

Visual Studio 2022 or newer with the C++ x64 tools. In the repository root, `.\build.ps1` builds every add-on (this one
is `build\Anisotropic\FF7RebirthAnisotropic.addon64`), and `.\package.ps1 Anisotropic` also assembles the release zip
in `dist\`; pushing an `Anisotropic-v*` tag builds and publishes it on GitHub.

## License

MIT; see [LICENSE](../LICENSE). `third_party/reshade` and `third_party/imgui` in the repository root carry their own
licenses. FINAL FANTASY VII
REBIRTH is a trademark of Square Enix; this project is not affiliated with or endorsed by Square Enix.
