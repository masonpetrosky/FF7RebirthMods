# Ray tracing and path tracing settings

Use ReShade's **Add-ons → FF7 Rebirth Mods → Ray Tracing and Path Tracing** panel.
Picking either mode switches off the other. Uncheck the active mode to use game
lighting. The panel saves your selections in `[FF7RebirthRayTracing]` in the
combined INI. F2 suspends or resumes the chosen mode for this session only.
Ray Reconstruction (RR) runs while the lighting is on. With it off the game has its
own DLSS back, 2 ms a frame cheaper at 4K. See [setup](setup.txt)
and [the default profile](../FF7RebirthRayTracing.ini).

| Setting | Default | Meaning |
| --- | --- | --- |
| `Enabled` | 1 | Turn the selected mode on at startup. 0 keeps both off. |
| `LightingMode` | 2 | 2 for path tracing (PT), 1 for ray tracing (RT). A missing mode selects PT. |
| `RtGi`, `RtReflections` | 0 | Two independent RT effects. With Reflections off, water keeps the game’s reflections. |
| `SunShadows`, `LocalShadows` | 1 | The Shadows switch sets both. An older split is kept until you change it. |
| `RtAo` | 1 | RT ambient occlusion. With this off, the game provides AO even with GI on. GI and reflections together shade what is close by themselves, so with both on this has no effect. |
| `GiQuality`, `ReflectionQuality`, `ShadowQuality`, `AoQuality` | 0 | 0 for Performance, 1 for Quality, independently for each RT effect |
| `PathQuality` | 0 | Same two presets for the whole path tracer |
| `BouncedLight` | 1.00 | Multiplies the bounced light in PT and in RT with GI or reflections, 0.5 to 4. **Bounced light** in the overlay. |
| `AoRadius`, `AoStrength` | 90, 0.80 | AO radius in centimetres and its strength. Available under **AO settings**. |
| `ShowState` | 0 | Show the active lighting mode, preset and fallback in the top left during play. Full RT includes shadows, GI and reflections. Mixed means the active effects use different presets. |
| `ToggleKey` | 113 | F2. Set 0 to disable. |

PT stores the RT switches and presets without using them. It traces the game's
sun and local lights and jointly samples diffuse and specular paths. No extra
light is attached to the camera or player. Both renderers use RR.

## What lights a place

The rays lead. Indirect light is what they bring, and every surface takes its reflection
from them. Lamps, fires and glowing things light what is near them as strongly as they
look. The lights that the game puts beside a face for a scene, with no lamp there to
give them, are left out, and the sun shines on people as on all else. Light and shade are more distinct than in the game, colours bounce
further and some rooms are darker.

Every light has a source that is really there: the sun, the sky, lamps, fires and things
that glow. The light that the game's artists painted into rooms is not used at all. So a
corner that no light reaches is dark.

In a cave or a house the light that comes off its walls, the day's and the lamps', is
raised as much as your eyes would get used to the place: up to eight times, for the whole
view alike, within a second. A dim room still looks dimmer than a bright one.

If a place is too dark for you, raise **Bounced light**. The sun, the lamps and glowing
things keep their level.

## Picking a preset

GI uses one diffuse sample on scenery, clothing and hair in Performance
and two in Quality. Skin and eyes receive two or four samples. A camera
cut doubles character samples for the first two frames while RR builds
its history. Shadows and AO use one sample per pixel in Performance
and two in Quality. Skin takes at least four for AO and for lamps, and eyes
eight for lamps. The first two frames of a shot take more. Both reflection presets trace
moving objects and water. The Quality preset spends extra samples on glossy
surfaces. With GI and reflections on together, broad reflections on rough
nonmetals use all the diffuse samples on that surface. Path tracing does the
same. In a room that lacks light a broad sheen has part of the game's own
reflection, a sharp mirror none. On water, a ray hitting a visible
surface can reuse its lit detail after a depth check. Off-screen hits use
the traced colour. A miss keeps the game's reflection.

Path tracing replaces the separate RT passes. Performance starts with one
diffuse sample on scenery. Quality uses four, handles more glossy surfaces
separately and improves direct highlights. Both use the same character
sample counts as their corresponding GI preset. The presets keep the same exposure
and light sources. Start with Performance and use the game camera to judge a
change on a surface where it matters. F2 also works in path tracing.

After a load the bounced light builds up over the first second. The sky is as bright as
a clear sky with a few clouds under the game's sun, and under clouds or at night as the picture shows it. The game supplies
lighting during startup and when the captured scene fails its depth check. Turn on
**Show lighting status** for diagnosis.

## Developer controls

The legacy `Gi`, `GiOn`, `Reflections` and `PathTraced` switches no longer
choose a renderer. Leave `ExperimentalLighting` and `ShowDebugState` off for
play. Turning both on enables raw developer paths with different lighting.
See the [key registry](../../docs/keys.md) and the [0.2.0 developer
reference](archive/settings-20261220.md) for historical names.

* `NativeVegetation` (1) uses filtered opacity for the Corel tuft and the blade
  mask seen in the Grasslands and Gongaga. It affects the camera test and
  direct sun rays. Other masks and indirect rays keep the packed test. If
  the visible scenery uses dithering, the camera keeps the packed test too.
  Set this to 0 and restart to disable the extra textures and descriptor tracking.
* `GrassLod` (1) follows the game's mesh detail for a verified Gongaga grass
  group when `NativeVegetation` is enabled. The ray scene uses the selected
  geometry for all rays. Set this to 0 and restart to isolate the geometry
  change while keeping the native opacity test. Unavailable levels use the
  usual resident mesh.
* `FoliageWind` (1) uses the game's wind animation in the traced lighting
  for three nearby Gongaga plant types and the nearest eligible tree of one
  species. This keeps the [low branch by the path](lighting-tests.md#the-low-branch-beside-the-climb)
  from passing through its own stationary shadow caster. Camera, sun and
  indirect rays share the updated geometry. Set to 0 and restart to disable
  it. The mod uses ordinary geometry if animation data, full mesh detail,
  a suitable view or GPU resources are unavailable. Mesh inspection also
  disables it. Grass blades use `GrassLod` independently.
* `CheckVegetation=1` with a nonempty `DumpFolder` writes paired `leaf_N.bin`
  checks instead of the usual depth image. Caster inspection takes priority.
  Use `python tools/measurements/vegetation_depth.py FOLDER FIRST LAST --native`
  from the repository root. The per-check counts include camera hits on
  animated foliage (`wind_hits`), the subset within 1% of game depth
  (`wind_match`) and sun probes blocked by an animated plant
  (`wind_sun_hits`). These counters cover the six slots for the three
  weighted plant types. For the tree use the [separate branch check](lighting-tests.md#the-low-branch-beside-the-climb).
  These checks add GPU work and disk traffic.
  Clear `DumpFolder` before timing.
* Keep `Capture=1` to build the ray tracing scene. This does not record a film.
  Both player modes require RR and keep the game's fallback passes available.
* `SkipGamePasses` (1) leaves out the game's own occlusion and sun shadow passes where ours
  replace them (0.2 ms of GPU). Where our scene does not fit the picture they still run. 0
  always draws them.
* `LogSeconds` sets the reporting interval in seconds, at least 1. The default
  is 10.
* `InspectMeshViews` defaults to 0 (off). Modes 1 through 3
  disable the normal environment UV reads. Mode 4 keeps them and logs
  the CPU descriptor metadata for wind on the verified base pass shader.
  For each referenced group, `Wind views` reports a stability mask at its
  first observation, on changes and after 120 more presents. Bits 1, 2
  and 4 correspond to primitive information, animation data and deformation
  indices. A set bit means the draw and replay snapshots match and the
  view and buffer generation remain registered at submission. It gives no
  guarantee that sparse pages are resident. Mode 5 adds a GPU probe for
  prefab 3 of the Costa street palms. `Wind probe` counts indexed vertex
  references, samples that passed the bounds and magnitude checks, failures
  and the peak faded displacement in thousandths of a centimetre. A zero
  count can mean the probe skipped the group. Mode 6 with a `DumpFolder`
  writes `caster_N.bin` in place of the usual `check_N.bin` depth image.
  It traces toward the sun to locate the instance blocking each sample
  ([format and limits](lighting-tests.md#identifying-the-sunlight-blocker)).
  Mode 7 checks whether the animation for the Costa wall caster can be
  retained when the camera turns away. It requires tiled resources tier 2,
  uses about 2.3 MiB of the work buffer and logs `Wind cache` entries.
  Mode 8 stops staging after the first confirmed clip and additionally
  [maps the decoded triangles to the clip](lighting-tests.md#matching-the-clip-to-the-live-triangles).
  It keeps about 703 KiB of vertex indices per matching generation and
  reserves UV scratch space for split decoding. Modes 4 to 8 leave shadow
  geometry unchanged. Mode 9 adds an experimental animated shadow caster
  for [one Costa palm](lighting-tests.md#posing-the-wall-palm). It makes
  separate geometry for point 18 and rebuilds it for lighting scenes.
  Mode 10 combines mode 9 with the mode 6 caster image and skips
  fallback scenes. During a film with `LogSeconds=1`, a dump folder and
  `CheckStep` at least 4, it requests additional samples every 12
  rendered frames. Each 480 × 270 picture takes about 2 MiB.
  Mode 11 tests [four shared poses](lighting-tests.md#sharing-palm-poses)
  across the 52 placements of the same Costa prefab. It preserves the
  visibility decision and rounds each wind strength to the nearest
  quarter. Watch for steps in the silhouette as the camera turns.
  Mode 12 uses the same poses and [refits the four structures in
  place](lighting-tests.md#refitting-the-shared-poses) after a full
  build completes for that region and geometry generation.
  Leave inspection off for timing.
* `GpuCrashReport` (1) has the log say where the graphics card stopped when the game loses it.
  1 names the step of ours it was in, or that it was in none, and costs nothing that can be
  measured. 2 names the very draw or dispatch, the game's own too, and costs about 0.35 ms a
  frame in Kalm. 0 says nothing.
* Hair under our sun, lamps, AO and bounced light (RT and PT). For sunlight reaching skin
  and eyes through hair, each lock's opacity sets how much light passes. This is independent
  of `HairLayerLight`. For other rays and for sections without that opacity, `HairLayerLight`
  sets the share of light each layer passes, 0.6 by default. There, 0 makes each remaining
  strand card solid and 1 lets all light through.
  `HairBias` is where a ray leaves a strand, in centimetres toward the light, 0.3 by
  default and 12.75 at most. A larger value skips the hair next to it.
* `LampLog=1` writes a line for each lamp the game draws. `LampLog=2` adds the list at
  each cut, the game's view frame and the number of changed lamps. The extra probe
  updates use the low 16 bits of that frame to seed the first rotation when they
  start on the cut. `LampLog=3` also writes every frame's lamps and view to `DumpFolder`
  (`*.lamps`), which `build/lamps_replay.exe FOLDER` plays back through the kept list.
  Run `build/lamps_replay.exe --motion FOLDER` to check for lamps left behind a moving vehicle.
  Each shot gives the number of new and moved lamps, the peak number of undrawn lamps still
  emitting light (including fades), and the brightest of those at that moment.
* `BounceTest` (0) holds the light caches to an earlier build's ways for a whole session, a
  bit each (`SetBounceTest` in `src/indirect/probes.hpp`, `kKeepLastShot` in `src/addon/addon_state.hpp`):
  `128` keeps the last shot's light over a camera cut, `256` leaves the probes to their usual
  turns in a cut's first frame, `512` gives those round the people in the picture no updates
  of their own after it, `1024` has every ray that meets a character, a prop or a ride light
  it by rays of its own.
* `LocalShadowsSureLight` (0.05) is the light of a lamp that is worth a shadow ray in every
  frame, as a part of the picture's white. Where a lamp brings less its rays go out less often,
  one frame in eight at the least. 0 sends one from every pixel in every lamp's reach.
* Each scenery pixel traces its own samples. Older `SceneryPairs` entries in the INI have
  no effect. The [Kalm stability check](lighting-tests.md#sampling-noise-in-kalm) uses the
  capture override `pairs=1` to compare the earlier RT Performance shader with the current
  `pairs=0`. The diagnostic `pairs=2` places them on alternating squares.
* The memory budgets in the [shipped profile](../FF7RebirthRayTracing.ini)
  use MiB. They cover the main geometry buffers only. `SoupMB` (triangles) and
  `BlasMB` (acceleration structures) at 0 go by the card: 512 and 768 from 14 GB on,
  384 and 512 from 11 GB, else 256 and 384. At high render
  resolutions RR, lighting history and the game's textures also consume VRAM.
* A film step with `cuts=N` keeps only the first N frames after each camera cut.
  `tools/cut_film.py` uses it. In such a step `bounced` is `BouncedLight` in percent, `sun_scaled=0`
  path tracing without the fog regions' part in the sun, `hair_lets=0..100` the
  `HairLayerLight` percentage (same exception for sunlight on skin and eyes), `hair_start` the
  `HairBias` in hundredths of a centimetre and `skin_rays=0..3` the doublings of skin's samples.
  `hair_pairs` says who takes more than one ray to a lamp: 0 none, 1 eyes, hair
  and brows, 2 skin too, -1 as in play. With path tracing `blockers=3` shows the pixels
  lit as skin or hair (what is drawn on the skin white), 1 and 2 what stands before each
  pixel's strongest lamp.
* The day's light: `day=2` shows it alone, `day=3` all but it, -1 as in play. `eye` is how many times the
  day is raised for an eye used to the place, in percent (100 not at all, less than that dims it, -1 as in
  play: measured, 12 to 800). `eye_lamps` is how much of the lamps' bounced light is raised with it, in
  percent (0 none, the way before 2026-12-29).
* The sky under clouds: `sky_clouds=0` has every sky with a sun as bright as a clear one, the way before
  2026-12-29.
* The game's blurs and Ray Reconstruction: `blur_after=0` has the game's motion blur before it again, `blur_guide=0`
  leaves out the guide that tells it where the depth of field has blurred, both the way before 2026-12-29.
* The light that lamps are given beside their own ([the look](look.md), rule 2): `lamp_times` is how
  many times its own strength a lamp may have with it, in percent (100 none), `lamp_most` how many
  candelas, `lamp_nit` how many for each nit of the picture's white, in percent, `fire_times` how
  many times a lamp's light a fire has, in percent too (100 as a lamp), `candle_share` how much of a
  lamp's most a candle may give, in thousandths (1000 as a lamp), `lamp_gleam` how much of the light
  shows in what shines (100 all, 0 none). -1 as in play.
* The lamps found in the picture (the same rule): `found_times` is how many times what it shows a small one
  gives, in percent (0 none of them is a lamp, -1 as in play), `found_copies=0` does without the
  others of their kind that the camera has not seen.
* `mist=0` shows what mirrors have without the game's mist before it (1 as in play).
* What our scene lacks or has out of date: `sun_map=0` does without the game's shadow map of the
  whole level (buildings not seen yet then let the sun through), 2 asks it at every distance and 3 shows
  its shade alone in RT's sun pass. `ray_lift=0` starts every ray at the drawn surface, also where an
  older copy of ours stands before it. `sizes` is the least size on screen of the things the scene
  holds, in percent of the game's own rule (100 as in play, 0 everything there is room for).
* `pt_debug` in steps of 16777216 shows one light alone on every surface, with neither the
  direct light nor the reflections: 8 what the bounce cache holds there, 9 what a ray sees of
  the surface, 10 an even 300 nits, 12 none. A picture less 12, over 10 less 12, is in
  units of 300 nits. 2 to 4 show where the rays of the bounced light end, and 1 lights
  characters as before 2026-12-24.
* `rr_diag` leaves parts out of path tracing's light, as bits: 1 the sun, 2 the lamps, 4 the
  sky, 8 the light the probes hold.
* In a capture sequence, `path_traced` selects the renderer, `enabled` turns
  it on or off, and `gi`, `reflections`, `sun`, `local` and `ao` select RT
  passes. In `quality_mask` set bits 1 and 2 together for shadows, 4 for AO,
  8 for GI, 16 for reflections and 32 for PT. Use 0 for all Performance,
  31 for all RT Quality, or 32 for PT Quality.
* `capture_test` is a capture control. Use 2 to keep the game's reflections and
  4 for the local reflection capture alone,
  or 8 to use only the first diffuse ray in a rough reflection.
  Adding 16 or 32 limits these tests to alternate 64-pixel squares.
  Use 64 to disable the fast character lookup (RT only),
  128 to keep the game's direct lighting in PT, or 256 to omit the sun's and the
  sky's part of the bounced light. Use 512 to compare full dispatch against
  compacted reflection work, 1024 to retrace the primary hit for a reflection,
  2048 for the full probe update rate in Performance, or 4096 to run the
  separate GI and reflection passes when both RT effects are enabled.
  Add 1 to bypass the water contact fade across the whole view.
  Water normally shades ray hits with local material samples held in world
  space. Misses use the environment capture. For diagnostics choose one
  water mode. Use 8192 for the earlier mesh-indexed cache, 16384 for its
  coverage, 24576 to remove reflected light,
  32768 for the basic ray shading without local samples, 40960 for the
  previous depth-checked detail without local samples, 49152 to mark hits
  using local material, or 57344 to suspend learning while using recent
  samples. The debug displays still pass through the material. Use 16
  or 32 to restrict a comparison to alternate squares. Learning continues
  for the default squares, so use 57344 on its own to freeze. Cache choice
  affects learning across the whole view. Use 8192 and 16384 on their own.
  Return to zero after the test.
