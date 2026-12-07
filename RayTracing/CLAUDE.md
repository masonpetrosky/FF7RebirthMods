# FF7RebirthRayTracing

Our own ray-traced lighting for FINAL FANTASY VII REBIRTH, a ReShade add-on (started 2026-11-08). `docs/state.md`
says where the project stands and what is next: read it first, and update it at the end of every session, install
or build. `docs/plan.md` is the plan with every stage's checks and `docs/recon.md` the findings log; both are too
large to read whole, so search them for the part you need.

Write entries in plan.md and recon.md short: the result and the numbers that decide it first, in a few lines of
plain prose, with no bold and no per-run tables (a session's own folder in `captures\` holds those). Every later
reader pays for every line.

## Part of FF7RebirthMods

This folder is the ray tracing's part of FF7RebirthMods, with our other FF7 Rebirth mods (it joined on 2026-12-06
with its history, from the former private repository FF7RebirthRayTracing). The root CLAUDE.md covers the game:
folders, keys already taken, backups, RenderDoc. It builds against the repository's `..\third_party` (ReShade, Dear ImGui, DXC's DXIL hash; also the git-ignored DLSS
SDK and NVIDIA's RTXDI docs), and uses the game-wide tools in `..\tools` (`launch_rdc.ps1`,
`rdc.sh` and the `rdc_*.py` scripts, `noise_session.py`, `perf_session.py`) and reads the captures in `..\captures`
in place (several GB each; don't copy them). DLSS Ray Reconstruction runs in NPC Motion
(`..\NpcMotion\src\ray_reconstruction.cpp`), which this add-on feeds through its exports; `..\docs\one-addon.md`
lists them and is the plan to make the add-ons one.

## Layout

| Folder | What it is |
|---|---|
| `src/` | the add-on: `addon*.cpp` (ReShade events: `addon.cpp` the registration (its part's `Load` and `Unload`; `dll_main.cpp` the `DllMain`), settings, device, present and log; `addon_pipelines`, `addon_lists`, `addon_passes`; `addon_state.hpp` what they share), `capture_*.cpp` (the capture manager, `capture_manager.hpp`: its bookkeeping, the environment, the characters and props, the scenes and the check), the passes and their HLSL; `view_layout.h` holds the View offsets C++ and HLSL share |
| `tests/` | offline tests on the Kalm capture's dumps, one executable each; what they share: `gpu.hpp` (device, buffers, submissions, the failed checks), `textures.hpp` (every texture through one upload), the fake game's tables, draws and frames (`fake_game.hpp`, `fake_draws.hpp`, `fake_frames.hpp`: the frame loop of the tests of the whole capture) |
| `docs/` | plan and findings |
| `tools/` | this project's recon and analysis scripts (RenderDoc scripts run with `..\tools\rdc.sh`), `run_tests.sh`, `session_summary.py` |
| `FF7RebirthRayTracing.ini` | the settings installed next to the add-on; a session's installed copy also names its own `DumpFolder` (`captures\sessionNN`: each run of the game numbers its check images from 1), which this copy leaves empty |
| `captures/` | git-ignored: what the tools dump. The dumps' `manifest.txt` files name their data by absolute path: a move of the folder must rewrite them (done at the move into FF7RebirthMods, 2026-12-06; the tests that read them crash on a missing file) |

## Build and test

`.\build.ps1` builds the add-on and every test into `build\`. `tools/run_tests.sh` runs all the offline tests and
prints each one's verdict (outputs in `build\test_output\`); `tools/run_tests.sh --gbv` runs them under GPU-based
validation, which every change passes before it is committed. `tools/test_baseline.py save` keeps a passing run as the
baseline of its mode (with or without `--gbv`: the frame counts differ) and `diff` compares the next run of that mode
with it, test by test, the measured times aside: a change that should not move a number shows that it did not.
Two lines vary run to run, as the bounce cache's table fills in whatever order the GPU runs it: probes' "RR form's
ambient light with the bounce cache", by 0.001 at a percentile (build 55: -0.064 and -0.065 from the same binary), and
its "with build 61's rule" line's tiles' light, by a few hundredths of a percent (build 64, 2026-12-06: 0.91%, 0.89%
and 0.88% apart across the stretch from the same binary).
The offline tests time our passes on the GPU: never run them, or any timing, with the game running (session 80: 21.8
ms where 3.1 is right). `tools/no_game.sh` makes the test scripts refuse while it runs; close the game first (below).
Kalm's main view draws its environment in nine chains; `tests/kalm_scene.hpp` replays one (groups 12-13, a third of
the view's surfaces) unless given the others (`more_surveys`, `tools/export_chains_f8775.sh`), with the add-on's own
instance cap (the tests' smaller one once dropped most of the view without a word). A measure of the light over the
view needs the whole of it: `probes_test --more-chains` (as `tools/run_tests.sh` runs it) holds 97.7% of the view's
pixels within 1% of the game's depth, and checks the light on the pixels it holds.
A second whole view, the cruise ship's market (capture 7739, its deck and white lines at sunset): `tools/dump_f7739.sh`
dumps it and gives its run line, `tools/export_chains_f7739.sh` makes its chains; `probes_test` runs on it as on Kalm
(its checks' bounds are Kalm's: read its numbers against build to build, not its PASS). `probes_test --light-only
<prefix>` writes the converged probes' light and buffers, and `--above` traces our environment on a world grid, for
taking a pixel's light apart probe by probe (docs/recon.md, "The deck's teeth offline").
The game's lamps (stage 5): `tools/rdc_lights.py` dumps each light draw's uniforms and shaders into
`captures/lights_f<frame>` (Kalm 8775, the market 7739); `lamps_test` reads them, and `probes_test --lamps
captures/lights_f8775` runs the lamps' light checks (not in `run_tests.sh` while they fail; docs/plan.md, "Lamps").
The game's direct light ours (stage 7, build 66): `tools/direct_light.py <capture>` is its light shaders in numpy
against its light draws (9367, the bar 8760, Kalm 8775; `--what sun`), `local_shadow_test --direct` the HLSL
(`src/direct_light.hlsli`) on 9367, `direct_light.py 9367 --hlsl` the two against each other; `run_tests.sh` runs both.
Ray Reconstruction offline (docs/plan.md, "Ray Reconstruction offline"): what the player sees of our light, without
the game. `probes_test --rr-frames <folder> <frames> --rr-upscaler <upscaler input> [--emissive <pre-lamp SceneColor>]`
(through `tools/run_f9367.sh` or `run_f8760.sh`, the capture's lamps given as usual) writes RR's colour a frame as the
add-on makes it with the installed settings (the capture's upscaler input plus our composite's change) and our specular
hit distance; `../build/NpcMotion/rr_frames.exe` runs NPC Motion's own RR code on them as the game
calls it (`--frames-dir`, or `--color` for one frame, e.g. the game's own; the View, depth and G-buffer from the
capture's composite dumps; `--save` the 4K outputs); `tools/rr_compare.py` measures an output against its input (the
view, away from edges, 64 px tiles, a box, its metal's contrast; `--png`). The inputs: 9367's upscaler input is
`captures/upscaler_f9367/24748_2354.bin` (TAA's InputSceneColor; its pre-lamp SceneColor
`captures/lampunits_f9367/target_21783_before.bin`), the bar's (8760) `captures/upscaler_f8760/36949_8848.bin`
(`captures/lampunits_f8760/target_30997_before.bin`); the View `eid_24334` / `eid_36165` of `captures/composite_f*`,
depth tex2268 / tex3015, G-buffer A, B there (tex2293, tex2298 / tex3040, tex3045) and C in the second dispatch
(`eid_24365` tex2295 / `eid_36196` tex3042). The camera is still (motion vectors 0, the capture's jitter every frame
and as the last frame's).
Indoors give the sky as the game has it (`--sky`, the installed ini's `LastSky`: the bar 1555.6 928.1 814.6, 9367 991.9
588.5 501.5): with nothing to fit, the sky's fit seeds 4100/4600/6400 nits and made the bar 1.76x the game's. The run
writes `<folder>/characters.bin` too (a byte a pixel, 1 on the characters and props). `--rr-fake-motion` binds motion
vectors, every pixel moving on its own, a schedule of pixels and frames (e.g. `6:16,0:48`, moving then still: the
glossy parts' held form, builds 58-59; a line a written frame of their own motion and form, as the add-on's
`GlossyMotionLog` writes). Two runs of the same binary and arguments differ by about 0.0005 a pixel's
luminance over the whole frame (the bounce cache's table fills in whatever order the GPU runs it): compare runs by
their numbers, not their bytes.

## Working on the game

Same rules as the root CLAUDE.md: the game locks loaded add-ons, so files in its Win64 folder change only with the game
closed and a backup in `..\..\..\Backups\FF7Rebirth\YYYY-MM-DD-before-<change>\`. The sessions are mine to drive (the
user, 2026-12-06: "You don't have to ask me to close the game. You're driving this now."): close the game when a step
needs it closed, install the test build, start the game, load in and go to the spot, run the session, all without
asking; say in the reply what was done. When no in-game step is left, close the game I started myself; never tell the
user to close it (the user, 2026-12-06: "Don't tell me to close the game. If you want it closed, close it yourself."). Never fight the user for the front window: bring the game in front once
before a session's input and report what fell in a stretch it was behind (`tools/capture_run.py`). See the game
with one-frame ffmpeg grabs and press its keys with `..\tools\perf_session.py`'s `tap`, never with
computer use: while computer use is on the Claude app takes any Esc, a script's too, as its Stop, which ended the
session three times on 2026-12-06 and came back with Remote Control off (`tap` refuses Esc while a Claude window is
topmost). Check the keys already taken before adding one. `tools/session_summary.py` reads a
session's ReShade.log, one line per log window (passes, checks, scenes, GPU and CPU time).
Judge a cost by the whole frame, not by our own passes' timer alone (the user, 2026-12-05: "start looking at total
frame rate instead of ray tracing frame rate"): `..\tools\perf_session.py` at the spot (PresentMon's
frame time, GPU busy and CPU busy, each of our effects switched to the game's in turn) says what limits the frame and
what a change gives in frames a second; `tools/step_costs.py` then says which of our passes it came from (with
`--presentmon`, PresentMon's frame and GPU busy a capture step, as session 88 ran it), and `tools/step_pictures.py`
whether a step changed the picture beyond the base frames' own floor. The game's
own passes count too: where ours replace an effect, the game's version of it may still run in full underneath.
Test offline whatever can be, Ray Reconstruction included (the user, 2026-12-05: "quite important to be able to test
accurately without running the game"): a look the game shows is first reproduced on a capture, then fixed and judged
there, and the game confirms it (docs/plan.md, "Ray Reconstruction offline").
In game, judge from recordings, not the user's eye: the capturer's stills, `orbit_session.py` takes, the
log (e.g. `GlossyMotionLog`) and their numbers say whether a build does what it should (the user, 2026-12-06: "you
shouldn't need my A/B for anything"). Their part in a session is loading in and letting go of the controls; no
A/B for them to play and watch.
Before tuning a path for pixels the game shows wrong, check in game that those pixels take it: the RR form's views
(F24, the character pixels white) and the depth check images show what our scene holds there. Builds 40 and 41 tuned
the characters' path for faces that were not in our scene at all (session 76): a capture without `casters.txt` (8760)
takes every section as a caster offline, so its tests hold sections the game's non-caster rules leave out in game.
