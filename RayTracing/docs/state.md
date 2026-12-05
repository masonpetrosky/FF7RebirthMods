# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 51 (see `git log`) since 2026-12-05, with session 83's ini (session 82's with its
  `DumpFolder` for session 83; its capture sequence four steps of 1500 presents, the characters' contact on, the
  environment's alone, on, the environment's alone: `tools/step_costs.py`). Install record and undo: `..\README.md`.
- **Build 51:** a prop placed once: the scene's gather leaves out an instance the same as one before it (the game
  draws a prop in its base pass and again in each shadow pass that sees it, and each draw placed it again: the bar's
  8760 with its shadow passes' draws 165 copies of 963). Offline there the pixel pass 5.30 ms against 5.64, the
  characters' contact +0.50 ms against +0.70; the log counts the copies a scene. Session 82's "2.2 ms" for the
  characters' contact was build 49 whole against session 81; its own steps give the contact about 1.15 ms and the 24
  open tests about 1 ms. `docs/plan.md`, "Build 49's cost in game" and "Build 51".
- **Build 50:** a group out of view stays in our scene: one with a generation in use whose global slot shows another
  group is kept unseen (session 82: the doors' outdoor groups were dropped 2 s after the camera looked away and built
  again when it turned back, our scene unfit meanwhile and the light switching to the game's and back in one frame
  each); it goes when memory runs short (the longest unseen first) or after 18,000 frames unseen. The log names each
  time the scene stops or starts fitting the view. Offline (`keep_test`, the bar's 8760): kept 300 frames out of view
  and in use from the first frame back; with build 49's rule dropped at 122 frames, 12 frames to come back.
  `docs/plan.md`, "Build 50".
- **Build 49:** contact shading on the characters too (`RrFormContact` a mask, default 3: 1 the environment's pixels,
  2 the characters'; the capturer's `contact` toggle 0-3): an arm by the body, a seated person's lap, a chin over the
  neck shaded. The characters' open directions estimated apart from their closed ones (`RrCharacterOpenTests`, 0: 24
  tests), a body's hit ending with the cascades' light, the floor fitted without the characters. Offline on 8760: their
  light 0.894x, skin's noise as build 48's; +0.94 ms there (17% of the view people), +0.53 ms on Kalm.
  `docs/plan.md`, "Build 49".
- **Build 48:** contact shading: the RR form's environment pixels trace their first hop against the characters and
  props too (`RrFormContact`, default 1; the capturer's `contact` toggle), so feet, chairs and stools shade the floor
  they stand on (session 81's end). Offline on 8760: dark under Cloud's boots, the stools and the pot, the characters
  as before, +0.03 ms. `docs/plan.md`, "Build 48".
- **Build 47:** the lamps fade in and out (session 81's pops while running round the bar): a lamp's light comes and
  goes over 1 s (`fade_seconds`, a smoothstep), out of view a lamp is kept 300 s (was 30), past the cap a kept lamp
  yields only to one 10 m nearer (`keep_margin`), `kMaxGiven` 1024. Offline, a run past 1,200 lamps changes no lamp's
  light more than 3.75% of its colour an update. `docs/plan.md`, "Build 47".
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
- **Next:** session 83 (build 50): running round The Hold's bar, in and out of its doors and turning back to them: no
  instant shift, the scene fitting on 99% of frames or more (the window lines), the flip lines saying what fails if
  anything does, the depth check's nearer share as before, the capture's memory under its budgets. Build 51 at the
  bar's rail: the capture sequence's four long steps (contact 3, 1, 3, 1; `tools/step_costs.py`) for the contact's
  cost (session 82 about 1.15 ms), the log's copies left out a scene. Tier 2 itself costs 0.09-0.14 ms (session 79); it ships on once the man's
  missing floor shadow is understood (not his caster flag: he casts in session 74's check images).
- **The bar's offline scene (8760)** cuts its masked plants since 2026-12-05 (`KalmScene::CaptureMasks`); its numbers
  before that ran with them solid. Its lamp shadows disagree with the game's only as a shadow map's limits (lamp
  36035's rim, the palm's leaflets): `docs/plan.md`, "The bar's lamp shadows against the game's".
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 82 (2026-12-05, build 49): contact shading at the bar's rail (the floor darker under
  Cloud's soles, along the sofas' bases, under the stools; the characters' own not readable from the frames; to the
  user Cloud's feet and the chair in front of him looked grounded); running round the bar the lamps fade as they should, but going in and out of the doors "a big
  instant shift": the scene unfit while dropped outdoor groups were built again (build 50).
