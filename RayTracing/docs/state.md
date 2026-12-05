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
- **Next:** Tier 2's unexplained +1.4 ms in the ambient light's pixel pass (session 72: 4.2 -> 5.6 ms with Tier 2 on),
  before Tier 2 ships on; then lamp 36035's contact lines in capture 8760 (build 40's entry in `docs/plan.md`). The
  man's missing floor shadow is not his caster flag (he casts in session 74's check images); still open.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 78 (2026-12-05, build 43): the faces casting (`FaceShadows`) changes nothing that shows at
  the bar, in sunlight or on Cloud's face close (the difference no larger than the A/A pair; our rays' 2-3 cm biases
  lose a face's shadow on itself), so it stays off; at the bar build 41's open directions against build 40's four rays:
  the faces as smooth in the turn, a third quieter still, +0.25 ms; build 41 stays.
