# Rebirth lighting status

## Combined 0.3.0 · 2026-12-25

Private release candidate. Use [installation and removal](../../Combined/INSTALL.txt) and [the settings](settings.md).
Nexus 2627 still has the old experimental renderer (0.1.0-exp1). A public release waits for the user's word. The
[0.2.0 snapshot](archive/state-20261220.md) has the shadows and AO build.

### Player controls

ReShade's Add-ons tab (**M2 (Home)**), FF7 Rebirth Mods, Ray Tracing and Path Tracing. Two checkboxes, one mode at a
time, changes are saved. **F2** suspends the choice for the session and leaves Ray Reconstruction (RR) on. **Show
lighting status** names the mode and any fallback over the game.

- **Ray tracing**: global illumination (GI), reflections, shadows and ambient occlusion (AO), each on its own, each
  with Performance and Quality. Shadows and AO are the default.
- **Path tracing**: one preset for direct light, bounce and reflections. It keeps the RT choices for the way back.
- **Bounced light** (0.5 to 4) for PT, GI and reflections: how strong the light the rays bring is. The sun and the
  lamps keep their level.

Needs NVIDIA DLSS (RR comes with the NPC Motion part) and DXR 1.1. Without them, during a load, and where our scene
does not fit the picture, the game lights itself. Leave `ExperimentalLighting=0`.

### What runs

- **One look** (the user's ruling, 2026-12-24; [recon](recon.md), "One look"). Where our bounced light runs (PT, GI,
  reflections) a surface gets the light the rays bring, over a third of the artists' baked light (`kFill`), which
  counts where the rays find the place open. No bounds by the bake, no raw mode beside it.
- **Daylight within** a cave or a house: the bake says how much gets in, the rays where it falls. The artists' own
  dimmers of the sun and of the ambient light hold on what they marked.
- **Reflections** see the traced scene, off screen too. The rougher a surface, the more of the third it has, as its
  diffuse light does. Water uses the colour on the screen where the hit is seen there.
- **Skin, eyes, hair and brows** keep no light from frame to frame and take more rays. A layer of hair lets part of a
  light past. What characters get and mirror of the light from afar is read off the probes' shape of it.
- **RR keeps the view before a camera cut** for the way back (`RayReconstructionKeepView`).
- **The scene** is what the game has drawn since the load: environment groups, characters, foliage masks, materials
  and opaque meshlets. Direct light in PT replaces the game's only after a composite went well.
- **Frame generation**: ReShade reports generated frames too, so nothing of a frame is counted by presents (recon.md).

[The map](map.md) names the callbacks, shaders and tests, [lighting tests](lighting-tests.md) the scenes and methods,
[recon](recon.md) the findings.

### Where it stands

Ready for a release on the user's word. Tested on the build of `7e192f0` (tag `final1`), RTX 5070 Ti 16 GB, 4K HDR,
DLSS Performance, RR 310.9.16 unless said otherwise:

- **Offline:** `run_tests.sh --gbv`, the saved frames' 60 replays and `rr_test` pass. Tests whose captures are gone are
  skipped by name.
- **Settings:** all 81 RT combinations and both PT presets run exactly their passes (`tools/check_lighting_modes.py`).
- **Chapters 2 to 14:** the opening of each, in the game's lighting, PT and RT by turns, some five minutes a chapter
  (`tools/chapter_tour.py`). No crash in play. Our scene fits in 98.7 to 99.6% of the presents, the rest are loads and
  fades. Skin, hair and cloth are clean from the first frame after a cut. At most 13.3 GB of video memory. What our
  scene lacks in the open (up to 2% of the picture) is single blades of grass.
- **Also run:** frame generation, 1440p, every render size from Ultra Performance to DLAA, another upscaler (the game
  keeps its light), RR 310.3.0 (preset D), no RenoDX.

Single runs of the Chapter 12 flight on 2026-12-25, frame generation off:

| Mode | FPS | p99 frame time (ms) | FPS on 2026-12-23 |
| --- | ---: | ---: | ---: |
| Game | 100.4 | 13.2 | 99.9 |
| Default shadows and AO | 64.2 | 25.8 | 74.1 |
| PT Performance | 43.2 | 34.6 | 54.8 |
| All RT Performance | 41.9 | 37.9 | 53.1 |
| PT Quality | 34.7 | 45.0 | 47.4 |
| All RT Quality | 32.9 | 48.3 | 42.1 |

The build of 2026-12-23 was bound to the bake and took fewer rays on skin, hair and white cloth.

Not covered: a full playthrough, a card with less than 16 GB, output in SDR (the game follows Windows' HDR setting).
The game itself now and then crashes while it closes (once in these 13 sessions); the add-on ends what is left of it
45 s later (`docs/one-addon.md`, "The game that does not close").

Next: publishing, on the user's word. After that, the frame time of the default profile.

### Installed and how to undo it

Builds go in through `tools/install.ps1`, which keeps the one before under `Backups\FF7Rebirth\` and writes
`install-log.txt` there. The user's INI is still their shadows and AO profile (radius 150 cm; the package's default is
90). Before all of 0.3.0: `Backups\FF7Rebirth\2026-12-23-before-guided-lighting\UNDO.txt`.
