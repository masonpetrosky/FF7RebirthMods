# Where the project stands

Milestone snapshot: update it when the installed build or the next goal changes. Per-build history is `git log`; the
full accounts of the milestones below (and of builds 43-71) are in `docs/archive/state-history.md`, their numbers in
`docs/plan.md` and `docs/recon.md`.

**Installed in the game:** the combined add-on `FF7RebirthMods.addon64` (`..\Combined\`), built from the code
committed as `84f06ed` and installed 2026-12-13 20:12 (tag `s129-uv`). Its ini is the user's own with `PathTraced=1`, NPC Motion's
`RayReconstruction=-1`, `SunShadowsKey=0`, `RtAoKey=0`, `GpuCrashReport=1`, and the keys sessions 110-112 set
(`[StreamingFix]`, the streaming keys, `SurveyEvery=5`). Every install with its backup, and the builds the user
played: `..\..\Backups\FF7Rebirth\install-log.txt`.

**Release target:** the combined add-on's Nexus launch waits for ray tracing and path tracing to be ready
(`..\docs\one-addon.md` step 5); its 0.1.0 GitHub release (Ray Tracing `Load=0`) stays a draft.

## What it is
- **Lighting and UI:** path tracing (`PathTraced=1`) is the default, with one master toggle (`ToggleKey=F2`) and a
  compact HUD (`ShowState`); `ShowDebugState=1` brings back per-pass rows and quality presets.
- **Direct light** (`DirectLightPT`): ReSTIR DI with pairwise MIS, 8x8 spatial and 2x2 temporal reuse, exact
  evaluation up to 32 lamps (top-4 + a RIS tail above 64), a soft sun disc.
- **Indirect light** (`src/path_indirect.hlsl`): three passes (base, specular, characters), four rays a pixel on the
  environment, a world-space bounce cache (SHaRC), emissive light, a second metallic bounce; glowing props cut into
  lights of their own with learned visibility (`src/glow.hlsl`, `PathGlow`, `GlowLights=1`). The floor is fitted
  from open rays, a slot per facing (`src/floor.hlsli`); a mesh takes its colour from the G-buffer until its
  material's tile lands (`src/learned_albedo.hlsli`); every pass is surveyed every 5 frames.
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
- **Places beyond the boat** (session 115): Chapter 12's first cutscene hung the GPU in our base pass decode; an
  entry sized past one meshlet now writes nothing and counts apart (`decode_test` case 6). On the canyon river our
  scene fit every frame, no frame spikes, our GPU work 7.1 ms a present (`docs/recon.md`, "Beyond the boat").
- **Delayed lists** (116). See "When two lists" in `docs/recon.md` for the Kalm and Chapter 12 checks.
- **Mesh selection during streaming** (117, 129). Each decode has its own grid. When the GPU
  observes a change in resident mips it can reject a pending selection before the CPU sees the
  change. Kalm goes directly to the current meshes on immediate and delayed returns. See
  "Rejecting an obsolete selection on the GPU" in `docs/recon.md` for the scope and tests.
- **Tiny Bronco cabin** (sessions 119–125). Moving walls now block character rays and
  shadow reflections. Broad unshadowed spots light actors through moving sets.
  Partial visibility on moving hits helped the arm. The cheek still looks cool (blue/red
  0.90 vs game 0.67), the tattoo lacks contrast and the forehead is too dark. Refresh
  controls without the three extras. See "Release testing order" in `docs/plan.md`.
- **Moving geometry** (128). Return build scratch on fence completion and group submitted sections
  of a primitive across lists on the same queue. Three flights passed cuts 14–18. Kalm and cut 7
  still miss geometry under loading screens. See "Which geometry" in `docs/recon.md`.

## Open before the launch
- **Cabin**. Watch for unshadowed transitions on new routes. Recheck with
  `../tools/cabin_sweep.py FOLDER --replay flashes` for cuts 14–18. A first-frame flash on
  Aerith at cut 25 needs the longer `--replay streaming` test. 81 sections waited for builds.
  Reproduce that delay offline at the character draw. Separate torso flicker in cut 20.
  Torso peak down from 7,468 to 400–1,654 sites. Check section
  IDs on the jacket lining in `../captures/2026-12-13-cabin-skin/local`, frames 42,
  46 and 52. Aerith's wrist is back up to 1,748–1,991 pixels over 100 nits (344 in
  session 121, originally 10,964, game 366). Belt still zero. See `../tools/cabin_motion.py`.
- **The user's play beyond the boat** (2026-12-13: "We're not ready for launch"): what looks wrong comes as a ReShade
  screenshot, M6 (Page Down), its time matched to the log.
- **Chapter 12 GPU hang, release blocker.** On d5f1a7e PT reached the river. F2 failed
  on a UV dispatch again (18,578 entries, group `356869a438b3cbf8`). On 469f15a PT failed
  in this same group. F2 still runs geometry capture. No unchanged flight retries. See
  "Flight after the residency check" and "Inactive triangles and the UV stream" in
  `docs/recon.md`. A real UV read on an inactive triangle was fixed offline. Its connection
  to this hang is unproved. The flight results above predate this second change.
- **Cliffs above the river** lose much of their shadow contrast in two views. Switching reflections alone
  explains little in the view after the flight. Measure incoming light in the deep gaps before adjusting
  the sun or sky.
- **The river's waterline** (`../build/test_saves/ch12_bronco_river.sav`): our reflections show a band near white
  along each cliff's foot (99 nits against the game's 20): rays from the water there meet nothing of ours and take
  the sky; the open water is twice the game's.
- **Places not yet seen:** the Grasslands (fast travel is closed at the two chapter starts tried), riding, caves and
  night, neon, most cutscenes. Reached from the tests' save, slot 27, through Chapter Selection (`../CLAUDE.md`, "Saves").
- **Stage 8 items 3-6** (`docs/plan.md`): other PCs, the log, what a player reads (README, Nexus page), the zip.
  Each public step waits on the user's OK.

The gate's baseline (36/36 under GPU-based validation) was saved from `076d8b0` on 2026-12-13.
