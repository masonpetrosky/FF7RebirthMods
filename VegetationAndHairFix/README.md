# FF7 Rebirth Vegetation and Hair Fix

A [ReShade](https://reshade.me) add-on for **FINAL FANTASY VII REBIRTH** (PC) that removes the
grainy, screen-door dithering on trees, grass and other foliage when playing with
**DLSS, DLAA or FSR**, and gives hair and fur **soft edges**: every see-through strand
is blended as finely as the artists painted it, instead of being dithered or cut away.

This add-on was called **FF7 Rebirth Vegetation Fix** before version 0.3.0 and **FF7 Rebirth Hair
Fix** before 0.2.0. If you have either installed, see [Upgrading](#upgrading).

![Grass at 4K with DLSS Performance (preset L), enlarged 2x: the game's dithering on the left, with the fix on the right](docs/vegetation-comparison.png)

![Cloud's hair at 4K with DLSS Performance, enlarged 3x: the game's dithering on the left, soft edges on the right](docs/hair-comparison.png)

## Why foliage and hair look grainy

Rebirth draws leaves, grass, hair cards and fur as *dithered* masked materials. Instead of blending
semi-transparent pixels, every pixel is either kept or discarded by comparing its opacity against
an animated blue-noise pattern (UE's `View_SpatiotemporalBlueNoiseVolumeTexture`):

```
keep pixel if  opacity > noise.x * 255/256 + 1/512
```

The game's own TAA averages that noise over several frames into smooth translucency. DLSS and FSR
treat much of it as real detail and keep it, so thin leaves, grass blades and hair end up dotted
and see-through, like a screen door.

## What the add-on does

As the game creates its pipelines, the add-on looks for that exact comparison in every pixel
shader (disassembling the DXIL with Microsoft's `dxcompiler.dll`) and rewrites it. Because it
matches the pattern rather than specific shader hashes, it covers every foliage, hair and fur
material automatically, including ones a future game patch adds. Work happens on a background
thread and patched shaders are cached on disk, so later launches skip the analysis. The separate
dither used for LOD transitions and for fading out characters close to the camera stays as the
game shipped it.

Characters and scenery are patched separately. A pipeline counts as a character when its vertex
shader reads Unreal's `BoneMatrices` buffer, which every skinned mesh does: hair, fur and clothing.
Everything else is scenery, including Square Enix's mesh-shader renderer that draws most trees,
rocks and buildings.

**Scenery** gets a plain alpha test, which DLSS/FSR can anti-alias cleanly:

```
keep pixel if  opacity > threshold + (noise - 0.5) * dither_strength      (dither_strength 0 by default)
```

**Characters** get soft edges: the picture the dithering stands for, worked out at every pixel.

1. The game draws and lights hair with its own dithering, so each pixel holds one of the
   overlapping strands there, fully lit, and the pixels around it hold others.
2. Beside each hair draw, the add-on draws the same geometry into four layers with a variant of its
   pixel shader. Each layer keeps the nearest strand above its own opacity: base colour, exact
   opacity, direction, depth, and which draw it belongs to.
3. After the game's lighting and fog, a compute pass puts each pixel together from its layers.
   Each strand covers its exact share, lit as the pixels around it are that show the same strand,
   with what lies behind the hair showing through the rest.

Hair keeps the depth and density the artists gave it, without the grain. How it was measured:
[docs/layered-hair.md](docs/layered-hair.md).

## Installation

1. Install **ReShade 6.9.1 with full add-on support** (the "with full add-on support" download from
   [reshade.me](https://reshade.me)). Point it at
   `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ff7rebirth_.exe` and choose **DirectX 12**.
   You don't need to pick any effect shaders.
2. Download the latest `FF7RebirthVegetationAndHairFix-v*.zip` from
   [Nexus Mods](https://www.nexusmods.com/finalfantasy7rebirth/mods/2443) or
   [Releases](https://github.com/masonpetrosky/FF7RebirthMods/releases) (older versions are in the
   [former repository](https://github.com/masonpetrosky/FF7RebirthVegetationAndHairFix/releases)) and extract it
   into the same `Win64` folder, so you end up with the files below. The zip's ini replaces yours: when updating,
   keep a copy of your ini if you changed it.
   ```
   Win64\ff7rebirth_.exe
   Win64\dxgi.dll                                   (ReShade)
   Win64\FF7RebirthVegetationAndHairFix.addon64
   Win64\FF7RebirthVegetationAndHairFix.ini
   Win64\FF7RebirthVegetationAndHairFix\dxcompiler.dll
   ```
3. Start the game. Patching begins a few seconds after the title screen appears.

### Upgrading

From **Vegetation Fix 0.2.0** or **Hair Fix 0.1.0**:

1. Extract the new zip as above.
2. Delete the old add-on and its folder from `Win64`: `FF7RebirthVegetationFix.addon64` and the
   `FF7RebirthVegetationFix` folder (or `FF7RebirthHairFix.addon64` and the `FF7RebirthHairFix`
   folder).
3. Start the game once. The add-on takes over your settings from the old ini
   (`FF7RebirthVegetationFix.ini` or `FF7RebirthHairFix.ini`); after that you can delete it too.

Soft edges are on by default; your character threshold is used when you switch them off. If the old add-on is still installed, the overlay and ReShade.log remind you to delete it.

## Settings

Open the ReShade overlay (**Home**), go to the **Add-ons** tab and expand
**FF7 Rebirth Vegetation and Hair Fix**. Changes apply live and are saved to
`FF7RebirthVegetationAndHairFix.ini`. **Enabled** switches between your settings and the game's
original shaders instantly, for comparison.

**Scenery** (trees, plants, grass and everything else):

| Setting | Default | What it does |
| --- | --- | --- |
| Opacity threshold | 0.40 | Pixels more opaque than this are drawn. Lower = fuller leaves with chunkier edges, higher = finer but thinner and more see-through. |
| Dither strength | 0.00 | 0 = clean alpha test. Values around 0.2–0.3 bring back a little softness at the edges. 1 = the game's original dithering. |
| Game's dithering | | Sets threshold 0.50 and dither strength 1.00, the game's own test. Its shaders are then left alone. |

**Characters** (hair, fur, clothing):

| Setting | Default | What it does |
| --- | --- | --- |
| Soft edges | on | Every see-through layer of hair and fur blended as it is painted; nothing to adjust. Off = the scenery-style settings below. |
| Opacity threshold, Dither strength | 0.40, 1.00 | With soft edges off: as for scenery (0.50 / 1.00 is the game's own dithering). |

In the ini, the scenery settings are `SceneryThreshold` and `SceneryDitherStrength`; the character
settings are `SoftEdges` and, with soft edges off, `Threshold` and `DitherStrength`.

Hotkeys are [virtual-key codes](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes)
in the ini, 0 = none. They work while the game's window is in front and neither Alt nor Ctrl is held:

- `ToggleKey` switches the whole fix on and off (for example `119` for F8).
- `SoftEdgesKey` switches soft edges on and off, so you can compare them with a clean cutout (for
  example `117` for F6). With Shift held it cycles the debug views (see Developer).

## Notes

- It applies to every material that uses this dithering. Grass and foliage follow the scenery
  settings; fur is on skinned meshes, so it follows the character settings.
- Soft edges cost about 0.2 ms a frame with only Cloud on screen, 0.6 ms with all seven of the party and 0.5 to
  0.8 ms in Kalm's crowded square (4K
  with DLSS Performance, RTX 5070 Ti): two extra draws per hair, fur or eyelash mesh and a few
  compute passes at render resolution, after the fog pass and once glass and smoke are drawn. They take about 300 MB of video memory
  there, 1.2 GB at a render resolution of 3840x2160. They need the game's fog pass, which every area tested so
  far has; ReShade.log warns if hair is drawn for a while without one (the hair then shows the
  game's dithering).
- First launch: dithered pipelines are patched in the background over the first seconds of play,
  so foliage and hair can look dithered briefly. Patched shaders are cached in
  `Win64\FF7RebirthVegetationAndHairFix\cache`. It's safe to delete that folder.
- Tested with game version 1.005 (Steam build 23447986, October 2026), ReShade 6.8.0 and DLSS
  310.3 (preset L) on an RTX 5070 Ti, together with RenoDX HDR, Shader Injector 2.2.1 and the
  [NPC Motion](../NpcMotion) and
  [Anisotropic Filtering](../Anisotropic) add-ons.
- Game version 1.004 should work too, since the add-on doesn't patch the game's executable, but
  it's untested.

## Uninstall

Delete `FF7RebirthVegetationAndHairFix.addon64`, `FF7RebirthVegetationAndHairFix.ini` and the
`FF7RebirthVegetationAndHairFix` folder from `Win64`. To remove ReShade too, delete `dxgi.dll`,
`ReShade.ini` and `ReShade.log`.

## Building

Requires Visual Studio 2022 or newer with the C++ x64 tools (CMake and Ninja are included) and the
Windows SDK (its `dxc` compiles the add-on's compute shaders). In the repository root:

```powershell
.\build.ps1                        # every add-on; this one is build\VegetationAndHairFix\FF7RebirthVegetationAndHairFix.addon64,
                                   # build\VegetationAndHairFix\dxilpatch.exe and softedges_test.exe
.\package.ps1 VegetationAndHairFix # dist\FF7RebirthVegetationAndHairFix-v<version>.zip (downloads the pinned DXC release)
```

Pushing a `VegetationAndHairFix-v*` tag builds and publishes the zip on GitHub.

Developer tools:

- `dxilpatch.exe <dxc dir> <input dir> <output dir> [threshold] [dither strength]` runs the shader
  patch over a folder of dumped `.cso` files, and `dxilpatch.exe --layers <dxc dir> <input dir>
  <output dir>` makes the variants that fill the soft edges' layers. That's useful for checking
  the patterns still match after a game update. Shaders can be dumped from the add-on's
  **Developer** section.
- `softedges_test.exe` compares the soft-edge compute passes on synthetic frames with the same passes
  worked out on the CPU, with the Direct3D 12 debug layer and GPU-based validation.
- The **Developer** section has the soft-edge debug views: the hair's opacity, its light alone,
  and the game's own hair pixels.

## License

MIT; see [LICENSE](../LICENSE). Third-party components are listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). FINAL FANTASY VII REBIRTH is a trademark of
Square Enix; this project is not affiliated with or endorsed by Square Enix.
