# Where the project stands

Read this first; update it at the end of every session, install or build. `docs/plan.md` (~470 KB) and
`docs/recon.md` (~200 KB) are too large to read whole: search them (`grep -n '^\*\*Stage' docs/plan.md`, an entry's
name, a build or session number) and read only the part you need.

**Installed in the game:** since 2026-12-07 the combined add-on `FF7RebirthMods.addon64` (`..\docs\one-addon.md`
step 4, `..\Combined\`; in place of the five standalone add-ons since 2026-12-06) with build 65's code: this project
is its Ray Tracing part, the lamps copied into video memory where the device has no GPU upload heap. Its log's stamp
reads 679af09+ (built from the tree just before build 65's commit, the same code). Its settings are in
`FF7RebirthMods.ini`'s `[FF7RebirthRayTracing]` section: session 103's ini plus `LampsMemory=0` (the device decides:
the GPU upload heap on this PC), its `DumpFolder` `captures\session104`. Each line in its log reads "[FF7 Rebirth
Mods] FF7 Rebirth Ray Tracing: ...". NPC Motion and the Vegetation and Hair Fix are its parts too, b16491b's code. One
build back (build 64's combined add-on, 4b96a30, and its ini) is in
`..\..\Backups\FF7Rebirth\2026-12-07-before-raytracing-build65\`; the five standalone add-ons as 3c installed them
are in `..\..\Backups\FF7Rebirth\2026-12-06-before-one-addon-combined\`. Install record and undo:
`..\..\README.md` (Projects\README.md, the Combined and RayTracing rows).

**In FF7RebirthMods since 2026-12-06:** the former private repository FF7RebirthRayTracing joined it with its history
(step 1 of `..\docs\one-addon.md`; `/Brepro` builds from both folders the same but for the commit stamp and MSVC's
path-hashed names, the suite under GBV passed). Every commit ID changed: the docs name the former ones (builds up to
64), and `docs/commit-map.txt` gives each one's ID here.

**The release this works towards (the user, 2026-12-06):** the combined add-on's Nexus launch waits for this project,
ray tracing and path tracing ready; then one Nexus page named for ray tracing and path tracing, the other parts'
fixes in its description (`..\docs\one-addon.md` step 5). Until then nothing is public: the combined add-on's 0.1.0
GitHub release, with this part off (`Load=0`), is a draft.

- **Build 71 (2026-12-07, session 108, `f6a5f2e`):** Free PT AO skip (`AoPS` skipped when `PathTraced=1`, cutting AO pass `0.49 -> 0.14 ms`) + unified `Low / Medium / High / Ultra` quality presets (`F1`) with `PathTraced=1` default (later simplified in `9832187` to release High + `ShowDebugState=1` for preset cycling). Live 4K DLSS Q on Shinra-8 Sundeck: Low `2.15 ms` (99.0 fps), Medium `2.34 ms` (96.2 fps), High `2.77 ms` (93.0 fps), Ultra `3.44 ms` (87.0 fps). 31/31 GBV PASS (`276 s`).
- **Build 70 (2026-12-07, session 108, `e4c1e57`):** 3-pass ray-traced water reflections for `TranslucentBasePass` (`WaterGbufPS`, `WaterReflectCS`, `WaterPatchPS`; `src/water_patch.*`, `src/water/water_reflect.hlsl`, `src/water.*`). Live on Shinra-8 Sundeck: `382/382` passes, `0` skipped, ~460K water pixels/frame, ~92 fps PT.
- **Build 69g (2026-12-07, session 108, `8bd0ce0`):** Unbiased 2-sample / 16-candidate RIS on glossy surfaces (`roughness < 0.45`) in dense lamp cells (`count > 16`) in `DirectLightPT`, cutting PT bar-counter slow boiling 3× over 96 frames (`p90 0.06032 -> 0.01985`).
- **Build 69f (2026-12-07, session 108, `8e2dba9`):** Deterministic lobe routing in `PathIndirect` (replacing Bernoulli splitting) + tuned 2×2 permutation (`1/7` self / `6/7` neighbor) in `DirectLightPT` (`corr next = 0.005`, unbiased `view = 1.0016`).
- **Build 69e (2026-12-07, session 108, `ec7933f`):** Excluded `REFLECT_RR` / `REFLECT_RR_CHAR` from `BOUNCE_CACHE` (stairs-floor 96f `slow_ptp` p90 dropped 3.9×), matched `PathIndirect` specular `emissive_cap` to `ReflectEmissiveCap`, and tagged `kGameHair` as `kind == 2`.
- **Build 69d (2026-12-07, session 108, `b49e532`):** Skipped GGX tracing on `kGameHair` in `ReflectRr` (Hybrid RT hair sparkles `247 -> 0` over 32 frames).
- **Build 69c (2026-12-07, session 107, `447cd20`):** Disocclusion 2-sample RIS fallback and relaxed `by_motion` `PrevSurfaceAgrees` in `DirectLightPT`; 31/31 GBV PASS.
- **Build 69b (2026-12-07, session 107, `5cb521e`):** Fixed motion-only artifacts in `PathIndirect` (`emissive_cap = 0.0` on diffuse rays, `char_reach = 100.0` on `kind == 2`, rough dielectric diffuse reuse).
- **Build 69 (2026-12-07, session 106, `e6c7a0e`):** Stage 7 item 4 — unified BRDF-sampled indirect `PathIndirect` replacing `PixelLight`/`ReflectRr*` when `PathTraced=1`. At The Hold's bar (227 lamps, 4K HDR10, DLSS RR): total frame `19.00–19.15 ms` (52.6 fps) vs `22.05 ms` (45.4 fps) hybrid (-3.05 ms), our GPU `5.86 ms` vs `9.22 ms`.
- **Build 68 / 68b (2026-12-07, session 105, `025850d`, `62538f7`):** Stage 7 item 3 — fused `DirectLightPT` (ReSTIR DI Form B + soft sun disc) wired behind `PathTraced` / `PathTracedKey=231`; 68b reads G-buffer SRVs from `Composite`'s descriptor table (`727/727` passes, `0` skipped).
- **Build 67 (2026-12-07, offline):** stage 7's second piece, the lamps by ReSTIR DI: `DiInitial` and `DiShade` in
  `src/direct/local_shadow.hlsl` (shared grid lookup in `src/lamps/lamp_grid.hlsli`), run by `local_shadow_test --direct` on 9367's
  132 lamps. Form B (RIS 8 + temporal reuse with 2x2 permutation, M cap 20, generalized balance heuristic, no spatial
  or visibility reuse) wins: 256-frame tiles 0.9941 / 0.9999 / 1.0082 at 10/50/90% (view 1.0021), 32-frame noise
  0.0825 / 0.4592 at 50/90% (cuts form A's 1.0729 at 90% more than in half; spatial reuse raised noise, visibility
  reuse biased 10% tiles to 0.7738), correlation -0.076 / -0.076 / 0.089 (all <= 0.1), 0.424 ms at 1920x1080 on 132
  lamps and 0.972 ms on the 528-lamp 2x-radius crowd (both < 1.0 ms); shuffled every frame through `LampRemap` matches
  (view 1.0000, noise 0.0825 / 0.4594). Full suite GBV clean. The add-on does not use it yet. `docs/plan.md`, "Build
  67".
- **Build 66 (2026-12-07, offline):** stage 7's first piece, the game's direct light ours: `src/direct/direct_light.hlsli`
  gives a light's light at a pixel as the game's light shaders do (every shading model, the light texture, the sun),
  `tools/direct_light.py` the same in numpy, and `local_shadow_test --direct` runs the HLSL on 9367 against the game's
  light draws. The lamps within 0.1% of the game at the median pixel (9367 and the bar), Kalm's sun 0.04%, the HLSL
  the numpy's to 0.009%; the shadowed lamps through our rays 0.9995 at the median tile. The add-on does not use it yet.
  `docs/plan.md`, "Build 66"; the shaders' transcription in `docs/recon.md`, "The game's light shaders".
- **Build 65 (session 104):** the lamps copied into video memory where the device has no GPU upload heap (Resizable
  BAR off, RTX 20 cards): a default-heap ring of the upload ring's slots, a slot copied in the list of the trace that
  first gives it after UploadLamps wrote it, its copy read by every pass (`CopiedLamps` in `src/indirect/probes.cpp`). The
  ini's `LampsMemory` (a test setting): 0 the device decides, 1 the copy, 2 system memory; the Device line says which.
  Offline the light is the same to the last digit all three ways, and the copy costs what the GPU upload heap costs
  (9367, 520 lamps: 4.01 ms both, system memory 4.11). In game at the bar the copy forced gives the same frame
  (22.58 ms against 22.52), the same GPU time and the same picture. System memory costs 0.1 ms here now, not build
  46's 3 ms: build 53's recompiled pixel shader hides the PCIe reads on this card (bisected). `docs/plan.md`, "Build
  65".
- **Build 64 and the hair sparkles (sessions 101-103):** the sparkles in a man's curly hair at the bar were the
  environment pass's rare sky rays on the pixels behind the Vegetation and Hair Fix's fringe (its edge opacity view:
  his hair nearly all fringe, the G-buffer there the plants behind him), where the moving hair leaves Ray
  Reconstruction no history. Build 64's test switches (`diag_pass`, `hair_kind`) split it there. The fix is outside
  this add-on: NPC Motion gives RR the hair fix's copy of the scene colour before its fringe as its colour before
  transparency (FF7RebirthMods b16491b, `NpcMotion/docs/ray-reconstruction.md`). Session 103: lonely specks 0.53,
  0.33, 0.77 a frame against 1.57, 0.87, 1.13 without, the game's own lighting's range; nothing else in the frame
  changed. `docs/plan.md`, "The hair sparkles' cause".
- **Build 63b (with NPC Motion 99e5787):** the soft, patchy ambient light for 1-3 s after the pause menu is gone.
  Three causes, found one at a time from the sessions' logs (`docs/plan.md`, "Session 96" to "Session 100"):
  1. The game resets Ray Reconstruction's history at the menu's opening and at its close (two frames each: a camera
     cut to the menu's stage and back). NPC Motion (FF7RebirthMods, `NpcMotion/docs/ray-reconstruction.md`) now keeps
     the view before a cut in a second RR feature (464 MB at 4K) and resumes its history when the cut comes back to
     the same camera, deciding after the run, at the first frame whose camera was read that frame.
  2. The menu's stage stayed in our scene 0.6 s after the close (build 61's watch): build 63 takes it out at the cut
     NPC Motion counts (`FF7NM_CameraCuts`), every group the base pass drew since the cut before and never where ours
     fit.
  3. The game draws the menu's last frames inside its reset run, so the stage drawn in the run's second frame came
     back: build 63b keeps those groups out through the run (`FF7NM_InCameraCut`, `Manager::NoteCutGoesOn`;
     keep_test E5b).
  Session 100, twice: the stage left at the cut and stayed out, RR resumed 3000 and 8321 frames of history, our scene
  fit 0.18 and 0.19 s after the cut; after the close 12-13% of the hall's 120 px tiles off by over 5% against a floor
  at rest of 10-12% (session 99: 44-68%), the rest where people moved.
- **Build 62:** the bounce cache ages its cells by the frames our scene fits, not the game's frames, so the pause
  menu no longer empties it, and the guided rays' guides are kept through it. Offline its keys and light byte for byte
  through 300 frames that do not fit; with build 61's rule every cell went. `docs/plan.md`, "Build 62".
- **Build 61:** a group the game draws only where our scene does not fit (the pause menu's stage, which kept our
  scene from fitting after the menu) leaves our scene: a base pass watch that the scene-fit check's namings start, a
  group named and not found by the base pass for 24 frames leaves. Session 94: the stage left about 0.5 s after the
  menu; nothing else left while walking and turning. `docs/plan.md`, "Build 61" and "Session 94".
- **Build 60:** the game's SSR, AO chain and sun shadow projections no longer drawn under ours (`SkipGamePasses=1`;
  session 88 measured about 0.34 ms of GPU and 0.47 of frame at the bar): where ours are on and ran lately, the add-on
  records the game's draw under a D3D12 predicate copied from our scene-fit verdict, so the GPU itself draws the
  game's pass only where our scene does not fit the view (the pause menu); the AO chain goes by the frame before's
  verdict (it comes before ours judge). The shadow maps keep drawing (the sun's atlas lights the haze; the lamps' maps
  gave no frame time). Offline the predicate runs exactly the side meant. `docs/plan.md`, "The game's passes ours
  replace, as the default" and "Build 60".
- **Build 59:** build 58's held form from 1.5 render pixels of own motion a frame (was 0.5): session 91 found build
  58's hold never let go as Cloud stands after a run, his sword swaying 0.15-1 pixel a frame, which RR keeps clean all
  the way (build 56), so the sword stayed matte. And `GlossyMotionLog=1`: a line a frame in ReShade.log of the glossy
  parts' own motion (percentiles, shares from 1.5 and 3 pixels) and held form; `orbit_session.py` keeps each take's
  times to match them. Offline the sway level stays all the way and running holds and fades as build 58. In game
  (session 92) no foil as Cloud stops and the sword's glints back about 1.5 s after (the matte stand gone); the log
  has running at 4-7.75+ pixels a frame at the 90th percentile, standing at 0.25-1.25. `docs/plan.md`, "Session 91",
  "Build 59" and "Session 92".
- **Build 58:** build 57's form by own motion with that motion held: a glossy part keeps build 55's form a quarter
  second after it last moved, then turns back to all the way over another (session 90: as Cloud stopped, the sword's
  sway flipped it between the forms and RR showed foil), and own motion without the frames' jitter (the game's motion
  vectors are unjittered; thresholds 0.5-1.5 pixels, were 1.5-4). Offline the fade runs exactly to plan, and a
  flickering motion holds build 55's form throughout. `docs/plan.md`, "Session 90" and "Build 58".
- **Build 57:** the characters' glossy and metal parts' reflections by their own motion (`RrGlossyForm` 0): all the
  way while they hold still (build 56's glints), build 55's smooth form as they move on their own (the sword swinging as
  Cloud runs), blended between 1.5 and 4 pixels of own motion; 3 a debug view of the motion. Offline it is build 56 at
  rest and build 55 when moving, exactly. `docs/plan.md`, "Build 57".
- **Build 56:** the characters' and props' glossy and metal parts' reflection rays all the way (their matte parts keep
  the reach): build 55's far field past 100 cm, a cosine-wide average, made Cloud's sword matte. Found and judged on
  the new offline Ray Reconstruction harness (`probes_test --rr-frames` + FF7RebirthMods' `rr_frames`): on the sword
  1.09x the path-traced reference's light with its contrast (3.97 against 4.80; build 55 0.46x, 2.02), through RR
  contrast 3.56 (build 55 1.52), elsewhere no more change a frame. The blade's own noise has a long tail that RR's
  history takes in a still view; in motion the game judges. `RrGlossyFar` 1 (tests: `GlossyFarKey` 230) gives build
  55's. `docs/plan.md`, "Ray Reconstruction offline".
- **Build 55:** the whole frame in the log (each window's "The frame:" line, its wall clock over its presents;
  `tools/step_costs.py`'s `frame` column and frames a second), and test toggles that skip the game's passes ours
  replace (`skip_ssr`, `skip_ao`, `skip_sunproj`, `skip_shadows` 1-3, capture sequence only; the log counts what each
  skipped). At the bar's rail the frame is the GPU's (44.9 a second, ours 9.2 ms of 22.3) and the game's SSR, AO
  chain, sun projection and shadow maps still run under ours. `docs/plan.md`, "The game's passes ours replace".
- **Build 54:** the characters alone in their own pass (`PropsAsEnvironment`): a prop's pixels (the bar's stools, the
  palm and its pot, the umbrella, the lanterns: 28% of that pass's pixels on 8760) take the environment's rays, which
  RR averages as it does the walls', instead of the characters' 24 tests, 12 far lookups and 3 rays. Offline at the
  bar the pixel light 3.58 ms against 4.16 (the characters' pass 1.58 against 2.21), the characters' light and skin's
  noise exactly as before, the props nearer the path-traced reference (a 32 px block off by 0.16 at the median
  against 0.20, 0.45 at the 90th against 0.67). The characters' instances carry 1 in their contribution to the hit
  group index, which no ray here reads otherwise. In game (session 87) our GPU time at the bar's rail 9.21 and 9.38 ms
  a present against build 53's 9.70 and 9.69, and the props as clean as before as the camera turns. `docs/plan.md`,
  "The characters' pass" and "Build 54".
- **Build 53:** the bounce cache (`BounceCache`, AMD's GI-1.0 world cache, NVIDIA's SHaRC): the RR form's rays end at
  an environment hit with the light a hash table of cells on the surfaces holds there (one cosine ray a cell a frame,
  mixed at 1/32), so the environment's pass and the reflections trace one hit (`RrFormHits=1`) and the characters'
  pass two (`RrCharacterHits`). Offline at The Hold's bar 2.5 ms a frame cheaper (the pixel passes 4.03 ms against
  5.57, the reflections 1.79 against 2.75); at 9367 nearer the path-traced reference than build 52's two hits (a tile
  4.7% off at the median against 6.7%, the reflections' median tile +2.0% against +8.1%); 5% too bright for a few
  frames after the lamps switch off, within 2% by the 32nd. In game (session 86) our GPU time at the bar's rail 9.18
  and 9.35 ms a present against build 52's 11.95 and 11.97; no blocks or crawl in the hallway as the camera turns.
  The default since then; build 52's form by `BounceCache=0`, `RrFormHits=2`; `BounceCacheKey` switches the two
  (tests). `docs/plan.md`, "The indoor cost" and "Build 53".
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
- **Tier 2 is on by default** (session 85): the lamps the game never shadows get ours too. The man's missing floor
  shadow that held it back is our soft area sampling of the lamps' 25 cm sources, which fades the far part of a long
  thin shadow as a path tracer does; the game's shadow maps draw it dark to the end (`docs/plan.md`, "Session 85").
- **The whole frame at the bar's rail (session 88):** 44.5 frames a second, the GPU busy 20.0 ms of 22.4 (ours 9.2,
  the game's other work about 10.8; the GPU waits 2.4 ms a frame on the game's feeding, ours on or off). The game's
  passes under ours cost 0.85 ms of GPU in all (a frame a second): its SSR, AO, sun projection and lamps' shadow
  maps can go without a visible change (about 0.5 ms of GPU), the sun's shadow atlas cannot (it shadows the hall's
  haze). `docs/plan.md`, "Session 88".
- **Found in session 93: the pause menu's stage stays in our scene after the menu** (`docs/plan.md`, "Session 93").
  The menu's stone disc and floor are a group of the game's own; after the menu it stands in front of the view, so our
  scene stops fitting and the game's lighting runs in place of ours until the player goes far enough for the game to
  give its slot to another group (15+ minutes at the bar). Solved by builds 61, 63 and 63b (session 100).
- **Build 61 (offline, 2026-12-06):** a group the game no longer draws, met in the view where the game's depth shows
  something farther, leaves our scene until the game draws it again; one the game has drawn in a view ours fit never
  does (the menu's guard). On 8760's chains such a group leaves 0.7 s after its last drawing (`docs/plan.md`, "Build
  61"). Session 94 PASSED: in game the menu's stage leaves 0.5-0.8 s after the menu closes, nothing else leaves
  standing or walking, and the picture after the menu is the one before it.
- **Found in session 94: our ambient light takes 1-3 s to settle after the menu**: 1.2 s after Esc 12.9% of the hall's
  pixels are off, brighter by a median 14 codes, gone 4 s after; with the game's ambient light the closing frame is
  as settled (`docs/plan.md`, "Session 94"). Solved by build 63b with NPC Motion's kept view (session 100).
- **Next:** stage 7's third piece, the `PathTraced` test key in game (`docs/plan.md`, stage 7's plan, item 3): wiring
  build 66's direct light and build 67's ReSTIR DI (with camera motion: the game's motion vectors and last frame's
  depth) into the add-on's pass. Stage 8's prerequisite, the lamps in video
  memory without a GPU upload heap, is build 65. The add-ons are one since 2026-12-06
  (`..\docs\one-addon.md` steps 1-4: this project is the combined add-on's Ray Tracing part). Where our 9.2 ms at the
  bar goes now (session 87): the environment's pixel pass 2.2, the reflections 2.0, the characters' pass 1.6, local
  shadows 0.94, the characters' and props' geometry 0.62.
- **The characters' pass, what is left (2026-12-05):** 24 tests 1.28 ms, 12 far lookups 0.49, 3 traced directions
  with the rest 0.42 on 8760 (before build 54); fewer of any raise skin's noise (build 49's sweep), the tests in two
  rounds save 8-14% for a bias in the contact (left out), and the characters' BLASes built for fast tracing save 3%.
- **The bar's offline scene (8760)** cuts its masked plants since 2026-12-05 (`KalmScene::CaptureMasks`); its numbers
  before that ran with them solid. Its lamp shadows disagree with the game's only as a shadow map's limits (lamp
  36035's rim, the palm's leaflets): `docs/plan.md`, "The bar's lamp shadows against the game's".
- **After that:** one launch of ray tracing and path tracing (stage 8; the user, 2026-12-06: the combined add-on's
  Nexus page waits for both, named for them, the other fixes in its description).
- **Last in-game sessions:** 104 (2026-12-07, build 65): the lamps copied (`LampsMemory=1`) against the GPU upload
  heap at the bar, the same frame, GPU time and picture; PresentMon saw no presents (the display off, it seems), so
  the frame time came from the add-on's log. 103 (2026-12-06, build 64 with FF7RebirthMods b16491b): the colour before
  transparency takes the man's hair from 0.87-1.57 lonely specks a frame to 0.33-0.77, the frame otherwise the same.
  101-102 (builds 63b, 64): the hair's sparkles are the environment pass's sky rays behind the fringe. 100 (build
  63b): after the menu the stage left at the cut and stayed out, RR resumed its history, 12-13% of the hall's tiles
  off against 10-12% at rest. 94 (2026-12-06, build 61): the menu's stage leaves 0.5-0.8 s after the menu, nothing
  else leaves, the picture the same as before the menu; our ambient light 1-3 s settling after it. 93 (2026-12-06,
  build 60): the skips 0.34 ms of GPU and 0.26 ms of frame less at the
  bar's rail, the picture the same there and in the pause menu; the menu's stage left in our scene after it. 92
  (2026-12-06, build 59): the sword smooth as Cloud runs and stops, its glints back
  about 1.5 s after; two stretches at 10-18 frames a second while something else had the foreground. 91 (2026-12-05,
  build 58): no foil as Cloud stops (specks at the floor), traced as
  the camera turns, but the hold never let go as he stood after the run, his sword's sway keeping it: matte again.
  90 (2026-12-05, build 57): the sword traced at rest and as the camera turns, smooth
  while Cloud runs, but foil now and then in the second after he stops (its sway flipped the forms). 89 (2026-12-05,
  build 56): the sword's glints back at rest and as the camera turns,
  crumpled foil while Cloud runs; key 228 never registered (230 since). 88 (2026-12-05, build 55): the game's passes under ours at the bar's rail, 0.85 ms of
  GPU in all, everything but the sun's atlas skippable unseen. 87 (2026-12-05, build 54): the characters alone in their pass at The Hold's bar, 9.2-9.4
  ms a present at the rail against 9.7, the props as clean as before as the camera turns. 86 (build 53): the bounce
  cache at The Hold, 9.2-9.4 ms a present at the bar's rail against 12.0, no blocks or crawl in the hallway. 85 (build 52): the man's floor shadow at The Hold, our
  soft area sampling fading it (Tier 2 on since). 84: at the bar's rail the scenes at the light draws 0.226 ms a present (build 51
  0.356), about 114 copies left out a scene, the characters' contact 0.91 ms. 83 (build 51): the doors' big shifts
  gone; the characters' contact 0.71 ms (session 82 about 1.15). 82: contact shading looked grounded to the user.
  `docs/plan.md`, "Session 83" to "Session 85".

## The play notes of 2026-12-08 (the commit after `22d0c60`; causes and numbers in `docs/recon.md`'s sections of 2026-12-08/09)
- **"Lighting flickers in and out" (Queen's Blood, and in the world):** the environment's origin is read while the game has it bound and a scene holds the environment only while the game draws it; a list's own draws are kept at its light draw; a camera ray "as the game shows" (`TraceSceneAsSeen`) starts at the game's near plane and passes what the game does not show. The ship's hall route: 2,710 of 2,710 frames judged to fit (one or two drops a run before). With it: a GPU fault (kept mesh pass surveys replayed too late) and an abort at every exit, both fixed.
- **"Noisy on people's skin":** Ray Reconstruction's subsurface guide (`src/sss_guide.*`, given to NPC Motion), twice the rays on skin (eight and four times in a cut's first two frames) and the rays as one net over the pixels. A cut's first frame on skin: blotch 0.66 against 2.41 (the game's own lighting 0.44; for the skin's brightness at the game's level).
- **"Sparkly noise on Cloud's sword":** the characters' glossy parts held while they move (`ReflectHold`): offline specks 0.016% of the metal's pixels against 0.23%, in game the means hold 0.990 of the traced light. Left: the reflection trails a quarter second through a fast turn.
- **"Lighting pops in as I run":** a lamp that comes into view is there at once (`lamps.hpp`, `sure_share`): tiles under 0.8 of their final light 0.1 s into a look down the hall 13.3% -> 7.5%.
- **"Frame time spikes when running":** ours were log lines and ini writes on the game's threads (now a background thread, `../common/background.hpp`) and a new pipeline's shaders parsed again and again (remembered, `../common/dxc.hpp`). The rest was not "the game's own": the engine creates its 4 MB upload pages again at every burst of streaming, and another add-on's log line waits for the disk inside a root signature's creation, longer while our lines are written. The new Streaming Fix part ends both (`../StreamingFix/`, its `docs/recon.md`). The route, three runs each: slowest frame 28-54 ms -> 28-30 ms, time in frames 10 ms or more over the median 10-162 ms -> 0-21 ms (median frame 18.5 ms).
- **Found on the way:** the Vegetation and Hair Fix left its soft-edge blend out in frames where the game takes the scene colour out of the render-target state right after its fog draw (2-14 frames a route, in turns: hair without its soft tips, Ray Reconstruction without its colour before transparency). It now blends in whatever state the scene colour is in (`../NpcMotion/docs/ray-reconstruction.md`).
- **Gate:** 33/33 offline tests under GPU-based validation, `check_fast` (with `background_test`, `shader_memory_test`, `log_file_test` and `streaming_fix_test`).

## The state page as it stood on 2026-12-13, before the handoff's trim (its sections from the installed build on)

**Installed in the game:** Combined add-on `FF7RebirthMods.addon64` (`..\Combined\`), built 2026-12-13 10:52 from the decode guard's commit (install tag `s115-decode-guard`: a decode entry sized past one meshlet writes nothing; the ini's `GpuCrashReport=1`; the build before in `..\..\Backups\FF7Rebirth\2026-12-13-105247-before-s115-decode-guard`); before it `a29e87b` (install tag `s114-bounce-point`: a bounce cache cell's light over where rays meet it, the lamps' light at the surface; the build before, `5076013` `s113-preset`, Ray Reconstruction asking only for a model its library has, the game's own 310.3.0 D, in `..\..\Backups\FF7Rebirth\2026-12-13-024638-before-s114-bounce-point`); since `s113-start` Ray Reconstruction on wherever Ray Tracing loads, ours started at its first evaluation and lit only while it runs, its ini lines set to the new defaults, `RayReconstruction=-1`, `SunShadowsKey=0`, `RtAoKey=0` (the ini and the build before, `a702cb8` `s112-bins`, in `..\..\Backups\FF7Rebirth\2026-12-12-234820-before-s113-start`). `PathTraced=1`; the ini otherwise the user's own plus the keys sessions 110-112 set (`[StreamingFix]`, the streaming keys, `SurveyEvery=5`); what our parts ask of the game's shaders kept in `FF7RebirthMods\cache\shader-answers.bin`. Every install, with its backup and the builds the user played (2026-12-08: `2026-12-08-213636-before-s109-fit-fixes`), is a row of `..\..\Backups\FF7Rebirth\install-log.txt`.

**Release target:** Combined add-on Nexus launch waits for ray tracing + path tracing ready (`..\docs\one-addon.md` step 5); Combined 0.1.0 GitHub release (`Load=0` for Ray Tracing) remains a draft.

## Current State (`3128b2b`, 2026-12-08)
- **Default lighting & UI (`9832187`, `8c55157`, `5d49c66`):** Path Tracing (`PathTraced=1`) is the default lighting engine, locked to High in release UI with a single master ON/OFF toggle (`ToggleKey=F2`) and compact top-left HUD (`ShowState`); `ShowDebugState=1` restores per-pass debug rows and quality preset cycling. Legacy Screen Probes, ReSTIR GI, and guided pixel pipelines were removed in `5d49c66`, replaced by explicit `AmbientEngine` (`kOff`, `kPathIndirect`, `kHybridRr`, `kProbesOnly`) and shared CPU/GPU headers (`direct_light_shared.h`, `probes_shared.h`).
- **Direct light (`DirectLightPT`, `3128b2b`):** ReSTIR DI with Pairwise MIS (Wyman et al. 2023 Alg. 6) + pre-combine visibility tests, alternating 8x8 spatial + frame-shifted 2x2 temporal reuse, exact full-cell evaluation up to 32 lamps (top-4 + RIS tail above 64), soft sun disc, fast-moving stratified sun rays, and 30-nit character specular cap. Zero-copy pause-menu handling (`4fd8f0b`), Fit transition hysteresis/sync (`Fit[52]`), sunless-room `PathTracedActive()` fix, and guarded `NoteFit` overrides.
- **Indirect light (`PathIndirect` + SHaRC, `5d49c66`, `6941f9c`):** Split into `src/indirect/path_indirect.hlsl` — 3-pass Software-SER pipeline (`kPathIndirectBase`, `kPathIndirectSpec`, `kPathIndirectChar`), unified physical lighting, direct-lit environment specular (`620e1dc`), full-irradiance SHaRC bounce cache (`kBounceMaxSamples = 32`), screen-to-world emissive GI, and 2nd-bounce metallic reflections.
- **Water reflections & DRS safety (`e4c1e57`, `3128b2b`):** 3-pass RT water reflections on `TranslucentBasePass` (`WaterGbufPS`, `WaterReflectCS`, `WaterPatchPS`) with thread-safe `EnsureSize()` DRS growth up to 7680x4320 and deferred GPU-safe teardown across `DirectLight`, `Reflections`, `Probes`, and `Water`.
- **Verification & tooling (`cf06d18`, `c070abb`):** Fast CPU pre-flight (`..\tools\check_fast.ps1`, contracts + format/loader tests + static DXIL check), filtered GPU tests (`tools/run_tests.sh --only ...`), and offline DLSS-RR quality verifier (`build/rr_verify.exe` + `tools/verify_pt_offline.py` across `8760`, `8760_move`, `9367`, `8775`, `7739`).
- **Co-shipped `NpcMotion` updates:** Streamline DLSS-G Preset B (UI Recomposition + fullscreen menu detection) and state-safe HDR 8-bit `UIAlpha` extraction (`0842489`, `dacfde3`, `0d93a2d`).
- **Latest offline GPU benchmark (`620e1dc`, 1080p 8760 270-lamp bar):** `PathIndirect` `2.733 ms` + SHaRC `0.229 ms` = **`2.962 ms`** total (vs `8.25 ms` Hybrid RT); 31/31 GBV PASS, 0 `f64` / 0 B `alloca`.

**The play notes of 2026-12-08** (flicker, skin noise, the sword's sparkle, pop-in, frame spikes; all fixed, the gate 33/33): `docs/archive/state-history.md`.

## Stage 7 item 5: the path-traced mode against the reference (session 110, 2026-12-09; marks, numbers and what is left in `docs/plan.md`)
- **The check:** `probes_test --pt-reference <frames>` holds `PathIndirect`, as Ray Reconstruction gets it, against the tests' path tracer per 64 px tile and by class (`pt_reference` in the suite on Kalm; the bar, the deck and the market by hand at 192 frames, `docs/rr-offline.md`); `tools/rr_offline.sh` writes the offline verifier's frames.
- **Fixed on the way:** a glossy sample carries its weight over the weights' mean (`src/lighting/ggx.hlsli`: Kalm's glossy dielectrics +3.9% at the median tile, +27% before; its rough ones -1%, +31-52% before); rays start over what the camera sees through (`SeenThroughOrigin`: Kalm's pixels under a tenth of the reference 1.3% -> 0.6%); the floor is fitted from open rays alone, its gains 1.20 and 1.40 (`src/floor.hlsli`); a mesh cut that is only coarser is taken late (`CoarsenFrames=1800`; a rebuild every 20 frames a group, 8 at a time). The last two end a wall's flash after a look back (5 -> 21 -> 7 nits within a second; now 9-10 throughout, the game's own 9).
- **Stands:** the environment's diffuse light within 1.3% of the reference at the median tile on four scenes and, with the floor, within 7% of the bake; through Ray Reconstruction the whole view 0.99 (the bar), 0.88 (the deck) and 0.95 (Kalm) of the game's own, no fireflies; in game our passes in every frame, the noise at rest and the long frames as at the play notes' close-out, the mean frame 0.29 ms longer (18.56 ms).
- **Left:** glossy reflections 8-15% over the reference in lamp-lit views (the cascades' light at the rays' hits, kept: the game's own picture is no darker); the deck 12% under the game's own; one still tile in twenty 13-18% off 1 s after a turn (as the game's own from 1.5 s); the bar's skin jitter 1.28x the hybrid form's.
- **Gate:** 34/34 offline tests under GPU-based validation (the new `pt_reference` among them), the perf tests, `check_fast` with the session tools' tests.

## Stage 7 item 6: light from what glows (sessions 110-112, 2026-12-10; marks and numbers in `docs/plan.md`)
- **What it does:** the glowing props a find on the GPU meets (`src/glow.hlsl`: 45 on the deck, 88 in the bar, 336 kept in the ship's hall) are cut into pieces and given as lights of their own shape after the lamps (`GlowLights=1`), where a diffuse ray kept 8 nits of what it met (`diff_em_cap`). At most 1,024 pieces a frame: whole props by their importance at the camera, faded at the room's edge; a find every 4th frame, the lights' tree built with each. Since R4 (sessions 111-112) each light's visibility is learned from counts the GPU keeps at a sixteenth of the pixels (`glow::Lights::Learn`, a prior by prop, forgotten at a cut), and the sample is a pass of its own after the base pass (`PathGlow`): the walk and the roulette both take the learned factor, so a light's rays go as its visibility.
- **Stands:** on the deck against the reference over five seeds 1.279 +- 0.003 in the glow's tiles (R0 1.297 +- 0.018); sparkles there at the reservoirs' level (77% / 20% / 6% at 5x / 20x / 50x against R0's 92 / 33 / 7); +0.40 ms of GPU offline (R0 +0.54); in the ship's hall our GPU work +0.54 ms (R0 +1.04), the frame 19.55 against 19.00 ms (R0 19.63 against 18.51), the learning 0.04 ms of the render thread; filmed, the first rest +2% at the median tile, the rests' settling, specks and grain as without them; the sprint's small specks, +16% with R4, some +5% since half the samples go toward a point in the light's box (`GlowSample`, session 112: in the box some 1.27x small and 1.40x big against 1.63x and 1.61x). The pass's cost stands as measured (offline +0.39-0.43 against the brief's +0.30: its walk is bound by its chain of loads, and sorting a group's walks cost more than it bought: R5, `docs/plan.md`); the hall's late long frames are the game's own, with and without them (`docs/recon.md`). Left: the walk from the deck where the discs show, not filmed (the way there not found from the save's place); the band over the deck's wall lantern, short with and without them (`docs/recon.md`). Gate: 35/35 under GPU-based validation, the perf tests, `check_fast`.

## Places beyond the boat (session 115, 2026-12-13; numbers in `docs/recon.md`'s section of that date)
- **Reaching them:** the tests' save, slot 27 (a cleared game: Chapter Selection only), then a chapter; each place's own save in `../build/test_saves` (`kalm_ch2_start`, `ch12_bronco_start` at Chapter 12's first cutscene, `ch12_bronco_river` on the canyon river), started with `../tools/game.py start --save`. Fast travel is closed at Chapter 2's start in Kalm and at Chapter 12's on the river, so the Grasslands wait for a save past them.
- **The GPU lost twice in three chapter loads:** Kalm's inn (an MMU fault, step unknown: the report was off) and Chapter 12's first cutscene (a hang in our base pass decode, named by `GpuCrashReport=1`). A decode entry sized past one meshlet now writes nothing and counts apart (`decode_test` case 6; without it the stale branch ran to the end of the soup for each entry). The replay of that cutscene since: no fault, the guard's counter 0. `GpuCrashReport=1` stays in the installed ini.
- **The river's waterline:** our reflections show a band near white along each cliff's foot (99 nits against the game's 20): rays from the water there meet nothing of ours and take the sky; the open water twice the game's.
- **Fine there:** our scene fit every frame on the river, no frame spikes, our GPU work 7.1 ms a present (as in the ship's hall).

## Next
- **Before the launch, from the places beyond the boat (session 115):** which writer leaves a decode sizes not its own (the guard's counter in the "Stale decodes" line says where; the GPU fault in Kalm's inn needs its report); the river's waterline band (a capture of `ch12_bronco_river` under RenderDoc, the reflections against the reference); then the Grasslands, riding, caves and night, neon, cutscenes.
- **Before the launch, measured first and then fixed (the user, 2026-12-10: nothing known waits for after it):** done in session 112: the sprint's specks (above); the glossy hold's share by the light's trend (the held squares 0.5% off their traced neighbours a step against 2.1%); the game's own CPU frames in the ship's hall left as the game's (a chain of its navigation that counts items a tick, governed by no engine setting; a first turn's pipelines the driver's, its cache warmed by SCSKiller: `docs/recon.md`). Pop-in: no pop of ours (103.7 a run against the game's own 163.3); what shows is our ambient light settling for some 3 s after a look, Ray Reconstruction's history built again on one ray a pixel (30.7% of the still tiles 10% off 1 s after the hall's first look, the game's own 3.1%). Session 112 fixed our caches' cold start (offline a cold cut now settles near a warm one; in game they are warm through a look) and a whitening the glow lights spread (3 of 20 hall runs; a section's running mean past its cap: `docs/recon.md`), and gave the environment four rays a pixel: a cut's still tiles 10% off at 1 s 9.2% -> 2.9%, fewer specks, our GPU time +2.9 ms. A look's settle (counted since without the people: `tile_ratio.py`'s pattern-held column): a cell's floor is now the mean of its fits, no longer the view's, and every pass is surveyed every 5 frames, so a place first seen has its own albedo within frames: the view looked at again 10.6% of the still tiles off at 1 s -> 1.1%, the first look 23.7% -> 10.7%, the repeat look 9.1% -> 5.7% (Ray Reconstruction's own settle after the turn: our input holds). Then a mesh takes its colour from the G-buffer until its material's tile lands (the grey before it was the first look's too-bright light): our input alone 5.2% off at 1 s -> 2.8%. Then each floor cell a slot for each way a surface faces: the first look through Ray Reconstruction 11.2% -> 8%, the repeat look 6.7% -> 5%; it settles our input at once (0.6% at 1 s from its history anew with the camera still), the rest is our input learning a place first seen over a second, not seen in play (`docs/plan.md`, "Our noise after a turn, closed").
- **Stage 8 (`docs/plan.md`, its brief of 2026-12-09):** item 1 done in session 113: Ray Reconstruction on wherever Ray Tracing loads (NPC Motion's `RayReconstruction=-1`); ours start at its first evaluation, on a thread of their own (at the title screen), and light only while it runs, the game's lighting in their place otherwise and a log line saying why; where it cannot run as known at the load (no NVIDIA driver, NPC Motion's setting 0) nothing of ours is registered. A frame without it: 0.26 ms waiting, nothing off for the session (the capture's 2.3 GB made only at the start). The shipped ini a player's (the code's defaults, checked by `../tools/check_contracts.py`), the rest in `docs/settings.md`; Delete and Insert unbound (nothing seen in the path-traced mode). Item 2 done: the game's own DLSS file, asked for F, gave a black picture (it took B); now D, and the zip is to carry NVIDIA's 310.9.16 for F (`docs/plan.md`). Stage 7 item 7 (session 114, `docs/plan.md`): out of view our scene is whole but for the lamps the game has not drawn (it draws one only while its bound meets the view); on the deck they are 8% of our indirect light, but the floor puts it back: through Ray Reconstruction 99% of the tiles within 4% with them or without, so the engine's lamp list is not built. Found there and fixed: the deck's diffuse light 2-5% over the reference at the median tile, its tails to +0.23, from run to run (a bounce cache cell's light was the light at its first ray's point, and the lamps' light was taken at the lifted ray start); now +0.03 / +0.12 steady, the bar within the marks, Kalm as before, and the suite has the deck (`pt_lamps`). Then the user's play beyond the boat, the one place played so far (the user, 2026-12-13: "We're not ready for launch", other scenes must seem right too; what looks wrong comes as a ReShade screenshot, M6 (Page Down), its time matched to the log's windows), and beside it ours at the places the boat lacks (open fields, riding, caves and night, neon, cutscenes: captured, against the reference, routes) from the tests' save, slot 27, through Chapter Selection ([save handling](../../../AGENTS.md#working-on-the-game)), then item 3, other PCs, the log, the player's docs and Nexus page, the zip; each public step waits on the user's OK.

Taken off the status page on 2026-12-29: since `72f7b0f`,
[Kalm](../recon.md#weighing-the-first-lamp-samples-after-a-cut-2026-12-26) flickers less; the hair flash of Chapter 2 had
no explanation then (the hair's sparks were cured on 2026-12-29).


## December 25–27 validation

- [Mirrors have the game's mist](../recon.md#the-games-mist-2026-12-27).
- [Water shaders compile during the fade](../recon.md#water-at-the-first-flight-transition-2026-12-26).
- **Command lists (2026-12-26)** Fixed lifetime checks for frame generation and cancelled water draws.
  GPU markers cover the last step of each recording, tested on NVIDIA and WARP.
- **Live on `5efad7b`** Chapter 12 river RT Quality, 978/978 settled frames fit. Ship PT, 2x and 4x frame
  generation. Streamline 2.8 skips the 8-bit UI pass, tested separately on D3D12.
- **In the game, 2026-12-26:** F2 gives the game its own DLSS back and runs nothing of ours (`tools/check_lighting_key.py`);
  the river and Kalm with the game's hidden passes left out (`SkipGamePasses`) look as with them drawn.
- **Settings** (2026-12-25): all 81 RT combinations and both PT presets run exactly their passes
  (`tools/check_lighting_modes.py`).
- **Chapters 2 to 14** (2026-12-25): the opening of each, in the game's lighting, PT and RT by turns, some five minutes a
  chapter (`tools/chapter_tour.py`). No crash in play. Our scene fits in 98.7 to 99.6% of the presents, the rest are loads
  and fades. At most 13.3 GB of video memory. What our
  scene lacks in the open (up to 2% of the picture) is single blades of grass.
- **Also run:** frame generation, 1440p, every render size from Ultra Performance to DLAA, another upscaler (the game
  keeps its light), RR 310.3.0 (preset D), no RenoDX.
