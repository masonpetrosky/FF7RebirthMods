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
- **Next:** session 73, RenderDoc captures at The Hold's bar (`..\FF7RebirthMods\tools\launch_rdc.ps1`, F12): the
  bellhop's face close, and the man holding a bottle with his floor shadow. Session 72 (`docs/plan.md`, after build
  39's checks) found dots on the bellhop's face from the characters' ambient light (the user's read) and, with Tier 1,
  the man's floor shadow missing; find both offline, then Tier 2's +1.4 ms in the ambient light's timing before Tier 2
  ships on. The installed ini is session 72's (its `CaptureSequence` still there).
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 72 (2026-12-04, build 39, The Hold's bar): lamp shadows calm and no fixture darkened, but
  dots on a bellhop's face (ambient light) and one character's floor shadow missing with Tier 1.
