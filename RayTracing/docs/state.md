# Where the project stands

Read this first; update at the end of every session, install, or build. Older builds (43–62) and sessions (82–100) are archived in `docs/archive/state-history.md`; Stages 0–6 of the plan are in `docs/archive/plan-stages-0-6.md`.

**Installed in the game:** Combined add-on `FF7RebirthMods.addon64` (`..\Combined\`) with Ray Tracing build 65 (`679af09+`) + NPC Motion / Vegetation & Hair Fix (`b16491b`). Settings in `FF7RebirthMods.ini` `[FF7RebirthRayTracing]` (`LampsMemory=0`, `DumpFolder=captures\session104`). Backup: `..\..\Backups\FF7Rebirth\2026-12-07-before-raytracing-build65\`.

**Release target:** Combined add-on Nexus launch waits for ray tracing + path tracing ready (`..\docs\one-addon.md` step 5); Combined 0.1.0 GitHub release (`Load=0` for Ray Tracing) remains a draft.

## Recent Builds
- **Build 68 (2026-12-07, wired, ready for in-game test):** Stage 7 item 3 — fused `direct_light` module (`src/direct_light.hlsl`, `direct_light.hpp/.cpp`) wired into the add-on behind `PathTraced` / `PathTracedKey` / `path_traced=0|1`. Single-pass `DirectLightPT` (ReSTIR DI Form B with per-2x2-block permutation, `Velocity` + `PrevView` motion reprojection, `PrevSurface` validation, `KeptList::remap()`, soft lamp + soft sun disc rays -> additive `OutTextureColor` UAV at `AtComposite`; 0 B `alloca`, 0 `f64`). Offline on 9367: 256-frame tiles 0.9901 / 0.9998 / 1.0045 (view 0.9985), 32-frame noise 0.0805 / 0.4529, corr -0.075 / -0.074 / 0.097; timing 0.380 ms on 132 lamps and 0.860 ms on 528-lamp crowd (-11% vs 2-pass Build 67). Full GBV suite clean (31/31), Combined `FF7RebirthMods.addon64` built. Not installed in game yet.
- **Build 67 (2026-12-07, offline, `45337c5`):** Stage 7 item 2 — ReSTIR DI for local lamps (`DiInitial`, `DiShade` in `src/local_shadow.hlsl`; shared grid in `src/lamp_grid.hlsli`; `local_shadow_test --direct` on 9367's 132 lamps). Form B (RIS 8 + 2x2 permuted temporal reuse, M cap 20, GBH, no spatial or visibility reuse) wins: 256-frame tiles 0.9941 / 0.9999 / 1.0082 at 10/50/90% (view 1.0021), 32-frame noise 0.0825 / 0.4592 at 50/90% (cuts form A's 1.0729 at 90% >2x; spatial raised noise, visibility reuse biased 10% tiles to 0.7738), corr -0.076 / -0.076 / 0.089 (all <= 0.1), 0.424 ms at 1920x1080 on 132 lamps and 0.972 ms on 528-lamp 2x-radius crowd; shuffled via `LampRemap` matches (view 1.0000). GBV clean (29/29). Not wired into add-on yet.
- **Build 66 (2026-12-07, offline, `8d292c5`):** Stage 7 item 1 — game's direct light shaders transcribed in `src/direct_light.hlsli` + `tools/direct_light.py`. Within 0.1% at median pixel on 9367 & bar (8760), Kalm sun 0.04%, HLSL vs numpy 0.009%, shadowed lamps through our rays 0.9995 at median tile. Not wired into add-on yet.
- **Build 65 (session 104, `ef4f285`):** Lamps copied into default-heap video memory where device lacks GPU upload heap (`LampsMemory=0|1|2`, `CopiedLamps` in `src/probes.cpp`). Same frame time (22.58 vs 22.52 ms at bar) and identical light. Satisfies Stage 8 prerequisite.
- **Build 64 + NPC Motion `b16491b` (sessions 101–103):** Hair sparkles fixed by passing Vegetation & Hair Fix pre-fringe colour to RR as pre-transparency colour (lonely specks 0.33–0.77 vs 0.87–1.57/frame).
- **Build 63b + NPC Motion `99e5787` (session 100):** Pause-menu settling fixed via second RR feature across camera cuts + dropping menu stage at cut (`FF7NM_CameraCuts`, `FF7NM_InCameraCut`).

## Current Baseline (The Hold's Bar, Session 87–88)
- Total frame: ~22.4 ms (44.5 fps), GPU busy 20.0 ms (ours ~9.2 ms: environment pixel pass 2.2, reflections 2.0, characters 1.6, local shadows 0.94, char/prop geometry 0.62; game ~10.8 ms; SkipGamePasses=1 saves ~0.34 ms GPU).
- Tier 2 local shadows on by default (session 85); bounce cache on by default (`BounceCache=1`, build 53); characters-only pass (`PropsAsEnvironment`, build 54); glossy reflections by held own motion (`RrGlossyForm=0`, build 59).

## Next
- **Stage 7 item 3:** Wire Build 66 (`direct_light.hlsli`) and Build 67 (ReSTIR DI with camera motion: motion vectors + last frame's depth) into the add-on behind the `PathTraced` test key (`docs/plan.md`, Stage 7).
- **After Stage 7:** Stage 8 — unified Nexus launch of ray tracing and path tracing in `FF7RebirthMods`.
