# Rebirth lighting status

## Combined 0.3.0 · 2026-12-26

Not in the release since 2026-12-27: a development build (`FF7RebirthModsLighting`). The user wants it released,
under a new goal ([HANDOFF](../../HANDOFF.md), Open, 0). This is the build as it is. [Setup](setup.txt), [settings](settings.md).
Nexus 2627 still has the old experimental renderer (0.1.0-exp1). The user plays it first and is not ready to launch
(2026-12-25): nothing goes public before their word. The [0.2.0 snapshot](archive/state-20261220.md) has the shadows
and AO build.

### Player controls

ReShade's Add-ons tab (**M2 (Home)**), FF7 Rebirth Mods, Ray Tracing and Path Tracing. Two checkboxes, one mode at a
time, changes are saved. **F2** suspends the choice for the session, and Ray Reconstruction (RR) with it: the game has
its own lighting and its own DLSS then. **Show lighting status** names the mode and any fallback over the game.

- **Ray tracing**: global illumination (GI), reflections, shadows and ambient occlusion (AO), each on its own, each
  with Performance and Quality. Shadows and AO are the default.
- **Path tracing**: one preset for direct light, bounce and reflections. It keeps the RT choices for the way back.
- **Bounced light** (0.5 to 4) for PT, GI and reflections: how strong the light the rays bring is. The sun and the
  lamps keep their level.

Needs NVIDIA DLSS (RR comes with the NPC Motion part) and DXR 1.1. Without them, during a load, and where our scene
does not fit the picture, the game lights itself. Leave `ExperimentalLighting=0`.

### What runs

- **Light from real sources alone** ([its rules](look.md); recon.md, the section of that name). PT, GI and reflections
  show what the rays bring from the sun, the sky, lamps, fires and what glows, each as strong as it looks. What comes
  off a wall indoors is shown as an eye used to the place sees it. By day the sky is a real one's under that sun,
  under clouds and by night what the picture has shown of it there. Where no light reaches, it is dark. The game's bake is not read.
- **What the game blurs.** Its motion blur runs after RR, in our own pass; the depth of field stays before it, with a
  guide for RR (recon.md, "What the game blurs before the upscaler").
- **Reflections** see the traced scene, off screen too. The rougher a surface, the more of that part it has, as its
  diffuse light does. Water uses the colour on the screen where the hit is seen there.
- **Skin, eyes, hair and brows** keep no light from frame to frame and take more rays. A layer of hair lets part of a
  light past. What characters get and mirror of the light from afar is read off the probes' shape of it.
- **RR keeps the view before a camera cut** for the way back (`RayReconstructionKeepView`).
- **A camera cut that changes the lamps** begins the kept bounced light again within their reach, in its first frame
  (recon.md, "The last shot's light after a cut"; 4 ms of GPU time, once). The probes that all in the picture takes its
  light from get updates of their own (the same section; in the inn 1 ms in that frame, 0.36 ms in the 15
  after). With GI on, every lamp near the camera has its traced shadow in that frame too (1 ms).
- **The scene** is what the game has drawn since the load: environment groups, characters, foliage masks, materials
  and opaque meshlets. Direct light in PT replaces the game's only after a composite went well.
- **Frame generation**: ReShade reports generated frames too, so nothing of a frame is counted by presents (recon.md).

[The map](map.md) names the callbacks, shaders and tests, [lighting tests](lighting-tests.md) the scenes and methods,
[recon](recon.md) the findings.

### Where it stands

**Out of the release** since 2026-12-27, for the look did not earn its cost. The way back: [open work](../../HANDOFF.md#open).
RTX 5070 Ti 16 GB, 4K HDR, DLSS Performance, RR 310.9.16 unless said otherwise.

- [Mirrors have the game's mist](recon.md#the-games-mist-2026-12-27).
- [Water shaders compile during the fade](recon.md#water-at-the-first-flight-transition-2026-12-26).
- **Command list fixes (2026-12-26)** Frame generation checks that the recording thread's last list is still alive.
  A canceled water draw cannot carry over to a later draw. The GPU report separates our own lists' recordings and
  covers their last step. `gpu_crash_test.exe reached` and later marker checks passed on NVIDIA and WARP.
- **Live checks on `5efad7b`** Chapter 12 river RT Quality, 978/978 settled frames fit. Ship PT, 2x then 4x
  frame generation. Streamline 2.8 skips the 8-bit UI pass, tested separately on D3D12.
- **In the game, 2026-12-26:** F2 gives the game its own DLSS back and runs nothing of ours (`tools/check_lighting_key.py`);
  the river and Kalm with the game's hidden passes left out (`SkipGamePasses`) look as with them drawn.
- **Settings** (2026-12-25): all 81 RT combinations and both PT presets run exactly their passes
  (`tools/check_lighting_modes.py`).
- **Chapters 2 to 14** (2026-12-25): the opening of each, in the game's lighting, PT and RT by turns, some five minutes a
  chapter (`tools/chapter_tour.py`). No crash in play. Our scene fits in 98.7 to 99.6% of the presents, the rest are loads
  and fades. At most 13.3 GB of video memory. What our
  scene lacks in the open (up to 2% of the picture) is single blades of grass.
- **Also run:** frame generation, 1440p, every render size from Ultra Performance to DLAA, another upscaler (the game
  keeps its light), RR 310.3.0 (preset D), no RenoDX.

Chapter 12, 3 to 146 s, FG off, RenoDX on. Two runs on `2727c41` in opposite orders.
`python tools/flight_table.py captures/compare/fixed_2727c41 --check-rr --check-docs`. Builds of 12-26 looked 2 fps
faster: they [dropped people](recon.md#people-missing-from-every-second-frame-2026-12-26).

| Mode | Average FPS | Slowest 1% |
| --- | ---: | ---: |
| Frame Limit alone (237 FPS cap) | 165.4 | 89.7 |
| Mod on, lighting off (F2) | 161.5 | 95.1 |
| Shadows and AO (default) | 76.5 | 39.5 |
| Path tracing, Performance | 53.8 | 28.8 |
| All four RT effects, Performance | 54.5 | 28.7 |
| Path tracing, Quality | 45.1 | 23.0 |
| All four RT effects, Quality | 44.9 | 22.1 |

At rest in Kalm, where the processor sets the pace: 150 without us, 143 to 145 with the lighting off.

Not covered: a full playthrough, a card with less than 16 GB. SDR output had a shorter check: the ship's menu and
Chapter 2's inn in every lighting, Chapter 12's cabin in PT. The game itself sometimes crashes while it closes; the
add-on ends what is left of it 45 s later (`docs/one-addon.md`, "The game that does not close").

### Installed and how to undo it

Builds go in through `tools/install.ps1 -Lighting`, which keeps the one before under `Backups\FF7Rebirth\` and writes
`install-log.txt` there. The user's INI is still their shadows and AO profile (radius 150 cm; the package's default is
90). Before all of 0.3.0: `Backups\FF7Rebirth\2026-12-23-before-guided-lighting\UNDO.txt`.
