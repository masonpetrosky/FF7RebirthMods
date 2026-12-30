# FF7 Rebirth NPC Motion

A [ReShade](https://reshade.me) add-on for **FINAL FANTASY VII REBIRTH** (PC) that fixes the motion vectors of
townspeople and other characters whose animation the game throttles, so DLSS (and the game's TAA and motion blur)
no longer smears their outlines, and lets the game's animation budget interpolate them so they move every frame. It
also sets the DLSS jitter sequence and pre-exposure the way NVIDIA's DLSS Programming Guide asks (the guide's extra
texture mip bias is available but off by default) and adds DLSS **Balanced** (58%) to the game's resolution options;
see [DLSS](#dlss).

## The problem

Rebirth (Unreal Engine 4.26) limits how much time it spends on character animation with Unreal's animation
budget allocator: characters at medium distance are animated only every second or third frame, and Square Enix
turned the budget's interpolation off (`a.Budget.MaxInterpolatedComponents=0`). Every skinned mesh keeps two bone
buffers on the GPU, the current pose and the previous one, and the velocity pass compares them. On a frame without
an animation update, UE 4.26 still binds the older pose as the previous one, so the motion vectors repeat the last
update's movement while the character stands still on screen. In Kalm, 37-64 of about 270 character draws per frame
carried motion that had not happened, up to 4 pixels at 1080p render resolution. DLSS then reprojects those
characters' history from the wrong place. (UE 4.27 added the missing check.)

## What the add-on does

- **Motion vectors**: at every draw whose vertex shader reads `PreviousBoneMatrices`, if the draw's `BoneMatrices`
  buffer was already a current bone buffer in the previous frame (the game allocates a new one for every pose
  update), the mesh was not updated, so the add-on points the draw's `PreviousBoneMatrices` descriptor at the current
  bones. The character's skinning motion is zero for that frame; its movement through the world still produces
  motion vectors. Shaders are recognised by name (DXIL reflection), not by hash.
- **Interpolation** (`InterpolatedCharacters`): before the world loads, the add-on sets the budget's
  `MaxInterpolatedComponents` (both of the game's budget profiles) so throttled characters get an interpolated pose
  on the frames they are not evaluated. In Kalm this left 5 of about 207 character draws per frame without a new pose, at nearly the same frame rate
  (100-102 fps against about 104 before, though measured with different DLSS presets). Switching the budget off completely (`AnimationBudget=0`) animates everyone every
  frame but made the game CPU-bound (about 60 instead of 100 fps on an i7-13700KF).

## DLSS

For our lighting ([a development build](../RayTracing/docs/setup.txt)), use NVIDIA DLSS, both resolution limits at 50% for 4K Performance and
**Ray Reconstruction on Auto**. We recommend [NVIDIA 310.9.16](https://github.com/NVIDIA/DLSS/releases/tag/v310.9.16).
The game supplies its own libraries and can also run the original 310.3. Only developers need the SDK.
Open the NPC Motion overlay to check the runtime and what the current view requested. The driver can override it.
Expand **NPC Motion and DLSS diagnostics** for motion counts, hook details and Ray Reconstruction guide views.

Without Ray Reconstruction, **Auto** asks for the Super Resolution model NVIDIA recommends in place of the game's
deprecated E, which stays the fastest choice. Restart after a change. We recommend NVIDIA's newer DLSS and Streamline
files: the [installation guide](../Combined/INSTALL.txt) says where they go. What each model costs is in
[the measurements](docs/dlss-models.md).

Rebirth runs DLSS super resolution through Square Enix's own NGX integration. Checked against NVIDIA's DLSS
Programming Guide (31 March 2026) at 4K output in Performance mode (render 1920x1080):

- **Balanced mode** (`BalancedStep`, since 0.2.0): the game has no DLSS quality setting; it sets the render
  scale with the graphics options' dynamic resolution lower and upper limits, which offer 33, 50, 66 and 100% (both
  limits at one value give a fixed scale: Ultra Performance, Performance, Quality, native resolution). The game's own
  code already knows 58.8% (1/1.7) and runs DLSS in its Balanced mode for a render scale from 0.58 to 0.66; only the
  menu leaves it out. The add-on adds 58% to both lists, so the game offers, saves and applies it like its own values.
  At 4K both limits at 58% render 2259x1271, a little more than NVIDIA's Balanced size (2227x1253, which the game
  creates DLSS for); outside the game, DLSS 310.9.1 gave the same output for that frame whether created for 2227x1253
  or 2259x1271 (presets K, L and M), as it does for the game's own 100% on a Quality feature
  (`NpcMotion/tools/dlss_subrect_check.cpp`). If you remove the add-on while 58% is selected, the game keeps rendering
  at 58% until you choose another value. The overlay shows the mode and sizes DLSS runs with (with `DlssPreExposure`
  or `DlssProbe` on), e.g. "Balanced: render 2259x1271 -> 3840x2160".
- **Jitter** (`JitterPhases`): the game keeps Unreal's 8 jitter positions at every render scale; the guide asks for at
  least 32 in Performance mode. The add-on raises `r.TemporalAASamples` to 32.
- **Pre-exposure** (`DlssPreExposure`): the engine pre-exposes the scene colour, but the game tells DLSS the
  pre-exposure is 1; the guide asks for the real value at every evaluation. The add-on hooks the game's NGX calls and
  passes the engine's value, read from the View buffer at the frame's first character draw (a frame without one gets
  the latest value read).
- **Texture mip bias** (`ExtraMipBias`, off by default): the game samples textures with a bias of log2(render width /
  output width), -1 in Performance mode, and the guide asks for one level more: -2, i.e. `ExtraMipBias=-1`, which the
  add-on adds while the image is upscaled (not at DLAA). Screenshots of one spot in Kalm at -2, -1 and -2 again
  (`tools/measurements/shot_bands.py`) showed no measurable gain in median texture detail: fine detail -2 against -1 had a median
  ratio of 1.000, against 0.994 between the two -2 shots. But about a tenth of the tiles had at least 5% more fine
  detail in both -2 shots, where 1.4% differ that much between the two, so some surfaces do get a little sharper; the
  test does not show which, or how they look in motion. With the
  [FF7RebirthTextureUpscaler](../TextureUpscaler) mod installed, near walls and
  beams already show their top mip at -1, so they cannot gain. A positive bias made textures obviously blurry, so the
  bias does reach the materials.

Switched back and forth while playing (F5, F4), the jitter and pre-exposure changes made no noticeable difference;
they are on because the guide asks for them. The keys (F5, F4, End) and the overlay's checkboxes switch these settings
for the session; the ini sets what the game starts with.

## Installation

1. Install **ReShade 6.9.1 with full add-on support** (the "with full add-on support" download from
   [reshade.me](https://reshade.me)). Point it at
   `...\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ff7rebirth_.exe` and choose **DirectX 12**.
2. Download the latest `FF7RebirthNpcMotion-v*.zip` from
   [Nexus Mods](https://www.nexusmods.com/finalfantasy7rebirth/mods/2441) or
   [Releases](https://github.com/masonpetrosky/FF7RebirthMods/releases) (0.1.0 is in the
   [former repository](https://github.com/masonpetrosky/FF7RebirthNpcMotion/releases)) and extract it into the same
   `Win64` folder, so you end up with the files below. The zip's ini replaces yours: when updating, keep a copy of your
   ini if you changed it.
   ```
   Win64\FF7RebirthNpcMotion.addon64
   Win64\FF7RebirthNpcMotion.ini
   Win64\FF7RebirthNpcMotion\dxcompiler.dll
   ```
   The add-on reads shader names with Microsoft's `dxcompiler.dll`. With the
   [FF7 Rebirth Vegetation and Hair Fix](../VegetationAndHairFix) installed, its
   `FF7RebirthVegetationAndHairFix\dxcompiler.dll` works too (since 0.2.0; 0.1.0 finds it only under the add-on's
   earlier names, `FF7RebirthVegetationFix` and `FF7RebirthHairFix`).

Tested with game build 23447986 (Steam, October 2026) and ReShade 6.8.0 on an RTX 5070 Ti, alongside the
Vegetation and Hair Fix, [FF7 Rebirth Anisotropic Filtering](../Anisotropic) and
[RenoDX](https://github.com/clshortfuse/renodx)'s FF7 Rebirth add-on. To uninstall, delete
`FF7RebirthNpcMotion.addon64`, `FF7RebirthNpcMotion.ini` and the `FF7RebirthNpcMotion` folder.

## Settings

`FF7RebirthNpcMotion.ini` (the ReShade overlay's Add-ons tab shows per-frame counters). The keys work while the game's
window is in front and neither Alt nor Ctrl is held.

| Key | Default | Meaning |
| --- | --- | --- |
| `Enabled` | 1 | Fix the motion vectors of characters that were not updated this frame. |
| `ToggleKey` | 118 (F7) | Virtual-key code that switches the fix on and off; 0 = none. |
| `InterpolatedCharacters` | 64 | Characters the animation budget may interpolate; -1 = the game's value (0). Startup. |
| `AnimationBudget` | 1 | 0 = switch the game's animation budget off at startup (expensive, see above). |
| `LogStats` | 0 | 1 = write counters and the frame rate to `ReShade.log` every 600 frames. |
| `BalancedStep` | 1 | Add 58% (DLSS Balanced) to the dynamic resolution limits in the graphics options; 0 = the game's 33, 50, 66 and 100%. Startup. |
| `JitterPhases` | 32 | Jitter positions per sequence for DLSS; 0 = the game's 8. `JitterKey` (116, F5) switches between the two for the session. |
| `DlssPreExposure` | 1 | Pass the engine's pre-exposure to DLSS. `PreExposureKey` (115, F4) switches it for the session. 0 with `DlssProbe=0` leaves the game's DLSS calls alone. |
| `ExtraMipBias` | 0 | Extra texture mip bias on top of the game's; 0 = leave the game's code alone. A non-zero value patches the game's bias at startup; `MipBiasKey` (35, End) switches it for the session, and the overlay's slider changes and saves it. |
| `RayReconstruction` | -1 | DLSS Ray Reconstruction in place of super resolution: -1 = while [Ray Tracing](../RayTracing)'s lighting is on, which needs it; 1 = always, 0 = never. |
| `RayReconstructionPreset` | Auto | Request F on 310.9+, D on 310.3. Manual choices are D, E and F, subject to the library check. |
| `SuperResolutionPreset` | -1 | The model while Ray Reconstruction is off. -1 (Auto): NVIDIA's for the mode (K, M at Performance, L at Ultra Performance), K on RTX 20/30 and with DLSS files older than 310.5. 0 keeps the game's E; 5 and 10–13 request E and J through M. |
| `DlssFgPresetB` | 1 | Request Frame Generation's preset B, which handles the HUD apart from the scene. Needs Streamline 2.11+ and `nvngx_dlssg.dll` 310.6+. |
| `DlssFgHdrUiAlpha` | 1 | Supply 8-bit HUD opacity in HDR when the request succeeds, converted to the way Frame Generation mixes HUD and scene. |
| `DlssProbe` | 0 | Development: log what the game passes to DLSS to `FF7RebirthNpcMotion_dlss.log` (F6 logs 120 evaluations). |

## Building

Visual Studio 2022 or newer with the C++ x64 tools. In the repository root, `.\build.ps1` builds every add-on; this
one's files are `build\NpcMotion\FF7RebirthNpcMotion.addon64`, `build\NpcMotion\reflect_test.exe` (checks the bone
register lookup on shaders saved from a capture), `build\NpcMotion\bias_routine_test.exe` (runs the texture bias
routine the way the game enters it) and `build\NpcMotion\resolution_menu_test.exe` (finds the resolution menu code in
the installed `ff7rebirth_.exe`, or the one given, and checks the values the changed loops read). `.\package.ps1 NpcMotion` also assembles the release zip in `dist\`, with
`dxcompiler.dll` from a pinned DirectX Shader Compiler release; pushing a `NpcMotion-v*` tag builds and publishes it on
GitHub.

## Investigation

`docs/recon.md` is the log: RenderDoc captures of Kalm (the game needs a small in-memory patch to run under RenderDoc,
`tools/psopatch.py` in the repository root), the base pass velocity, the bone buffers across three consecutive frames,
the engine code that binds them, and the in-game measurements. The repository's `tools/` folder holds the capture and
analysis scripts that work for any FF7 Rebirth mod (`tools/decode_png16.ps1` and `tools/measurements/shot_bands.py` measure texture
detail in screenshots of one spot, ReShade's 16-bit HDR PNGs); `NpcMotion/tools/` holds the skinning ones.

## License

MIT; see [LICENSE](../LICENSE). `src/descriptor_mirror.*` and the repository's `common/layouts.*` are adapted from
ReShade's descriptor tracking example (Copyright (C) 2021 Patrick Mours, BSD-3-Clause OR MIT); `third_party/reshade` and
`third_party/imgui` in the repository root carry their own licenses. FINAL FANTASY VII REBIRTH is a trademark of Square
Enix; this project is not affiliated with or endorsed by Square Enix.
