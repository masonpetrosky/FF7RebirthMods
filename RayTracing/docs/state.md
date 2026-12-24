# Rebirth lighting status

## Combined 0.3.0 · 2026-12-24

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

The source has the one look, two outside reviews' findings and the frame generation faults fixed, all with tests.

Left, in this order:
1. The whole gate on this source (`replay_capture_set.py` on the saved frames, `run_tests.sh --gbv`).
2. Films of the same places in PT and RT against the build before: the mine, Kalm's inn, Chapters 4 and 5, the cabin's
   close-ups, the menu portrait. Then the other chapters' openings (`tools/chapter_tour.py`).
3. A session of each mode with frame generation on, water included.
4. Costs and noise in the game, the benchmark flights again (`tools/bench_lighting.py`; the last ones, below, are of
   the bake-bound build of 2026-12-23).
5. The package, its smoke test, the install and the user's settings and saves checked.

Single runs of the Chapter 12 flight on 2026-12-23, 4K HDR, DLSS Performance, frame generation off:

| Mode | FPS | p99 frame time (ms) |
| --- | ---: | ---: |
| Game | 99.85 | 13.59 |
| Default shadows and AO | 74.13 | 19.77 |
| All RT Performance | 53.06 | 27.00 |
| PT Performance | 54.80 | 25.85 |
| All RT Quality | 42.13 | 34.23 |
| PT Quality | 47.43 | 29.81 |

Not covered: a full playthrough, a card with less than 16 GB.

### Installed and how to undo it

Builds go in through `tools/install.ps1`, which keeps the one before under `Backups\FF7Rebirth\` and writes
`install-log.txt` there. The user's INI is still their shadows and AO profile (radius 150 cm; the package's default is
90). Before all of 0.3.0: `Backups\FF7Rebirth\2026-12-23-before-guided-lighting\UNDO.txt`.
