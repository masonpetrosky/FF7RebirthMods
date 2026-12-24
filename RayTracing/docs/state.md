# Rebirth lighting status

## Combined 0.3.0 · 2026-12-24

Private candidate. Use [installation and removal](../../Combined/INSTALL.txt)
and [the current settings](settings.md). The [0.2.0 snapshot](archive/state-20261220.md)
records the previous shadows and AO build. Nexus 2627 still has the old experimental renderer.

### Player controls

Open the ReShade Add-ons tab with **M2 (Home)** and expand FF7 Rebirth Mods.
The two checkboxes select one mode at a time. Uncheck the active one
to turn both off. Changes in this panel persist. **F2** changes the
selection's on/off state for this session. It keeps Ray Reconstruction
(RR) active. **Show lighting status** reports the current mode and any
fallback over the game.

- **Ray tracing** enables four switches. Start with shadows and ambient
  occlusion (AO) at Performance. Global illumination (GI) and reflections
  are independent, including when the other two effects are off. Set
  Performance or Quality on each. With no effect selected the game lights
  the scene.
- **Path tracing** uses one preset for direct light, GI and reflections.
  It remembers all the RT settings while disabling those controls.
  Quality spends extra rays on diffuse light, reflected detail and direct
  highlights.

Use NVIDIA DLSS. The renderer relies on the NPC Motion part for RR and
on DXR 1.1. Keep all the installed game's Streamline files. The fallback
uses the game's lighting when RR is unavailable. Leave
`ExperimentalLighting=0`. The player modes do not require any
of the old experiment switches.

### What runs

The game's baked lighting sets brightness and colour separately at each
surface. A black bake stays black. Diffuse GI can change that surface's
indirect brightness by −18% to +55% in RT or −25% to +75% in PT. On skin
the bounds are about −7% to +22% and −10% to +30%. These are input limits
before material shading. Shadows, direct light and reflections can change
the final picture by more. The debug capture can isolate each component.

Sharp reflections see the traced scene, including geometry outside the
image. A rougher lobe keeps more of the room's reflection capture.
A water hit at a matching visible depth uses its shaded colour. Rays can
also reach surfaces off screen. A miss keeps the game's water shading.

The scene uses the game's streaming groups, characters, foliage masks,
materials and opaque LocalVF meshlets. ReShade API 21 builds the top level
on the command list being recorded. Geometry capture and bottom-level work
use native D3D12. A recent successful composite must arm direct lighting
before PT can suppress a game light. Lamp direction and angular emission
come from the game. There is no light attached to the player.

Read [lighting tests](lighting-tests.md) for the scenes, experiments
and measurements behind these choices and [the renderer map](map.md) for
the callbacks and tests.

### Paused December 24 at the user's request

The private build installed for testing is Combined 0.3.0, stamped
`f896a31+` before the checkpoint commit. Its SHA-256 starts with
`5AB7BA21D56C`. Keep it private. The personal INI is still the earlier
shadows and AO profile with 150 cm radius. The new package default
is 90 cm. No final ZIP has been made. To revert with the game closed
follow `Backups/FF7Rebirth/2026-12-23-before-guided-lighting/UNDO.txt`
under Documents. The original INI, add-on and reference hashes are there.

All 81 RT states, both PT presets and the disabled controls passed in
Kalm. The fresh capture set passed 51/51. See [test notes](lighting-tests.md)
for the legacy suite's 32 missing-input failures and remaining visual
differences. The final Chapter 12 approach covered cuts 4–26 without
a broad flash. RT Performance covered 5,784 consecutive frames, PT
Performance 5,945 and PT Quality 5,145. All had 63/63 river prefabs.
Across 18 measurable cuts in each, the maximum absolute first-frame
steps were 0.0214, 0.0318 and 0.0599 stops respectively. Two loading frames
had tied wall timestamps in RT. The corrected check uses QPC for order.
Rechecking `enter-bi-rt` with `--check-streaming --approach` passed.

#### Where to resume

Under local `captures/guided-rt`, keep the six fresh capture inputs
and exports, the review pictures, logs and benchmark outputs. The first
rotation of `tools/bench_lighting.py` finished in order game, default,
rt, pt, rtq, ptq. Suffix q means `--quality`. These are single runs on
the Chapter 12 flight at 4K HDR with DLSS Performance, RR Auto and
Frame Generation off. Game lighting still uses RR.

| Mode | First run FPS | p99 frame time (ms) |
| --- | ---: | ---: |
| Game | 99.85 | 13.59 |
| Default shadows and AO | 74.13 | 19.77 |
| All RT Performance | 53.06 | 27.00 |
| PT Performance | 54.80 | 25.85 |
| All RT Quality | 42.13 | 34.23 |
| PT Quality | 47.43 | 29.81 |

Rotation 2 completed PT Quality at 46.77 FPS. Resume with rtq,
pt, rt, default, game and run
rotation 3 in order rtq, default, ptq, game, rt, pt. Use a new output
folder per run. See local `flight-summary.py`. Report three-run medians
and review slow frames. Finish the package and smoke-test the stamped
build, UI, save hashes and personal settings before calling it ready.
Keep the user's 237 FPS cap and crash diagnostics. Update the private
Projects index on final install. Retire only redundant scratch recordings
after the checks. No complete playthrough, lower VRAM test or Frame
Generation validation of this candidate yet.
