# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 41 (see `git log`) since 2026-12-04, with session 75's ini (session 74's with the
  characters' 3 rays and 12 open directions, `RrFarKey=223` switching them to build 40's four rays, and its
  `CaptureSequence` and `DumpFolder`). Install record and undo: `..\README.md`.
- **Build 41:** the RR form's characters' open directions apart (`probes.hlsl` PixelLightExtra; session 74: their faces
  blotched while the camera turned, our ambient light's, where RR keeps little history): 12 directions on a rank-1
  lattice (`surface_rays.hlsli`, `kLatticeStep`), each asked whether it is open within the metre and, open, given the
  cascades' far field at its end; 3 traced rays among them bring what they meet within it. The same light (0.9999x),
  skin's noise a third of build 40's (0.182 -> 0.058 at the median, 0.370 -> 0.170 at the 99th), +0.5-0.6 ms in
  capture 8760 (characters and props 17% of the view). `docs/plan.md`, stage 3, after session 74.
- **Next:** build 42, the base pass's skinned sections that cast nothing in the game (faces, eyes, lashes) in our
  scene without kCasters, so every face takes the character path (`docs/plan.md`, "Session 76"); then an F24 orbit at
  The Hold's bar (`..\FF7RebirthMods\tools\orbit_session.py <out> --toggle charview=0x87`): every head white. The
  man's missing floor shadow is not his caster flag (he casts in session 74's check images);
  still open. Then Tier 2's +1.4 ms in the ambient light's timing before Tier 2 ships on, and lamp 36035's false
  shadows in capture 8760.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 76 (2026-12-05, build 41, The Hold's bar): the blotched faces are heads missing from our
  scene (skinned sections the game casts no shadow with, left out but for the depth check), so they take the
  environment's one ray; a head in the scene stays smooth in the same turn. Session 75: build 41 changed nothing on
  them.
