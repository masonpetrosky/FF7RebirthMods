# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 37e (803e6cb) since 2026-11-30. Install record and undo: `..\README.md`.
- **Built, not installed:** build 38 (0a7e9f1, 2026-12-01): ray-traced lamp shadows. Tier 1 (`LocalShadows=1`)
  replaces the game's shadow maps on the lamps it shadows; Tier 2 (`LocalShadowsUnshadowed=0`) shadows the lamps it
  never shadows. No key; `CaptureSequence` switches it (steps `local`, `local_unsh`, `local_soft`).
- **Next:** build 38's checks, `docs/plan.md`, end of stage 3, "Local-light shadows (build 38 ...)": Tier 1 on every
  shadowed lamp, Tier 2 against the path-traced reference, Tier 2's cost at 4K, the suite at 37e vs 38; then
  install it for session 72 at The Hold.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 71 (2026-11-30, build 37d): no outlines, speckles or fireflies left on screen.
