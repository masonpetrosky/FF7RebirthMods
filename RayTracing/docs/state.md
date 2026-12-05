# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 40 (6a54e03) since 2026-12-04, with session 74's ini (session 72's but its
  `CaptureSequence` and `DumpFolder`). Install record and undo: `..\README.md`.
- **Build 40:** the RR form's character rays spread over the hemisphere (`surface_rays.hlsli`,
  `RayDirectionStratified`): the same light, a third less noise on skin, 12x fewer pixel frames past twice their median
  (capture 8760, `probes_test --character-flares`); `rr_white=1` in a `CaptureSequence` step brings back the white noise.
  And the depth check's image traces what casts alone too (`tools/check_image.py`'s fourth panel). Build 39's lamp
  shadows as before: Tier 1 (`LocalShadows=1`) on, Tier 2 (`LocalShadowsUnshadowed=0`) off. Session 73's findings:
  `docs/plan.md`, stage 3, after session 72.
- **Next:** session 74 at The Hold's bar (`docs/plan.md`, the end of session 73's entry): the `\` sequence (spread rays,
  white noise, spread rays again, Tier 1, the game's shadow maps) with the bellhop's face close and the man with the
  bottle in view; the check images in `captures\session74` show whether the man casts in game. Then Tier 2's +1.4 ms in
  the ambient light's timing before Tier 2 ships on, and lamp 36035's false shadows in capture 8760.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 72 (2026-12-04, build 39, The Hold's bar): lamp shadows calm and no fixture darkened, but
  dots on a bellhop's face (ambient light) and one character's floor shadow missing with Tier 1. Session 73 was
  RenderDoc (capture 8760) and offline.
