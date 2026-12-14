# Where the project stands

Milestone snapshot: update it when the installed build or the next goal changes. Per-build history is `git log`; the
full accounts of the milestones below (and of builds 43-71) are in `docs/archive/state-history.md`, their numbers in
`docs/plan.md` and `docs/recon.md`.

**Installed in the game:** the combined add-on `FF7RebirthMods.addon64` (`..\Combined\`), built from the code
committed as `a1c49f9` and installed 2026-12-14 01:47 (tag `s139-learn-white`). Its ini is the user's own with `PathTraced=1`, NPC Motion's
`RayReconstruction=-1`, `SunShadowsKey=0`, `RtAoKey=0`, `GpuCrashReport=1`, and the keys sessions 110-112 set
(`[StreamingFix]`, the streaming keys, `SurveyEvery=5`). Every install with its backup, and the builds the user
played: `..\..\Backups\FF7Rebirth\install-log.txt`.

**Development stopped 2026-12-14.** [Nexus 2627](https://www.nexusmods.com/finalfantasy7rebirth/mods/2627) hosts
the unfinished combined build 0.1.0-exp1 (a1c49f9) for developer reference only. Please don’t use it for a playthrough.
See [the project note](../../README.md) for Catalyst’s work and reusable code, and [Combined](../../Combined/README.md)
for the archive’s preset. The 0.1.0 GitHub release remains a draft. The standalone pages are unchanged.

## What it is
- **Lighting and UI:** path tracing (`PathTraced=1`) is the default, with one master toggle (`ToggleKey=F2`) and a
  compact HUD (`ShowState`); `ShowDebugState=1` brings back per-pass rows and quality presets.
- **Direct light** (`DirectLightPT`): ReSTIR DI with pairwise MIS, 8x8 spatial and 2x2 temporal reuse, exact
  evaluation up to 32 lamps (top-4 + a RIS tail above 64), a soft sun disc.
- **Indirect light** (`src/path_indirect.hlsl`): three passes (base, specular, characters), four rays a pixel on the
  environment, a world-space bounce cache (SHaRC), emissive light, a second metallic bounce; glowing props cut into
  lights of their own with learned visibility (`src/glow.hlsl`, `PathGlow`, `GlowLights=1`). The floor is fitted
  from open rays, a slot per facing (`src/floor.hlsli`); a mesh learns colour from the G-buffer when its tile is absent
  or uniformly white and nonmetallic (`src/learned_albedo.hlsli`); every pass is surveyed every 5 frames.
- **Reflections and water:** ray-traced reflections; water on the translucent pass (`WaterGbufPS`, `WaterReflectCS`,
  `WaterPatchPS`).
- **The scene:** built each frame from the game's own meshes (copied, cut and decoded from its mesh pool as it
  streams); the game's lighting takes over for any frame where it does not fit the view.
- **Denoiser:** NPC Motion's Ray Reconstruction. Ours start at its first evaluation (at the title screen) and light
  only while it runs; preset D with the game's DLSS file (310.3.0), F with NVIDIA's 310.9.16, which the zip is to
  carry.
- **Checks:** `..\tools\check_fast.ps1`; `tools/run_tests.sh` (36 tests, `--gbv` for the gate, then
  `tools/test_baseline.py diff`); `probes_test --pt-reference` and `tools/verify_pt_offline.py` (`docs/rr-offline.md`).

## Done since the play notes of 2026-12-08
- **The play notes** (flicker, skin noise, the sword's sparkle, pop-in, frame spikes): fixed.
- **Sessions 110–114**. Reference lighting, glowing props, noise after turns, DLSS presets and
  offscreen lamps are covered in `docs/archive/state-history.md` and `docs/plan.md` (stages 7–8).
- **Streaming** (115–117, 129). The GPU rejects pending selections when culling observes
  different resident mips. See `docs/recon.md`, "Beyond the boat", "When two lists" and
  "Rejecting an obsolete selection on the GPU".
- **Tiny Bronco cabin** (sessions 119–125). Moving walls now block character rays and
  shadow reflections. Broad unshadowed spots light actors through moving sets.
  Partial visibility on moving hits helped the arm. The cheek still looks cool (blue/red
  0.90 vs game 0.67), the tattoo lacks contrast and the forehead is too dark. Refresh
  controls without the three extras. See "Release testing order" in `docs/plan.md`.
- **Moving geometry** (128, 130). Return build scratch on fence completion and group submitted sections
  of a primitive across lists on the same queue. Three flights passed cuts 14–18. Kalm and cut 7
  still miss geometry under loading screens. Changed characters now get first use of the build
  budget. Cut 25 held on one complete flight. See "Which build gets the first slot" in `docs/recon.md`.

- **River reflections** (139). The white bands were sunlit hits on materials with white tiles.
  Learning colour per mesh brought three reflected regions from 279/190/107 nits to 42/19/17
  (game 46/20/18). Misses keep the game's screen-space reflection. See "White cliff reflections"
  in `docs/recon.md`.

## Monitor during wider testing

- **Chapter 12 GPU hang.** No longer blocks release. The corrected
  decoder completed both lighting modes and seven F2 stress runs
  without a GPU fault. The original workload did not recur. Stop
  dedicated retries and reopen as a blocker if the fault returns.
  See "Chapter 12 game-lighting stress test" in `docs/recon.md`.

## Open before a stable release
- **Cabin**. Watch for unshadowed transitions on new routes. Recheck with
  `../tools/cabin_sweep.py FOLDER --replay flashes` for cuts 14–18. Use `--replay streaming`
  for cuts 14–26 and the river. Separate torso flicker in cut 20.
  Torso peak down from 7,468 to 400–1,654 sites. Check section
  IDs on the jacket lining in `../captures/2026-12-13-cabin-skin/local`, frames 42,
  46 and 52. Aerith's wrist is back up to 1,748–1,991 pixels over 100 nits (344 in
  session 121, originally 10,964, game 366). Belt still zero. See `../tools/cabin_motion.py`.
- **The user's play beyond the boat** (2026-12-13: "We're not ready for launch"): what looks wrong comes as a ReShade
  screenshot, M6 (Page Down), its time matched to the log.
- **Light indoors and in shadow** (139). Separate local lights, emissive surfaces and indirect
  fill in Kalm and the ship hall. Recheck the shaded river cliff after turning left (4.3 vs
  6.0 nits in game lighting). Keep the sunlit cliff and reflection checks as controls.
- **Places not yet seen:** the Grasslands (fast travel is closed at the two chapter starts tried), riding, caves and
  night, neon, most cutscenes. Reached from the tests' save, slot 27, through Chapter Selection (`../CLAUDE.md`, "Saves").
- **Stage 8 items 3-6** (`docs/plan.md`): other PCs, the log, what a player reads (README, Nexus page), the zip.
  Each public step waits on the user's OK.

The gate's baseline (36/36, `--gbv`, `076d8b0`, 2026-12-13) predates
validation on `rt`, `draws`, `survey`, `masks`, `decode`, `cut` and
`cut_flat`. Expect “GPU-based validation on” added to those seven.
