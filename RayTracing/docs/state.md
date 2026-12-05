# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 46 (see `git log`) since 2026-12-05, with session 81's ini (session 80's with its
  `DumpFolder` for session 81; the capture sequence still Tier 2 on, off, on, off). Install record and undo:
  `..\README.md`.
- **Build 46:** the lamps in video memory: their ring (`probes::UploadLamps`) a GPU upload heap where the device has
  one (Resizable BAR), else system memory as before; the log's Device line says which. A crowd of lamps cost its reads
  across PCIe (session 80, 9367 offline: 520 lamps 6.99 ms from system memory, 3.87 from video; 130 the same either
  way; the light the same). `docs/plan.md`, after "Session 80".
- **Build 45:** the gone lamps out of the rays' way: each lamp-grid cell lists its live lamps first and counts them
  (the count's high 16 bits), a ray's hit (`LampsOverPiStochastic`) reads those alone, the probes' marks every one; past
  16,384 entries the cells grow until they fit instead of no grid; the log's lamps line gives the grid. Session 79's
  +1.2 ms after the short walk at the bar, offline: 390 gone beside 9367's 130 lamps 3.25 ms against 3.11 alone (7.07
  before); the light the same (`docs/plan.md`, after "Session 79").
- **Build 44:** the RR form's pixel pass timed in its parts (PixelLightExtra and the floor's update apart; the log's
  pixel time their sum as before), to find session 72's +1.4 ms with Tier 2 (`docs/plan.md`, after "Session 78").
- **Build 43:** the faces cast our shadows behind a test key (`FaceShadows`, off by default): the skinned sections the
  game casts nothing with take kCasters while they are taken every frame (`docs/plan.md`, after "Session 77").
- **Next:** session 81 (build 46): the walk again: the first spot at The Hold's bar a minute, a little left to the
  second (session 72's), still a minute (there is no upstairs: the first spot's `upstairs/` folder was misnamed); the
  log's 5 s windows by `tools/log_timeline.py` (build 45's in `captures/session80/timeline.txt`: the pixel pass rose
  to 8.27 ms over the walk and settled at 4.9 once the lamps out of view left): the pixel pass through the walk near
  4.9, and the Device line says video memory. Then lamp 36035's contact lines in capture 8760 (build 40's entry in
  `docs/plan.md`). Tier 2 itself costs 0.09-0.14 ms (session 79); it ships on once the man's
  missing floor shadow is understood (not his caster flag: he casts in session 74's check images).
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 80 (2026-12-05, build 45): the short walk between the bar's two spots: the gone lamps
  cost nothing now, but the 282 kept out of view (512 kept, the most) took the pixel pass from 4.6 to 8.27 ms until
  they left after their 30 s; then 4.85-5.05 for 7 minutes. Offline that crowd's cost was its reads from system memory (build 46).
