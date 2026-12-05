# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 39 (23dacc2) since 2026-12-04, with session 72's ini. Install record and undo:
  `..\README.md`.
- **Build 39:** ray-traced lamp shadows. Tier 1 (`LocalShadows=1`, on) replaces the game's shadow maps on the lamps it
  shadows; Tier 2 (`LocalShadowsUnshadowed=0`, off) shadows the lamps it never shadows, the nearest each frame (at
  most 32 and 8 screens of their boxes). No key; `CaptureSequence` switches them. Build 38's checks and build 39's:
  `docs/plan.md`, end of stage 3, "Build 38's checks, and build 39".
- **Next:** session 72 at The Hold, inside and on the lamp-lit deck by it (capture 9367's view). Session 72's ini runs
  `rt_all_lamps`, `rt_all_lamps_again` (the A/A floor), `rt_shadowed_lamps`, `game_shadow_maps`, then about 10 s
  each of `cost_all_lamps` and `cost_shadowed_lamps` (`LogSeconds=5`: the log's "local shadows" GPU time in each) on
  `\` into `captures\session72`, a second press overwriting the first (move each spot's files aside). Judge: flicker
  on steady pixels at most the A/A floor; no lamp fixture shadowing its own light; Tier 2's GPU time; the user's eye,
  each part labelled. Then decide whether Tier 2 ships on.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 71 (2026-11-30, build 37d): no outlines, speckles or fireflies left on screen.
