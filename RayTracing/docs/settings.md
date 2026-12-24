# Ray tracing and path tracing settings

Use ReShade's **Add-ons → FF7 Rebirth Mods → Ray Tracing and Path Tracing** panel.
Picking either mode switches off the other. Uncheck the active mode to use game
lighting. The panel saves your selections in `[FF7RebirthRayTracing]` in the
combined INI. F2 suspends or resumes the chosen mode for this session only.
Ray Reconstruction (RR) stays active. See [installation](../../Combined/INSTALL.txt)
and [the default profile](../FF7RebirthRayTracing.ini).

| Setting | Default | Meaning |
| --- | --- | --- |
| `Enabled` | 1 | Turn the selected mode on at startup. 0 keeps both off. |
| `LightingMode` | 1 | 1 for ray tracing (RT), 2 for path tracing (PT) |
| `RtGi`, `RtReflections` | 0 | Two independent RT effects. Reflections include water. |
| `SunShadows`, `LocalShadows` | 1 | The Shadows switch sets both. An older split is kept until you change it. |
| `RtAo` | 1 | RT ambient occlusion. With this off, the game provides AO even with GI on. |
| `GiQuality`, `ReflectionQuality`, `ShadowQuality`, `AoQuality` | 0 | 0 for Performance, 1 for Quality, independently for each RT effect |
| `PathQuality` | 0 | Same two presets for the whole path tracer |
| `AoRadius`, `AoStrength` | 90, 0.80 | AO radius in centimetres and its strength. Available under **AO settings**. |
| `ShowState` | 0 | Show lighting status during play |
| `ToggleKey` | 113 | F2. Set 0 to disable. |

PT stores the RT switches and presets without using them. It traces the game's
sun and local lights and jointly samples diffuse and specular paths. No extra
light is attached to the camera or player. Both renderers use RR. The game's
baked irradiance sets the local level for traced diffuse corrections.

## Picking a preset

GI uses one diffuse sample on scenery, clothing and hair in Performance
and two in Quality. Skin and eyes receive two or four samples. A camera
cut doubles character samples for the first two frames while RR builds
its history. Shadows and AO use one sample per pixel in Performance
and two in Quality. Both reflection presets trace
moving objects and water. The Quality preset spends extra samples on glossy
surfaces. Both modes preserve part of the room reflection on broad glossy surfaces and metal.
The same treatment keeps a weapon's sheen and the pattern on metal inlays.
A sharp mirror takes the whole ray. On water, a ray hitting a visible
surface can reuse its lit detail after a depth check. Off-screen hits use
the traced colour. A miss keeps the game's reflection.

Path tracing replaces the separate RT passes. Performance starts with one
diffuse sample on scenery. Quality uses four, handles more glossy surfaces
separately and improves direct highlights. Both use the same character
sample counts as their corresponding GI preset. The presets keep the same exposure
and light sources. Start with Performance and use the game camera to judge a
change on a surface where it matters. F2 also works in path tracing.

When you load an interior, the renderer measures the room directly from
the game's indirect light. Once enough rays reach the sky, it fits an
outdoor sky as well. Even after that, the room's bake limits stray sunlight
on secondary rays. This keeps a gap in the geometry from turning a cave
wall into a daylight source. The game supplies lighting during startup
and when the captured scene fails its depth check. Turn on **Show lighting
status** for diagnosis.

## Developer controls

The legacy `Gi`, `GiOn`, `Reflections` and `PathTraced` switches no longer
choose a renderer. Leave `ExperimentalLighting` and `ShowDebugState` off for
play. Turning both on enables raw developer paths with different lighting.
See the [key registry](../../docs/keys.md) and the [0.2.0 developer
reference](archive/settings-20261220.md) for historical names.

* Keep `Capture=1` to build the ray tracing scene. This does not record a film.
  Both player modes require RR and keep the game's fallback passes available.
* `LogSeconds` sets the reporting interval in seconds, at least 1. The default
  is 10. `GpuCrashReport=1` adds breadcrumbs for GPU fault diagnosis.
* The memory budgets in the [shipped profile](../FF7RebirthRayTracing.ini)
  use MiB. They cover the main geometry buffers only. At high render
  resolutions RR, lighting history and the game's textures also consume VRAM.
* In a capture sequence, `path_traced` selects the renderer, `enabled` turns
  it on or off, and `gi`, `reflections`, `sun`, `local` and `ao` select RT
  passes. In `quality_mask` set bits 1 and 2 together for shadows, 4 for AO,
  8 for GI, 16 for reflections and 32 for PT. Use 0 for all Performance,
  31 for all RT Quality, or 32 for PT Quality.
* `bake_test` is a capture control. Use 1 to keep the original diffuse input,
  2 to keep the game's reflections, 3 for both, 4 for the local reflection
  capture, 6 to omit the metal correction, and 8 to mark the direction
  of the GI correction. Adding 16 or 32 selects alternate 64-pixel squares
  for those comparisons. Use 64 to disable the fast character lookup, 128
  to keep the game's direct lighting in PT, or 256 to omit only the indirect
  contribution from the sun. Use 512 to compare full dispatch against
  compacted reflection work, 1024 to retrace the primary hit for a reflection,
  2048 for the full probe update rate in Performance, or 4096 to run the
  separate GI and reflection passes when both RT effects are enabled.
  For water use 8192 to ignore scene colour at traced hits, 16384 for
  the depth match display or 32768 to raise the maximum visible share
  to 63/64. The 16 and 32 tile flags apply to the two comparisons.
  Return to zero after the test.
