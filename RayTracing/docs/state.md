# Where the project stands

Milestone snapshot: update it when the installed build or the next goal changes. Per-build history is `git log`; the
full accounts of the milestones below (and of builds 43-71) are in `docs/archive/state-history.md`, their numbers in
`docs/plan.md` and `docs/recon.md`.

**Installed in the game:** the combined add-on `FF7RebirthMods.addon64` (`..\Combined\`), built from the code
committed as `ac3791c` and installed 2026-12-13 13:38 (tag `s118-split-decode`). Its ini is the user's own with `PathTraced=1`, NPC Motion's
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
- **Stage 7 item 5** (session 110), the path-traced mode against the reference: the environment's diffuse light
  within 1.3% of the reference at the median tile on four scenes; through Ray Reconstruction the whole view 0.99
  (the bar), 0.88 (the deck) and 0.95 (Kalm) of the game's own. What it left: `docs/plan.md`, stage 7 item 5.
- **Stage 7 item 6** (sessions 110-112), light from what glows: in the ship's hall +0.54 ms of our GPU work.
- **Our noise after a turn** (session 112): the caches' cold start, the floor's slots, albedo from the G-buffer
  (`docs/plan.md`, "Our noise after a turn, closed").
- **Stage 8 items 1-2** (session 113): Ray Reconstruction on wherever Ray Tracing loads; the shipped ini a player's;
  the DLSS file and preset above.
- **Stage 7 item 7** (session 114): out of view our scene is whole but for the lamps the game has not drawn, which
  the floor makes up (99% of the tiles within 4% through Ray Reconstruction); the bounce cache's light point fixed
  (`pt_lamps`).
- **Places beyond the boat** (session 115): Chapter 12's first cutscene hung the GPU in our base pass decode; an
  entry sized past one meshlet now writes nothing and counts apart (`decode_test` case 6). On the canyon river our
  scene fit every frame, no frame spikes, our GPU work 7.1 ms a present (`docs/recon.md`, "Beyond the boat").
- **Delayed lists** (session 116): Kalm's inn and the Chapter 12 opening through river travel each ran once without
  a GPU fault. Neither run saw a delayed record or an oversized entry (`docs/recon.md`, "When two lists"). Repeat
  with `../tools/check_place.py` on the saved starts.
- **Mesh selection during streaming** (session 117). Each decode has its own grid. A pending decode whose
  resident mips changed is recut before it reads the game's vertices. Kalm's delayed return now goes straight to
  the current meshes. The default Chapter 12 opening reached the river on both builds tried in path tracing.
  See `docs/recon.md`, "Isolating the Chapter 12 decode", for the full-batch replay check and the controls.

## Open before the launch
- **The user's play beyond the boat** (2026-12-13: "We're not ready for launch"): what looks wrong comes as a ReShade
  screenshot, M6 (Page Down), its time matched to the log.
- **Chapter 12 GPU fault** in `DecodeFromGame` with the game's lighting (F2), unresolved. The installed
  build separates index, position and UV reads for GPU reports. The split passed Kalm offline and the
  Chapter 12 path-traced flight. Use `stopped_decodes` in `../tools/check_place.py` on any new report.
  See `docs/recon.md`, "Separating the geometry reads", for the tests and controls.
- **Tiny Bronco cabin** (Chapter 12 opening). Barret's face was seven times as bright as in the game,
  even where the visible geometry and caster depth agreed. With hybrid indirect fixed, our reflections
  brought the washout back twice. Next separate the cabin's reflection hits from sky and far-field light.
  See cut 24 of `ch12_bronco_start.sav` in
  `../captures/2026-12-13-split-decode/`.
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
