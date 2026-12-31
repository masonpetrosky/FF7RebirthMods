# RayTracing Code & Tool Map

## Rendering callbacks

`src/addon/screen_session.hpp` owns the screen pass, lamp slots and their device lock.
`ProfileState` in `src/addon/lighting_profile.hpp` keeps requested changes separate from
the active lighting snapshot until present. Mask and albedo capture share request validation,
claim rollback and completion in `src/capture/game_survey.hlsl`.

## Recording and retirement

The [list callbacks](../src/addon/addon_passes_env.cpp) bracket native queue submission.
[AtExecute](../src/capture/capture_submission.cpp) fills scene tables before execution.
`FinishExecute` publishes the staged mask and UV copies and queues the recording for a fence.
[AtPresent](../src/capture/capture_manager.cpp) defers dependent work during that interval.
A failed signal leaves the records queued. Only reset of unsubmitted work or confirmed
completion releases [the slot](../src/capture/capture_slots.hpp) and its staging pages.

| Resource | Where to follow ownership | Offline check |
|---|---|---|
| Scene tables and prop UVs | [Planning and reset](../src/capture/capture_submission.cpp) | [Discarded draw lists](../tests/prop_masks_test.cpp) |
| Submission failures | [Queue and list recovery](../src/capture/capture_submission.cpp) and [present](../src/capture/capture_manager.cpp) | [Two queues, scene build and device reset](../tests/submission_failures.cpp) in `frame_capture_test` |
| Capture failures | [Recorder](../src/gpu/frame_capture.cpp) | [Recorder recovery](../tests/recorder_failures.cpp) in `frame_capture_test` |
| Scene feedback and direct draws | [Fit predicates and readback](../src/geometry/scene_fit.cpp) | `fit_seen_test.exe --part fit --gbv` tests late submission, reset, wrap and a missing composite |
| Water read after scene submission | [Upload generations](../src/capture/capture_manager.cpp) | `manager_test.exe --upload-lifetime` exercises two device-state cycles without the Kalm captures |
| Probe constants and lamps | [View bindings](../src/indirect/probes.hpp) and [composite](../src/addon/addon_passes_gi.cpp) | [Direct history](../tests/direct_history.hpp) |
| Sky, lamp and fit readbacks | [Completion markers](../../common/gpu_markers.hpp) | [Visible sky](../tests/shown_sky_checks.hpp) |
| Capture frames and metadata | [Recorder and writer](../src/gpu/frame_capture.cpp) | [Capture sequence tests](../tests/frame_capture_test.cpp) |

With the game closed, run `./build/manager_test.exe --upload-lifetime` from the RayTracing
directory for a capture-free check of upload generations, submission, a water consumer
that outlives its producer and repeated initialization and shutdown.

A marker written by a discarded command list never completes. Its slot stays occupied until
teardown. For new work that must recover capacity on reset, use the submission records above.

## Bounce points

`src/indirect/point_proposals.hlsli` ranks complete hits for static and moving cells.
The synthetic cases in `tests/point_proposals.hlsl` run in `fit_seen_test`.

## Draw planning

In [capture_draw_planning.cpp](../src/capture/capture_draw_planning.cpp), `GroupDraws` assigns records to
items and `PlanCharacters` identifies character shapes and pending builds. `ScheduleCharacters`
and `ScheduleSections` spend the same frame budget, in that order. [RecordDraws](../src/capture/capture_draws.cpp) compacts
accepted items before binding geometry pointers and recording commands. The [priority and budget
rules](../src/capture/rebuild_order.hpp) live in `FrameBuildSchedule`, which also tracks lighting and prefab reservations across lists. The rules have [CPU tests](../tests/capture_state_test.cpp).

Sorting only orders one list. Changed characters and sections that exhaust either the triangle
or build-count budget request the next frame’s first build. Equal numeric keys in the two tables remain distinct. Waiting keys rotate,
and a reserved frame always gives way to an ordinary frame. Other lists may still reuse
or refit existing geometry. An absent owner costs at most one frame of new builds.

## Probe shader and device settings

[Scene memory](../src/capture/scene_memory.hpp) resolves automatic budgets from each new adapter and the original INI settings.
The [probe shader](../src/indirect/probes.hlsl) selects kernels by pass. Larger implementations live in [blend](../src/indirect/probes_blend.hlsli), [eye](../src/indirect/probes_eye.hlsli), [pixel](../src/indirect/probes_pixel.hlsli), [extra](../src/indirect/probes_extra.hlsli), [moving](../src/indirect/probes_moving.hlsli), [bounce](../src/indirect/probes_bounce.hlsli).

[Probe bindings](../src/indirect/probes_common.hlsli) include the following sections in dependency order.

| Section | Responsibility |
|---|---|
| [Diagnostics](../src/indirect/probe_diagnostics.hlsli) | Wave counters, lamp changes and update flags |
| [Storage](../src/indirect/probe_storage.hlsli) | Light packing, state and map interpolation |
| [Cascades](../src/indirect/probe_cascades.hlsli) | Visibility, weights and irradiance lookups |
| [Sampling](../src/indirect/probe_sampling.hlsli) | Directions, history and update selection |
| [Ray helpers](../src/indirect/probe_ray_helpers.hlsli) | Origins, visibility and hit bias |
| [Cached gather](../src/indirect/probe_cached_gather.hlsli) | Cached static lighting and metallic continuation |
| [Gather](../src/indirect/probe_gather.hlsli) | Moving hits and multi-bounce ray evaluation |

## Source directories

Use paths relative to `src/` for C++ and HLSL includes. Test shaders can also include files through
`../src/`. CMake tracks transitive shader dependencies from the same include root.

| Directory | Responsibility |
|---|---|
| [addon](../src/addon/) | ReShade events, lifetime, settings, pass routing and diagnostics |
| [capture](../src/capture/) | Surveys, allocations, generation scheduling, command recording and readback |
| [geometry](../src/geometry/) | Mesh and character draws, surface marks, visibility and wind |
| [gpu](../src/gpu/) | D3D12 utilities, acceleration structures, frame capture, timing and crash reporting |
| [lighting](../src/lighting/) | Shared materials, sampling, ray helpers and light models |
| [lamps](../src/lamps/) | Lamp selection, copies, discovery, patterns and GPU grids |
| [direct](../src/direct/) | Direct light, ambient occlusion, local and sun shadows |
| [indirect](../src/indirect/) | Bounced light, probes, cache and path tracing |
| [atmosphere](../src/atmosphere/) | Sky, mist and scene transitions |
| [reconstruction](../src/reconstruction/) | Subsurface and blur guides, motion blur |
| [water](../src/water/) | Reflections, water materials and projected detail |

## Runtime ownership

The capture API and present loop live in `src/capture/capture_manager.cpp`. Follow resource creation and teardown in
`src/capture/capture_resources.cpp`, deferred reuse in `src/capture/capture_allocation.cpp`, list submission and draw retention
in `src/capture/capture_submission.cpp`, and timings, DRED and reporting in `src/capture/capture_diagnostics.cpp`.

| Responsibility | Entry point |
|---|---|
| Device selection, frame dispatch and callback registration | `src/addon/addon.cpp` |
| Worker startup, join and device teardown | `src/addon/device_startup.hpp`, exercised by `tests/device_startup_test.cpp` |
| Lighting hooks | `src/addon/addon_passes_lights.cpp` routes draws. `src/addon/light_pass_internal.hpp` defines the shared interface. `src/addon/addon_light_scene.cpp` prepares the scene and saves graphics bindings. `src/addon/addon_passes_local.cpp` selects and clips local lights. |
| Cross-pass history | [Guide requests and water inputs](../src/addon/pass_history.hpp) expire with the device. The lamp hook owns lamp lists. The guide hook owns subsurface requests. The GI pass owns camera, sky, mist and water history. Diagnostics consume snapshots and own pass error strings. |
| Command-list state | [Bindings](../src/addon/addon_bindings.hpp) defines pipeline classification, root arguments and draw data. Recording callbacks use it through [pass helpers](../src/addon/addon_passes_internal.hpp). |
| Pipeline registration, water compilation and handle reuse | [Registry](../src/addon/pipeline_registry.hpp) owned by [pipeline callbacks](../src/addon/addon_pipelines.cpp). [Command lists](../src/addon/addon_lists.cpp) keep copies until the registry generation changes. |
| Caster membership | [ShadowCasters](../src/addon/shadow_casters.hpp) lives in the draw pass. Device shutdown clears its address cache. |
| Capture records | [Environment groups](../src/capture/capture_groups.hpp) track geometry generations. [Submission slots](../src/capture/capture_slots.hpp) own the work and readbacks for each queue submission. |
| Delayed scene judgements | [Scene history](../src/capture/capture_history.hpp) matches GPU results by serial and tracks base surveys, watches and camera cuts. [Scene fit](../src/geometry/scene_fit.cpp) keeps unread live results in recording order. List reset cancels only unsubmitted copies. Device shutdown resets the entire history. [Capture state tests](../tests/capture_state_test.cpp) exercise delayed reads, layout reuse and resets. |
| Reconstruction guides | Subsurface, blur and pre-blur color use independent producer and consumer completion markers. Descriptor allocation skips slots still referenced by outstanding lists. Older borrowing clients retain the first texture until shutdown and lose the guide after a resize. |
| Probe pixel lists | [Probe passes](../src/indirect/probes.cpp) pin the current buffer per recording. [GPU completion markers](../../common/gpu_markers.hpp) retire each use independently. A resize only changes future bindings. Unsubmitted lists retain their slots until device teardown. If all eight slots are occupied or the marker is unavailable, recording returns false. |
| Direct light, water and reflection resizes | [Direct lighting](../src/direct/direct_light.cpp) reserves one of 16 slots before suppressing draws. A slot holds the output generation and its constant and remap offsets. The fit predicate for direct draws includes a fallback word in the reserved probe bank. The game draw runs unless the composite commits its replacement before submission. [Fit tests](../tests/fit_seen_test.cpp) exercise that decision, discarded lists, unread feedback and parallel view bindings. Water and reflections use [ResourcePool](../../common/gpu_markers.hpp). Water has 64 tickets and checks all outstanding tickets before reusing any of its 16 descriptor pairs. Reflection buffers have 32 tickets and the output rows and hit texture have 16. Exhaustion skips the affected work. |
| Reflection handoff | [Reflection resolve](../src/water/reflections.cpp) publishes the hit texture under the output lock. [Ray Reconstruction](../../NpcMotion/src/ray_reconstruction.cpp) acquires its own COM reference and releases it on the consumer's marker. The older borrowing export serves one texture generation until shutdown. |
| Deferred buffer reuse | [Allocator](../src/capture/capture_allocation.hpp) receives the current frame and sorted pending frames. Group eviction stays in the manager. |
| Recording counters | [Counter views](../src/addon/addon_counters.hpp) expose read-only totals. Each producer holds its own writable instance and skip reasons. |
| Lighting diagnostics | [Lighting activity](../src/addon/lighting_activity.hpp) holds the current device’s sun and pass timestamps. `ResetLightPasses` releases the cached sun buffer and clears lamp and shadow state on teardown. The GI pass drains probe health once per log window through `TakeHealthWindow`. |
| CPU-only renderer checks | [Capture state tests](../tests/capture_state_test.cpp) and [device startup tests](../tests/device_startup_test.cpp). Linux runs `tools/test_state.sh`. |
| Runtime configuration and initialization | `src/addon/addon_runtime.hpp`, `src/addon/addon_settings.cpp` |
| Capture sequence overrides | `src/addon/capture_toggles.cpp` |
| Per-frame measurements, reporting and diagnostic file queue | `src/addon/addon_diagnostics.cpp`, `src/gpu/file_writer.hpp` |
| Offline regression inventory | `tools/gpu_cases.txt` and [fixture policy](../../docs/development.md#offline-lighting) |
| Probe sampling and cuts | `tools/cut_angles.py` selects ray rotations, `tools/cut_light.py` finds light changes in cut recordings. |
| Historical water experiments | `tools/archive/ocean_trial.py` emits the trial source from revision `aada8bb`. |


Quick lookup for `RayTracing/src/` and active `RayTracing/tools/` scripts. Paths are validated by `../tools/check_contracts.py`.

For player controls start with [settings](settings.md). The [lighting tests](lighting-tests.md) cover the comparison runs. Use `tools/lighting_compare.py` for still views and `tools/rdc/replay_ambient.py`, `tools/rdc/replay_lamps.py`, `tools/rdc/replay_scene.py` and `tools/rdc/replay_streaming.py` for fresh captures. `tools/rdc/replay_capture_set.py` runs the December 23 suite on those exports.

## Renderer interfaces and shader includes

| Subsystem | Files |
|---|---|
| Geometry and capture | `src/gpu/accel.hpp`, `src/capture/capture.hpp`, `src/capture/survey.hpp`, `src/geometry/mesh_views.hpp`, `src/capture/rebuild_order.hpp` |
| Pipeline and dispatch | `src/gpu/compute.hpp`, `src/geometry/draws.hpp`, `src/geometry/draw_pipelines.hpp`, `src/gpu/dxil_names.hpp`, `src/capture/game_passes.hpp` |
| Wind probes and poses | `src/geometry/wind_probe.hpp`, `src/geometry/wind_probe.hlsl`, `src/geometry/wind_pose.hpp`, `src/geometry/wind_pose.hlsl`, `src/geometry/wind_fade.hlsli` |
| Lamp patterns and sampling | `src/lamps/lamp_pattern.h`, `src/lamps/lamp_pattern.hlsl`, `src/lamps/lamp_pattern.hlsli`, `src/lighting/light_origin.hlsli`, `src/lighting/sobol.hlsli` |
| Water material and history | `src/water/water_indirect.hpp`, `src/water/water_learn.hlsl`, `src/water/water_material.hlsli`, `src/water/water_update.hlsli` |
| Windows version metadata | `src/addon/version.rc.in` |

## Pass & Subsystem Map

Only the active column accepts `--only` names. Run `bash tools/run_tests.sh --list` from RayTracing
for the [current inventory](../tools/gpu_cases.txt). The adjacent column preserves historical names,
test sources and standalone programs. See [archived comparisons](lighting-tests.md#archived-regression-counterparts)
for replacements and limitations.

| Subsystem | Hook / Entry | C++ Runner (`src/`) | HLSL / Shared (`src/`) | Active cases (`--only`) | Historical and standalone references | Key INI Settings |
|---|---|---|---|---|---|---|
| Environment capture | `src/addon/addon_passes_env.cpp` (`AtChainDispatch`, `AtBaseDispatch`, `AtShadowMeshDispatch`, `AtMaskedDispatch`, `AtAlbedoDispatch`) | `src/capture/capture_manager.hpp`, `src/capture/capture_manager.cpp`, `src/capture/capture_generations.cpp` (allocation), `src/capture/capture_rebuilds.cpp` (scheduling), `src/capture/capture_environment.cpp` (command recording), `src/capture/capture_readback.cpp` (completed work), `src/capture/capture_fit.cpp` (visibility and camera cuts), `src/capture/capture_internal.hpp`, `src/capture/cut_history.hpp`, `src/capture/decode_batches.hpp`, `src/capture/capture.cpp`, `src/capture/survey.cpp`, `src/capture/game_passes.cpp`, `src/gpu/accel.cpp` | `src/capture/game_survey.hlsl`, `src/capture/capture_cut.hlsl`, `src/capture/capture_decode.hlsl`, `src/capture/decode_core.hlsli`, `src/capture/soup_map.hlsli` (where a group's triangles lie, in up to eight pieces: `TakeSoup`), `src/capture/mesh_records.hlsl`, `src/capture/group_instances.hlsl` with `src/capture/group_instances.h` (which control points a scene holds, by the game's own size rule and the room there is) | `cut_generated`, `decode_generated`, `flat_table` | `survey`, `masks`, `cut`, `cut_flat`, `decode`, `rt`, `pass`, `manager`, `masked_scene`, `masked_scene_lists`, `flat_group`, `shadow_group`, `keep`, `albedo`; `environment_test` (by `tools/rdc/replay_scene.py`), `compact_test` (by `tools/rdc/replay_capture_set.py`: structures copied into the room they take, `RecordCompaction`, and triangles in pieces) | `Capture`, `CopiesMB`, `WorkMB`, `SoupMB`, `BlasMB`, `MaskSlots`, `AlbedoTiles`, `SurveyEvery`, `RebuildFrames`, `MaxRebuilding`, `CoarsenFrames` (a cut that is only coarser is taken late) |
| Characters & props | `src/addon/addon_passes_draws.cpp` (`OnDraw`, `OnDrawIndexed`, `NoteCaster`) | `src/capture/capture_draws.cpp`, `src/capture/capture_meshlets.cpp`, `src/capture/capture_scene.cpp`, `src/geometry/draws.cpp`, `src/geometry/draw_pipelines.cpp`, `src/gpu/flat_table.hpp` | `src/geometry/draw_geometry.hlsl` (`StageUvs`: the UVs a cut-out prop's vertex shader fetches by itself; `kSplit`: clothes parted into whole and torn triangles), `src/geometry/draw_meshlets.hlsl`, `src/geometry/meshlet_layout.h`, `src/geometry/scene_gather.hlsl`, `src/geometry/section_albedo.hlsl`, `src/geometry/section_albedo.hlsli`, `src/geometry/learned_albedo.hlsli`, `src/direct/depth_check.hlsl` | `meshlet_props`, `prop_masks`, `prop_masks_f19959`, `strands`, `draw_pipelines`, `flat_table` | `draws`, `meshlet_props`, `prop_masks`, `prop_masks_f19959`, `strands` (`tests/cut_outs.hpp`: what the two share; which skinned meshes are bodies), `draw_pipelines`, `flat_table`, `manager` | `CharacterRebuildFrames`, `AlbedoSections`, `FaceShadows` |
| Scene Fit & View | `src/addon/addon_passes_env.cpp` (`JudgeFit`, `MarkPixels`), `src/addon/addon_passes_gi.cpp` (`FramesSinceCut`, `CameraJumped`: camera cuts), `src/addon/addon_passes_lights.cpp` | `src/geometry/scene_fit.cpp`, `src/geometry/scene_fit.hpp`, `src/gpu/view_layout.h` | `src/geometry/scene_fit.hlsl`, `src/lighting/scene_rays.hlsli` (`TraceSceneAsSeen`: a camera ray as the game shows along it), `src/gpu/view_point.hlsli` (a pixel's surface point), `src/geometry/body_marks.hlsl` with `src/geometry/body_marks.h` (which pixels are brows, lashes and stubble, and which are bright), `src/indirect/ray_lift.hlsl` with `src/indirect/ray_lift.h` (`LiftRays`, `SpreadLifts`: how far over a surface its rays start where our copy of it stands before the drawn one), `src/indirect/asks_first.hlsli` (one pixel in four looks first) | `fit_seen` | `fit_seen` (`tests/body_marks.hpp`, `tests/ray_lift.hpp`), `probes_test --player-stale` (a scene behind the game's: the saved frames' `street.stale`), `view_layout`, `manager` | `SkipGamePasses`, `UnfitSnapshots` |
| Found lamps (what shines in the picture and has no lamp of the game's) | `src/addon/addon_passes_lamps.cpp` (`ScanForLamps`, `GiveFoundLamps`), `src/direct/screen_pass.cpp` (`RecordEmissive`: the picture before its first lamp, ray tracing's), `src/addon/addon_passes_gi.cpp` (path tracing's), `src/capture/capture_manager.cpp` (`WantPlaces`: the game's table of its props) | `src/lamps/lamp_scan.cpp`, `src/lamps/lamp_scan.hpp` (the scan and its readback), `src/lamps/found_lamps.cpp`, `src/lamps/found_lamps.hpp` (what counts as a lamp, how strong it is, its copies, when it is forgotten), `src/lamps/lamp_lift.cpp` (`LiftForFound`: how far it reaches, what the game's lamps beside it already give), `src/geometry/draws.cpp` (`RecordScenePlacesBatched`) | `src/lamps/lamp_scan.hlsl` (`Find`, `Look`, `Name`, `Copies`, `Match`, `PropCopies`), `src/lamps/lamp_scan.h`, `src/geometry/scene_places.h`, `src/geometry/draw_geometry.hlsl` (`ScenePlaces`) | `fit_seen`, `lighting_profile`, `lamps` | `fit_seen` (`tests/lamp_scan_checks.hpp`), `lighting_profile` (`tests/found_lamps_checks.hpp`), `draws` (the table, bit for bit) | none (`found_times`, `found_copies` in a film step) |
| Direct Light PT | `src/addon/addon_passes_gi.cpp` (`AtCompositeDirect`) | `src/direct/direct_light.cpp`, `src/direct/direct_light.hpp`, `src/lamps/lamps.cpp`, `src/lamps/lamps.hpp` (`sure_share`, `KeptList::NewView`: a lamp that comes into view is there at once), `src/lamps/lamp_lift.cpp`, `src/lamps/lamp_lift.hpp` (the second light that makes a lamp as strong as it looks: which lamps, how strong, how far, how it gleams) | `src/direct/direct_light.hlsl` (`BodyPixel`: skin, eyes, hair and brows keep no history; `kFewLamps`: few lamps get a ray each; `EyeContactShadow`), `src/direct/direct_guide.hlsli` (the tiles' lists of the lamps seen a moment ago), `src/direct/direct_light.hlsli`, `src/direct/direct_light_shared.h`, `src/lamps/lamp_grid.hlsli`, `src/lamps/lamp_marks.h` (what the list tells the shader of a lamp), `src/lamps/lamps.hlsli`, `src/lamps/lamp_light.hlsli` (how both its lights fall off), `src/lighting/hair_light.hlsli` (light through hair cards), `src/direct/sun_scale.hlsli` with `src/direct/sun_scale.hpp` (what the artists leave of the sun), `src/lighting/game_surface.hlsli` | `direct_history`, `direct_history_crowd`, `lamps`, `shot_lights` | `direct_light`, `direct_light_hlsl`, `lamps` (with `tests/lamp_lift_checks.hpp`), `fit_seen` (`tests/direct_history.hpp`: cuts, moving shadows, what stands in a lamp's way; `tests/lamp_draws.hpp`: one lamp drawn by lot against all of them), the `.player` replays (`tests/probes_player_direct_test.cpp`, `tests/player_measures.hpp`: times and noise by what is lit) | `LightingMode`, `PathQuality` |
| Indirect PT, DDGI & SHaRC | `src/addon/addon_passes_gi.cpp` (`AtSampleGi`, `AtComposite`) | `src/indirect/probes.cpp`, `src/indirect/probes.hpp` (`SubsurfaceRaysShift`, `SubsurfaceAoRaysShift`: skin's rays, more after a cut; `LightChanged`, `SceneGrew`; `NewShot`, `RecordUpdateAtOnce`, `RecordUpdateAsked`: a camera cut), `src/indirect/gi.cpp`, `src/indirect/gi.hpp`, `src/atmosphere/sky.hpp` (how bright the sky is: under this sun, or as the picture shows it, by night and under clouds), `src/atmosphere/shown_sky.cpp`, `src/atmosphere/shown_sky.hpp` (the sky in the picture), `src/atmosphere/sky_shape.h` (how a clear sky's light is spread over it), `src/gpu/composite_patch.cpp`, `src/gpu/composite_patch.hpp` (our light into the game's composite) | `src/indirect/path_indirect.hlsl`, `src/lighting/far_light.hlsli`, `src/lighting/light_shape.hlsli`, `src/lighting/octahedron.hlsli` (what characters get and mirror of the light from afar), `src/lighting/shown_light.hlsli` (what a surface shows of it), `src/lighting/day_light.hlsli` (the day in it, as an eye used to the place sees it), `src/atmosphere/shown_sky.hlsl`, `src/indirect/probes.hlsl` (`Asked`: the probes that people and the rooms in the picture take their light from; `Eye`, `EyeSettle`: how far the eye has adjusted), `src/indirect/probes_common.hlsli`, `src/indirect/probes_shared.h`, `src/indirect/bounce_cache.hlsli`, `src/indirect/bounce_watch.hlsli` (how long a cell remembers, and when its light has changed), `src/indirect/moving_cells.hlsli` (the light on characters, props and rides, kept in cells that go with them), `src/indirect/pixel_lists.hlsli`, `src/indirect/gi.hlsl`, `src/indirect/gi_light.hlsli`, `src/indirect/path_trace.hlsli`, `src/lighting/ggx.hlsli` (the GGX terms the passes and the tests' reference share), `src/lighting/light_constants.hlsli`, `src/atmosphere/sky_level.hlsli` (the words those passes share) | `probe_memory`, `seen_light`, `seen_player`, `shot_lights` | `probes`, `probes_rr`, `pt_reference` (the path-traced mode against the tests' path tracer), `pt_lamps` (the same on the lamp-lit deck, its environment's diffuse light alone: `--diffuse-only`), `fit_seen` (rooms made there: `tests/player_lighting.hpp`, `tests/shown_light.hpp`, `tests/probe_memory.hpp`, `tests/shown_sky_checks.hpp`, `tests/light_shape.hpp`), `shot_lights` (`tests/shot_lights.hpp`: cuts to other lamps), `probes_test --player-cuts` (people's light after a cut, `tests/probes_player_cuts_test.cpp`: the saved frames' `kalm.cuts`), `probes_test --player-own-rays` (the light on what moves and the ray that two pixels share, against rays of each hit's and pixel's own, `tests/probes_player_arms_test.cpp`: the saved frames' `face.own_rays`, `street.own_rays`), `composite` | `RtGi`, `GiQuality`, `PathQuality`, `BouncedLight`, `SceneryPairs` |
| Reflections | `src/addon/addon_passes_gi.cpp` (`AtSampleGi`, `AtComposite`) | `src/water/reflections.cpp`, `src/water/reflections.hpp` (`LightSums`: the log's "Glossy light" line) | `src/water/glossy.hlsli`, [reflection entry points](../src/water/reflections.hlsl), [shared buffer constants](../src/water/reflection_shared.h), [layout](../src/water/reflection_layout.hlsli), [history](../src/water/reflection_history.hlsli), [rays](../src/water/reflection_rays.hlsli), [filtering](../src/water/reflection_filter.hlsli), [reconstruction](../src/water/reflection_reconstruction.hlsli), [character hold](../src/water/reflection_hold.hlsli), [output](../src/water/reflection_output.hlsli), `src/capture/capture_tests.hlsli`, `src/indirect/probes_common.hlsli` | — | `probes_rr` | `RtReflections`, `ReflectionQuality`, `PathQuality` |
| The game's mist in what mirrors show | `src/addon/addon_passes_env.cpp` (`OnDispatch`), `src/addon/addon_passes_gi.cpp` (`NoteMist`, `MistAt`) | `src/atmosphere/mist.cpp`, `src/atmosphere/mist.hpp` | `src/atmosphere/mist.hlsl` (`Fill`), `src/atmosphere/mist.hlsli` (`ThroughMist`), `src/atmosphere/mist.h` | `mist` | `mist` | none (`mist=0` in a film step) |
| Water reflections | `src/addon/addon_passes_env.cpp` (`AtWaterDrawImpl`) | `src/water/water.cpp`, `src/water/water.hpp`, `src/water/water_patch.cpp`, `src/water/water_patch.hpp` | `src/water/water_reflect.hlsl`, `src/water/water_projection.hlsli` | `water_detail` | `water_detail`, `water_patch_test` (standalone exe) | `RtReflections` |
| Subsurface guide (for NPC Motion's Ray Reconstruction) | `src/addon/addon_passes_guides.cpp` (`AtSubsurfaceDrawImpl`: the game's subsurface recombine draw), `src/addon/addon.cpp` (`FF7RT_SubsurfaceGuide`) | `src/reconstruction/sss_guide.cpp`, `src/reconstruction/sss_guide.hpp` | `src/reconstruction/sss_guide.hlsl` | `sss_generated` | `sss_guide` | NPC Motion's `RayReconstructionSubsurfaceGuide` |
| Blur guide (for NPC Motion's Ray Reconstruction) | `src/addon/addon_passes_guides.cpp` (`AtBlur`: the game's depth of field and motion blur), `src/addon/addon.cpp` (`FF7RT_BlurGuide`) | `src/reconstruction/blur_guide.cpp`, `src/reconstruction/blur_guide.hpp` | `src/reconstruction/blur_guide.hlsl` | `blur_guide` | `blur_guide` | NPC Motion's `RayReconstructionBlurGuide` |
| The game's motion blur after Ray Reconstruction | `src/addon/addon_passes_guides.cpp` (`AtBlur`), `src/addon/addon.cpp` (`FF7RT_BeforeMotionBlur`, `FF7RT_MotionBlur`) | `src/reconstruction/motion_blur.cpp`, `src/reconstruction/motion_blur.hpp` | `src/reconstruction/motion_blur.hlsl` (`Keep`, `Unpack`, `Blur`) | `motion_blur` | `motion_blur` | NPC Motion's `RayReconstructionMotionBlurAfter` |
| Hybrid Sun / Local / AO | `src/addon/addon_passes_lights.cpp` (`NoteSunLight`, `NoteLocalProjection`, `NoteAoResolve`, `AtLightingDraw`) | `src/direct/screen_pass.cpp`, `src/direct/screen_pass.hpp`, `src/gpu/pass_times.hpp`, `src/direct/sun_map.cpp`, `src/direct/sun_map.hpp` (the game's shadow map of the whole level, copied) | `src/direct/sun_map.hlsl`, `src/direct/sun_map.hlsli`, `src/direct/sun_map.h`, `src/direct/sun_shadow.hlsl`, `src/direct/local_shadow.hlsl` (`GoesOut`: faint light has fewer rays), `src/direct/ao.hlsl`, `src/lighting/scene_rays.hlsli`, `src/lighting/surface_rays.hlsli` (`PassRaysOf`, `NetPoint`), `src/lighting/hair_light.hlsli`, `src/lighting/hair_light.hpp`, `src/lighting/hair_gleam.hlsli` (what the masks leave of the highlight on hair), `src/lighting/alpha.hlsli`, `src/lighting/albedo.hlsli`, `src/geometry/learned_albedo.hlsli` | `sun_map`, `pass_times`, `fit_seen` | `sun`, `sun_map`, `local_shadow`, `local_shadow_f7739`, `ao`, `pass_times`, `fit_seen` (`tests/lighting_sanity.hpp`) | `SunShadows`, `LocalShadows`, `ShadowQuality`, `RtAo`, `AoQuality`, `AoRadius`, `AoStrength`, `LocalShadowsSureLight`, `HairBias`, `HairLayerLight` |
| Add-on core, UI, Capture & DRED | `src/addon/dll_main.cpp`, `src/addon/addon.cpp`, `src/addon/addon_passes_internal.hpp` | `src/addon/addon_state.hpp`, `src/addon/lighting_profile.hpp`, `src/addon/addon_lists.cpp`, `src/addon/addon_pipelines.cpp`, `src/addon/addon_overlay.cpp`, `src/gpu/frame_capture.cpp`, `src/gpu/frame_capture.hpp`, `src/gpu/gpu_crash.cpp`, `src/gpu/gpu_crash.hpp`, `src/gpu/compute.cpp`, `src/gpu/dxil_names.cpp`, `src/gpu/frame_spikes.hpp` (the log's "Frame spikes" line), `src/gpu/frame_clock.hpp` (the game's frames among the presents of generated ones), `src/atmosphere/whereabouts.hpp` (another place or another time of day, for what our light remembers); shared: `../common/background.hpp` (log lines and ini writes off the game's threads), `../common/dxc.hpp` (what a shader answered, remembered) | — | `lighting_profile`, `frame_capture`, `pass_times` | `lighting_profile`, `frame_capture`, `pass_times`, `reflect_test` (standalone exe), `gpu_crash_test` (manual); `background_test`, `shader_memory_test` (`../tools/check_fast.ps1`) | `Enabled`, `LightingMode`, `ToggleKey`, `ShowState`, `ShowDebugState`, `CaptureKey`, `CaptureSequence`, `GpuCrashReport` |

## Active Scripts (`RayTracing/tools/`)

`tools/test_shader_paths.py` checks compute recipes and both legacy and qualified experiment paths.
Use paths such as `indirect/path_indirect.hlsl` in new shader experiment specifications.

- **Verification & offline tests:** `tools/run_tests.sh` (all tests, `--only`, `--synthetic`, `--gbv`; only archived tests may skip missing captures, `tools/inputs_gone.sh`), `tools/run_perf_tests.sh` (serial DXIL + GPU timing), `tools/check_shaders.py` (DXIL `alloca`/`f64`/IR stats, `--quiet`), `tools/test_baseline.py` (`save`/`diff` test outputs, exit codes checked by `tools/test_baseline_status.py`), `tools/verify_pt_offline.py` (4K DLSS-RR quality gates via `rr_verify.exe`), `tools/rr_offline.sh` (a scene through Ray Reconstruction offline into the folder it reads), `tools/rdc/ambient_look.py` (our ambient light beside the game's on a saved frame, without the game: pictures by `tests/pfm.hpp`, and by material how much of the game's ours is), `tools/rdc/room_view.py` (a saved frame's room from any other camera under our light: `tests/room_view.hlsl`, `tests/probes_view_test.cpp`), `tools/rdc/rr_look.py` (the saved frames through Ray Reconstruction in all four modes: the picture and its flicker), `tools/time_variants.py` with `tools/shader_variants.py` (other code for the bounced light's passes, from a list of edits, timed or its light judged against the build's on the saved scenes in one process), `tools/rr_compare.py` (RR output vs input metrics), `tools/direct_light.py` (NumPy reference vs HLSL), `tools/run_f7739.sh` / `tools/run_f8760.sh` / `tools/run_f8775.sh` / `tools/run_f9367.sh` (`probes_test` scene wrappers; `PROBES_TEST=<exe>`: another build's, to time two builds by turns), `tools/no_game.sh` (guards against running GPU tests with game open).
- **In-game sessions, captures & logs:** `tools/capture_run.py` (trigger `CaptureSequence` and wait), `tools/frame_capture.py` (decode/analyze swapchain A/B dumps), `tools/step_costs.py` (GPU/PresentMon cost per capture step), `tools/step_pictures.py` (image diff per capture step), `tools/session_summary.py` (summarize `ReShade.log` windows), `tools/log_timeline.py` (chronological 5 s GPU/lamp windows), `tools/glossy_motion.py` (`GlossyMotionLog` parser), `tools/check_stats.py` / `tools/check_image.py` (depth-check dump stats/images), `tools/pfm_png.py` (convert `.pfm` to `.png`).
- **Films of a route (`../tools/route_session.py --film`) & its logs:** `tools/film.py` (frames, contact sheets, sparkle in a box, `--squares`: a change shown on every other square of the picture against the rest), `tools/cut_noise.py` (grain and blotch in the frames after a camera cut), `tools/still_noise.py` (the same at rest; `--during ROUTE.json:N`: in one step of a filmed route), `tools/tile_ratio.py` (light still arriving after a turn: each tile against the settled picture, the tiles that hold still and keep their pattern counted apart from the people; `--squares`: the paired test's two colours apart), `tools/spike_lines.py` (the log's "Frame spikes" lines as a table: which late presents held work of ours), `tools/health_lines.py` (the log's "Health" lines as tables: our light at the fit pixels against the bake, the glow pass's part, the cells' updates and the emission taken in, a line a frame around a jump of our light: what term ran away), `tools/glossy_light.py` (the log's "Glossy light" lines over a film, with `GlossyMotionLog=1`: light kept against light traced). The paired squares film of a change: `python ../tools/game.py start --settle 45`, then `python ../tools/route_session.py OUT --route "wait:0.6,w:3.0,w:3.0@13,w:3.0,w:3.0@13,wait:0.6" --film NAME --every 2 --scale 1 --crop 1400,700,2300,1950 --toggles pt_debug=4096`, `python ../tools/game.py close`, and `tools/film.py FOLDER NAME --squares even --range FIRST:LAST`.
- **RenderDoc extractors (`tools/rdc/`):** RenderDoc Python extractors and replay tools (`rdc_*.py` inspect/dump captures; `export_*.py` generate offline test fixtures; `albedo_textures.py`, `batch_materials.py`, `bc4.py` decode material/mask tables; `rdc_scatter.py`: the environment's groups of a frame with their points and size rule; `rdc_static_shadow.py`: the level's shadow map; `export_cut_props.sh`: the cut-out props of two frames with the UVs their vertex shaders fetch, and a frame's draw pipelines; `export_strands.sh`: the cabin's fur with its masks; `export_cabin.sh`: the whole cabin, for `face.player`). Historical Stage 0–6 scripts live in `tools/archive/`.
