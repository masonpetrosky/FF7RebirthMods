# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

- **Installed in the game:** build 52 (see `git log`) since 2026-12-05, with session 85's ini (session 84's with its
  `DumpFolder` for session 85; its capture sequence 16 frames each of the lamps' shadows four ways: Tier 1 (ours for
  the lamps the game shadows), the game's shadow maps, Tier 1 again, Tier 1 + 2). Install record and undo:
  `..\README.md`.
- **Build 52:** the scene's gather finds the copies with a hash table in group memory (build 51 compared each
  instance with every one before it: session 83's scenes at the light draws 0.356 ms a present against 0.218).
  Offline at the bar the scene's time 0.24 ms against 0.23 without the check and 0.36 with build 51's; the copies and
  the light as build 51's. `docs/plan.md`, "Build 52".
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
- **Next:** the man's missing floor shadow at The Hold (session 72: with Tier 1 the man holding a bottle has none
  where the game's shadow maps draw a long soft one; not his caster flag, he casts in session 74's check images),
  offline in capture 8760, which holds him (`docs/plan.md`, "A missing shadow"). Offline he casts (session 73), and
  in game he is in our casters (session 74), so session 85 looks again with the man and his floor shadow in view:
  the capture sequence's Tier 1, the game's shadow maps, Tier 1 again, Tier 1 + 2. Tier 2 (0.09-0.14 ms, session 79)
  ships on once it is understood.
- **The bar's offline scene (8760)** cuts its masked plants since 2026-12-05 (`KalmScene::CaptureMasks`); its numbers
  before that ran with them solid. Its lamp shadows disagree with the game's only as a shadow map's limits (lamp
  36035's rim, the palm's leaflets): `docs/plan.md`, "The bar's lamp shadows against the game's".
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 84 (2026-12-05, build 52): at the bar's rail the scenes at the light draws 0.226 ms a
  present (build 51 0.356), the copies left out about 114 a scene, the characters' contact 0.91 ms in a view with
  more of them than session 83's. Session 83 (build 51): the doors' big shifts gone ("The big shifts appear to be
  fixed"); at the bar's rail the characters' contact 0.71 ms (session 82 about 1.15), the characters' and detail
  pixels' own pass 1.94 ms with it (session 82 3.62), our GPU time 12.5 ms a present (13.9), the presents a second
  the same as session 82's there (38-39); the scenes' time up 0.14 ms (build 52). Session 82: contact shading looked
  grounded to the user (Cloud's feet, the chair in front of him). `docs/plan.md`, "Session 83".
