# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 45 (see `git log`) since 2026-12-05, with session 80's ini (session 79's with its
  `DumpFolder` for session 80; the capture sequence still Tier 2 on, off, on, off). Install record and undo:
  `..\README.md`.
- **Build 45:** the gone lamps out of the rays' way: each lamp-grid cell lists its live lamps first and counts them
  (the count's high 16 bits), a ray's hit (`LampsOverPiStochastic`) reads those alone, the probes' marks every one; past
  16,384 entries the cells grow until they fit instead of no grid; the log's lamps line gives the grid. Session 79's
  +1.2 ms after the walk down to the bar, offline: 390 gone beside 9367's 130 lamps 3.25 ms against 3.11 alone (7.07
  before); the light the same (`docs/plan.md`, after "Session 79").
- **Build 44:** the RR form's pixel pass timed in its parts (PixelLightExtra and the floor's update apart; the log's
  pixel time their sum as before), to find session 72's +1.4 ms with Tier 2 (`docs/plan.md`, after "Session 78").
- **Build 43:** the faces cast our shadows behind a test key (`FaceShadows`, off by default): the skinned sections the
  game casts nothing with take kCasters while they are taken every frame (`docs/plan.md`, after "Session 77").
- **Build 42:** every face in the scene: the base pass's skinned sections that cast nothing in the game (faces, eyes,
  lashes) taken every frame without kCasters, so every face takes the RR form's character path and shows in our
  reflections; the shadows as before (`docs/plan.md`, after "Session 76").
- **Next:** session 80 (build 45): upstairs at The Hold's bar, walk down to the bar's floor and stand still a minute;
  the log's 5 s windows (`tools/step_costs.py`, or the pixel pass line by line): the pixel pass in the first half minute
  as after it (build 44: 5.95 -> 4.69 ms), and the lamps line's grid (entries, coarsened, none). Then lamp 36035's
  contact lines in capture 8760 (build 40's entry in `docs/plan.md`). Tier 2 itself costs 0.09-0.14 ms (session 79);
  it ships on once the man's missing floor shadow is understood (not his caster flag: he casts in session 74's check
  images).
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 79 (2026-12-05, build 44): Tier 2 on, off, on, off at two spots at The Hold's bar
  (`tools/step_costs.py`): local shadows +0.08-0.14 ms with it, the pixel pass alike (4.88-4.98 upstairs, 4.68-4.75 on
  the floor) but in the first step on the floor, 5.95 falling to 4.69 ms over its first half minute: the walk down,
  whose 180 gone lamps every ray's hit looped over (build 45).
