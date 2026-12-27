# Rebirth lighting status

## Combined 0.3.0 · 2026-12-26

Private release candidate. Use [installation and removal](../../Combined/INSTALL.txt) and [the settings](settings.md).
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
- **A camera cut that changes the lamps** begins the kept bounced light again within their reach, in its first frame
  (recon.md, "The last shot's light after a cut"; 4 ms of GPU time, once). The probes that the people in the picture
  take their light from get updates of their own ("People's light after a cut"; in the inn 0.5 ms in that frame, 0.16 ms
  in the 15 after). With GI on, every lamp near the camera has its traced shadow in that frame too (1 ms).
- **The scene** is what the game has drawn since the load: environment groups, characters, foliage masks, materials
  and opaque meshlets. Direct light in PT replaces the game's only after a composite went well.
- **Frame generation**: ReShade reports generated frames too, so nothing of a frame is counted by presents (recon.md).

[The map](map.md) names the callbacks, shaders and tests, [lighting tests](lighting-tests.md) the scenes and methods,
[recon](recon.md) the findings.

### Where it stands

Ready for a release on the user's word. RTX 5070 Ti 16 GB, 4K HDR, DLSS Performance, RR 310.9.16 unless said otherwise.
[Open work](../../HANDOFF.md#open).

- [Water shaders now compile during the fade](recon.md#water-at-the-first-flight-transition-2026-12-26).
- **Command list fixes (2026-12-26)** Frame generation checks that the recording thread's last list is still alive.
  A canceled water draw cannot carry over to a later draw. The GPU report separates our own lists' recordings and
  covers their last step. `check_fast.ps1 -Build`, `gpu_crash_test.exe reached` and all 19 available tests in
  `run_tests.sh --gbv` passed. The other 30 lack their old inputs. All 63 saved-frame replays passed on
  `3c2c28b`. Later marker checks passed on NVIDIA and WARP.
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

Chapter 12, 3 to 146 s, FG off, RenoDX on. **Fly again:** `086e22d` [dropped people from
11-16% of the frames](recon.md#people-missing-from-every-second-frame-2026-12-26), fixed since.

| Mode | Average FPS | Slowest 1% |
| --- | ---: | ---: |
| Frame Limit alone (237 FPS cap) | 164.6 | 90.4 |
| Mod on, lighting off (F2) | 159.9 | 89.7 |
| Shadows and AO (default) | 78.3 | 39.5 |
| Path tracing, Performance | 56.1 | 29.5 |
| All four RT effects, Performance | 56.4 | 28.9 |
| Path tracing, Quality | 46.9 | 23.9 |
| All four RT effects, Quality | 46.6 | 22.8 |

Quality was 0.6 fps below `e309fe1`, [open](recon.md#quality-half-a-millisecond-slower-in-some-sessions-2026-12-26).

At rest in Kalm, where the processor sets the pace: 150 without us, 143 to 145 with the lighting off.

Since `72f7b0f`, [Kalm](recon.md#weighing-the-first-lamp-samples-after-a-cut-2026-12-26) flickers
less. Chapter 2's hair flash is unexplained.

Not covered: a full playthrough, a card with less than 16 GB. SDR output had a shorter check: the ship's menu and
Chapter 2's inn in every lighting, Chapter 12's cabin in PT. The game itself sometimes crashes while it closes; the
add-on ends what is left of it 45 s later (`docs/one-addon.md`, "The game that does not close").

**For the launch** (on the user's word): `docs/one-addon.md`, step 5.

### Installed and how to undo it

Builds go in through `tools/install.ps1`, which keeps the one before under `Backups\FF7Rebirth\` and writes
`install-log.txt` there. The user's INI is still their shadows and AO profile (radius 150 cm; the package's default is
90). Before all of 0.3.0: `Backups\FF7Rebirth\2026-12-23-before-guided-lighting\UNDO.txt`.
