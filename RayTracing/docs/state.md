# Rebirth lighting status

[Roadmap](roadmap.md) · 0.1 prioritizes vegetation.

[Guided hair](lighting-tests.md#guided-visibility-on-hair) / [rc.9](../../HANDOFF.md#private-lighting-candidate-010-rc9)

[0.1.0-rc.8](../../HANDOFF.md#private-lighting-candidate-010-rc8) · [Kalm wall and cuts](lighting-tests.md#validation-in-010-rc8) · [Hair](lighting-tests.md#visibility-on-hair)

0.0.16 · [Flight timings, gameplay and F2](lighting-tests.md#flight-timings-for-0016)

0.0.15 · [Water material lifetime and Costa shallows](lighting-tests.md#water-material-lifetime-in-0015)
Aging once per frame retained more off-screen detail in river turns.

0.0.14 · [Mine shaft](lighting-tests.md#light-from-the-mine-shaft) · [Kalm cuts](lighting-tests.md#tracking-a-flash-to-a-ray-in-kalm)

[0.0.13](../../HANDOFF.md#private-lighting-preview-0013) improves hair and checks
[character lighting](lighting-tests.md#character-glow-in-gameplay).

[0.0.12](../../HANDOFF.md#private-lighting-preview-0012)
enables [nearby wind](lighting-tests.md#the-low-branch-beside-the-climb)
by default. See [Grasslands tests](lighting-tests.md#grasslands-in-motion).

Gongaga's [stationary blackout](../../HANDOFF.md#private-lighting-preview-0010) is fixed.
[Brief ground dips](lighting-tests.md#gongaga-after-the-sampling-change) remain.

Start with [open work](../../HANDOFF.md#open), [engineering changes](../../HANDOFF.md#engineering-changes)
and [verification and recovery](../../HANDOFF.md#verification-and-recovery).
[December 30 vegetation routes and limits](../../HANDOFF.md#lighting-preview-handoff-2026-12-30).

## Lighting development build · 2026-12-29

[Helicopter window](../../docs/handoff-20261229.md#chapter-14-helicopter-window-2026-12-29) passes both 4K motion checks
with moving lamps and area sampling. Both modes cost about 2 ms extra there against a 0.5 ms goal.

[Lighting 0.1.3](../../docs/handoff-20261229.md#path-tracing-by-default-2026-12-29) keeps 0.1.2's sword and hair fixes.
In RT, Reflections controls water too. Adaptive FG remains opt-in at 25%.
Nexus 2627 still has 0.1.0-exp1. [Setup](setup.txt), [settings](settings.md),
[0.2.0 shadows and AO](archive/state-20261220.md).

### Player controls

ReShade's Add-ons tab (**M2 (Home)**), FF7 Rebirth Mods, Ray Tracing and Path Tracing. Two checkboxes, one mode at a
time, changes are saved. **F2** suspends the choice for the session, and Ray Reconstruction (RR) with it: the game has
its own lighting and its own DLSS then. **Show lighting status** names the mode and any fallback over the game.

- **Ray tracing**: global illumination (GI), reflections, shadows and ambient occlusion (AO), each on its own, each
  with Performance and Quality. Shadows and AO are preselected when switching to RT.
- **Path tracing** (default, Performance): one preset for direct light, bounce and reflections. It keeps the RT choices for the way back.
- **Bounced light** (0.5 to 4) for PT, GI and reflections: how strong the light the rays bring is. The sun and the
  lamps keep their level.

Needs NVIDIA DLSS (RR comes with the NPC Motion part) and DXR 1.1. Without them, during a load, and where our scene
does not fit the picture, the game lights itself. Leave `ExperimentalLighting=0`.

### What runs

- **Light from real sources alone** ([its rules](look.md); recon.md, the section of that name). PT, GI and reflections
  show what the rays bring from the sun, the sky, lamps, fires and what glows, each as strong as it looks. What comes
  off a wall indoors is shown as an eye used to the place sees it. By day the sky is a real one's under that sun,
  under clouds and by night what the picture has shown of it there. PT and GI replace diffuse probes on traced pixels. Shadows and AO alone retain them.
- **What the game blurs.** Its motion blur runs after RR, in our own pass; the depth of field stays before it, with a
  guide for RR (recon.md, "What the game blurs before the upscaler").
- **Reflections** see the traced scene, off screen too. The rougher a surface, the more of that part it has, as its
  diffuse light does. Water relights stored surface detail and uses environment captures on misses.
- **Skin, eyes, hair and brows** keep no light from frame to frame and take more rays. For sunlight on skin and eyes,
  each lock of hair casts a shadow according to its opacity. Other rays use a fixed share per layer. What characters
  get and mirror of the light from afar is read off the probes' shape of it.
- **RR keeps the view before a camera cut** for the way back (`RayReconstructionKeepView`).
- **A camera cut that changes the lamps** begins the kept bounced light again within their reach, in its first frame
  (recon.md, "The last shot's light after a cut"; 4 ms of GPU time, once). The probes that all in the picture takes its
  light from get updates of their own (the same section; in the inn 1 ms in that frame, 0.36 ms in the 15
  after). With GI on, every lamp near the camera has its traced shadow in that frame too (1 ms).
- **The scene** is what the game has drawn since the load: environment groups, characters, foliage masks, materials
  and opaque meshlets. Direct light in PT replaces the game's only after a composite went well.
- **Frame generation**: ReShade reports generated frames too, so nothing of a frame is counted by presents (recon.md).

[The map](map.md) names the callbacks, shaders and tests, [lighting tests](lighting-tests.md) the scenes and methods,
[recon](recon.md) the findings.

### Where it stands

Lighting left the release on 2026-12-27 over cost. [Open work](../../HANDOFF.md#open).
RTX 5070 Ti 16 GB, 4K HDR, DLSS Performance, RR 310.9.16 unless said otherwise.

[December 25–27 validation](archive/state-history.md#december-2527-validation) covers the chapter tour, frame generation, settings and command lists.

[Chapter 12 measurements](lighting-tests.md#flight-timings-for-0016) on local build
`52f98d50+` used the 0.1.0-rc.3 add-on. The [setup guide](setup.txt) has the nine modes.
PT Performance averaged 49.8 rendered FPS with FG off. One of three flights
had a 334 ms hitch. Earlier builds that [dropped people](recon.md#people-missing-from-every-second-frame-2026-12-26)
are unsuitable as speed controls.

At rest in Kalm, where the processor sets the pace: 150 without us, 143 to 145 with the lighting off.

Not covered: a full playthrough, a card with less than 16 GB. SDR output had a shorter check: the ship's menu and
Chapter 2's inn in every lighting, Chapter 12's cabin in PT. The game itself sometimes crashes while it closes; the
add-on ends it then (`docs/one-addon.md`, "The game that does not close").

### Installed and how to undo it

Installed lighting v0.1 through `tools/install.ps1 -Lighting` with Adaptive FG at 25%, shadows and AO
(radius 150 cm, package default 90). To restore the five-part build and graphics settings, see
`Backups\FF7Rebirth\2026-12-29-before-lighting-v0.1-adaptive\UNDO.txt`.
