# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 43 (see `git log`) since 2026-12-05, with session 78's ini (session 77's with
  `FaceShadows=0`, `FaceShadowsKey=225`, its `DumpFolder` for session 78 and the capture sequence `faces_game`,
  `faces_cast`, `faces_game_again`; `RrFarKey=223` as before). Install record and undo: `..\README.md`.
- **Build 43:** the faces cast our shadows behind a test key (`FaceShadows`, off by default): the skinned sections the
  game casts nothing with take kCasters while they are taken every frame (`docs/plan.md`, after "Session 77").
- **Build 42:** every face in the scene: the base pass's skinned sections that cast nothing in the game (faces, eyes,
  lashes) taken every frame without kCasters, so every face takes the RR form's character path and shows in our
  reflections; the shadows as before (`docs/plan.md`, after "Session 76").
- **Build 41:** the RR form's characters' open directions apart (`probes.hlsl` PixelLightExtra; session 74: their faces
  blotched while the camera turned, our ambient light's, where RR keeps little history): 12 directions on a rank-1
  lattice (`surface_rays.hlsli`, `kLatticeStep`), each asked whether it is open within the metre and, open, given the
  cascades' far field at its end; 3 traced rays among them bring what they meet within it. The same light (0.9999x),
  skin's noise a third of build 40's (0.182 -> 0.058 at the median, 0.370 -> 0.170 at the 99th), +0.5-0.6 ms in
  capture 8760 (characters and props 17% of the view). `docs/plan.md`, stage 3, after session 74.
- **Next:** session 78: build 43's faces A/B with the capture key in sunlight and at The Hold's bar (`docs/plan.md`,
  build 43's Next); an RrFarKey orbit at The Hold's bar (`--toggle rays40=0xDF`) on those faces: whether build 41's +0.5
  ms shows on faces that now take its path. The man's missing floor shadow is not his caster flag (he casts in session
  74's check images); still open. Then Tier 2's +1.4 ms in the ambient light's timing before Tier 2 ships on, and lamp
  36035's false shadows in capture 8760.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 77 (2026-12-05, build 42, The Hold's bar): every head is on the character path (F24) and
  the brown-haired bartender's face is smooth in the turn (its flicker about half of session 76's in the turn's first
  frames, the large patches gone); the characters' GPU time unchanged. Session 76 found the cause: those heads were
  missing from our scene.
