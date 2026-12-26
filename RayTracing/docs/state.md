# Rebirth lighting status

## Combined 0.3.0 · 2026-12-26

Private release candidate. Use [installation and removal](../../Combined/INSTALL.txt) and [the settings](settings.md).
Nexus 2627 still has the old experimental renderer (0.1.0-exp1). The user plays it first and is not ready to launch
(2026-12-25): nothing goes public before their word. The [0.2.0 snapshot](archive/state-20261220.md) has the shadows
and AO build.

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

Ready for a release on the user's word. Tested on the build of `7e192f0` (tag `final1`), RTX 5070 Ti 16 GB, 4K HDR,
DLSS Performance, RR 310.9.16 unless said otherwise. Since then only the light after a camera cut has changed (tag
`cut5`: `run_tests.sh --gbv`, nine of the saved frames' replays, and Chapter 2's opening in PT and RT).

- **Offline:** `run_tests.sh --gbv`, the saved frames' 60 replays and `rr_test` pass. Tests whose captures are gone are
  skipped by name. On `cut5`: the gate, and the replays that the probes and the cache light (`kalm`, `ship`, `street` and
  `face` `.player`, `street.stale`, `street.gi`, `street.pt_reference`, `street.probes_rr`, and the new `kalm.cuts`).
- **Settings:** all 81 RT combinations and both PT presets run exactly their passes (`tools/check_lighting_modes.py`).
- **Chapters 2 to 14:** the opening of each, in the game's lighting, PT and RT by turns, some five minutes a chapter
  (`tools/chapter_tour.py`). No crash in play. Our scene fits in 98.7 to 99.6% of the presents, the rest are loads and
  fades. Skin, hair and cloth are clean from the first frame after a cut. At most 13.3 GB of video memory. What our
  scene lacks in the open (up to 2% of the picture) is single blades of grass.
- **Also run:** frame generation, 1440p, every render size from Ultra Performance to DLAA, another upscaler (the game
  keeps its light), RR 310.3.0 (preset D), no RenoDX.

The Chapter 12 flight on 2026-12-25 (`final1`), seconds 3 to 148, frame generation off, the mean of two unfilmed runs
(`tools/compare_film.py record --unfilmed`, then `fps`):

| Mode | FPS | Slowest 1% |
| --- | ---: | ---: |
| The game without us, its own limit of 120 lifted | 165 | 95 |
| Our other parts, the lighting not loaded | 130 | 78 |
| Everything on, the lighting off (F2: RR stays on) | 101 | 63 |
| Default shadows and AO | 71 | 35 |
| PT Performance | 49 | 26 |
| All RT Performance | 49 | 25 |
| PT Quality | 40 | 20 |
| All RT Quality | 39 | 19 |

Known: faint white specks on the floor and the door for one picture after the fifth cut of Chapter 2's opening; about
one cut in twenty to another place leaves a door up to 1.5x too bright for a second.

Not covered: a full playthrough, a card with less than 16 GB. Output in SDR (the game follows Windows' HDR
setting) had a shorter check: the ship's menu and Chapter 2's inn in every lighting, Chapter 12's cabin in PT.
The game itself now and then crashes while it closes (once in these 13 sessions); the add-on ends what is left of it
45 s later (`docs/one-addon.md`, "The game that does not close").

**For the launch** (on the user's word; `docs/one-addon.md`, step 5): the public texts wait on the local branch
`launch-0.3.0`, with `@@PICTURES@@` where the pictures go; Nexus's is `dist/nexus/lighting-0.3.0.bbcode`. Films of five
scenes in every mode are in `captures/compare` (`tools/compare_video.py` makes the pictures and videos). They need no
filming again (the user, 2026-12-25), but PT and RT there are the build before the cut fix: take no shot whose first
second glows. Then the saved frames' replays and the package on the build that ships.

After that: the frame time of the default profile, and Ray Reconstruction off where the lighting is off.

### Installed and how to undo it

Builds go in through `tools/install.ps1`, which keeps the one before under `Backups\FF7Rebirth\` and writes
`install-log.txt` there. The user's INI is still their shadows and AO profile (radius 150 cm; the package's default is
90). Before all of 0.3.0: `Backups\FF7Rebirth\2026-12-23-before-guided-lighting\UNDO.txt`.
