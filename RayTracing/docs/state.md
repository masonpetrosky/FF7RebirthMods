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
- **Next:** the faces' blotches in motion (session 74, `docs/plan.md` after session 73): with ours the bellhop's face
  is brighter and blotched while the camera turns, smooth with the game's ambient light and reflections. First one
  orbit with F17 alone (`orbit_session.py --toggle gamerefl=0x80`: our reflections or the game's, our ambient light
  both times) to tell which of the two it is; then that term's noise on skin offline in capture 8760 (a face's
  specular is one GGX ray a pixel, `ReflectRrChar`'s single list, roughness 0.5 and up), and its fix. The man's missing floor
  shadow is not his caster flag (he casts in session 74's check images); still open. Then Tier 2's +1.4 ms in the
  ambient light's timing before Tier 2 ships on, and lamp 36035's false shadows in capture 8760.
- **After that:** the indoor cost (crowded hallway 43-47 fps at 4K, our passes ~10.6 ms of the GPU frame), then
  the release (stage 8), then the path-traced mode (stage 7).
- **Last in-game session:** 74 (2026-12-04, build 40, The Hold's bar): calm while still, spread and white-noise rays
  alike; in motion the bellhop's face blotched with ours (our ambient light or our reflections); the man casts.
