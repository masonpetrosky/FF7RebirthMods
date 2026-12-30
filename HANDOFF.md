# Handoff

[Lighting roadmap for 0.1 and 1.0](RayTracing/docs/roadmap.md) · Vegetation is a release priority for 0.1.

Start with `CLAUDE.md`, `RayTracing/CLAUDE.md` and [the look's rules](RayTracing/docs/look.md). See the [developer guide](docs/development.md) for verification and source ownership.

## Verification and recovery

- [Choose the checks for a change](docs/development.md#verification) and see [draw planning](RayTracing/docs/map.md#draw-planning) for character and prop scheduling.
- For interrupted operations see [session recovery](docs/development.md#session-recovery), [installer recovery](docs/development.md#installer-recovery) and [texture switches](TextureUpscaler/docs/perf-testing.md#interrupted-switches).
- [Engineering changes](#engineering-changes) follow the open work and local inventory. Use the [review rubric](docs/review-rubric.md) for assessments.

The GPU suite requires 25 cases, including 20 that run without captures with `--synthetic`. Compare the results with the saved
baseline before updating it. Both local baselines include the generated cut and lighting changes.
See the [baseline review](docs/development.md#baseline-review-on-2026-12-30) and [delayed submission comparison](docs/development.md#delayed-submission-comparison-on-2026-12-30).
See [fixture recreation](docs/development.md#recreate-the-five-required-scene-cases) and the
[player and shot repeat check](docs/development.md#player-and-shot-lighting) for the cache changes and limits.

<a id="lighting-preview-handoff-2026-12-30"></a>

## Historical lighting preview through `69e8059` (2026-12-30)

The test counts below describe that build. Keep the installed 0.1.2 and private builds separate.
The ZIPs below predate these changes. On this PC read the **last entry first** in
`private/overnight-1230.md` for local paths, recovery state and trial builds. The overnight
run ended. Its earlier instructions and time limits are historical.

### Next session

1. Check for two new manual saves before staging a replay. The requested views are a sunny
   path into Gongaga jungle near the airstrip and a Grasslands meadow west of Bill's Ranch
   with a chocobo available. Preserve the originals. Record camera and travel details,
   then repeat a stationary hold, pan and traversal under the same lighting.
2. Without new saves, continue on the [Corel tuft](RayTracing/docs/lighting-tests.md#corel-mask-thresholds-2026-12-30).
   Group `d39abe8c77625129`, prefab 0, still disagrees with visible depth at about one in five
   samples even with time stopped. Check UV and triangle alignment and opacity before
   conversion to one bit. Threshold changes traded near errors for far errors. Bilinear
   filtering of the bits helped by less than one percentage point at the visible default.
   Keep the current cutoffs. The private veg-bilin dumps use a different channel layout.
3. The [Costa palm refit](RayTracing/docs/lighting-tests.md#refitting-the-shared-poses)
   restores some shadow motion. Keep it diagnostic until the weaker motion, jumps on
   turns and cost across more plants are understood.

### Changes and remaining risks

- Fixed stale water samples, opaque cabin grain and hair history across generated frames.
  [River measurements](RayTracing/docs/lighting-tests.md#river-frame-times-with-the-fade-and-material-cache)
  supersede the cost task below. Keep pickup redraw disabled after collection and exit failures.
- All 81 RT combinations and both PT presets passed the Kalm sweeps with a repeat.
  [Cold F2 activation](RayTracing/docs/lighting-tests.md#f2-cold-start-2026-12-30)
  fell from 6.59–6.85 s to 3.40–3.73 s in RT. Kalm door flashes, forest entry fallback
  and performance remain open. See the roadmap for release criteria.
- Local preflight passed. The preview GPU validation passed 22 available tests, with 28
  missing captures skipped. Retain the crowded-light eye test threshold and follow up
  the intermittent miss. One forest film hit the known rig fault on exit at
  `exe+0xb58879`. Recovery restored saves and settings. See [shutdown notes](docs/one-addon.md#the-game-that-does-not-close-2026-12-24).

## Open

- The [lighting roadmap](RayTracing/docs/roadmap.md) owns release criteria. Keep lighting separate from the private five-part candidate.
- [Earlier investigations and backlog](docs/handoff-20261229.md#open) include the chapter-opening comparisons, remaining release work and deferred experiments.
- [Previous builds and installation](docs/handoff-20261229.md#dynamic-dlss-frame-generation-2026-12-29) records the installed profile and how to undo it. No publishing without approval.

## Only on this PC

Read the [local inventory](docs/handoff-20261229.md#only-on-this-pc) before changing a build or staging a save.
Follow the current [game session rules](CLAUDE.md#working-on-the-game). Older procedures in the archive are historical.

## Engineering changes

[Vegetation and hair recordings](VegetationAndHairFix/CLAUDE.md#recording-lifetime)
hold replacement pipelines, blend resources and descriptor tables until their own GPU
work completes. [Offline checks](docs/development.md#hair-and-frame-generation-checks)
cover a resize with an older list submitted last.

[Street and ship diagnostics](RayTracing/docs/lighting-tests.md#street-and-ship-follow-up)
cover the shared character mask fix and outstanding shadow comparisons. Water reflection
passes now have [separate shader includes](RayTracing/docs/map.md) with common CPU/GPU constants.

Test saves publish only after verification and recording the pending file identity. Texture switches
can [resume in either direction](TextureUpscaler/docs/perf-testing.md#interrupted-switches).
Ray Reconstruction [tracks command list completion](NpcMotion/docs/ray-reconstruction.md#command-list-completion-2026-12-30).
[Probe lists, direct light, water and reflections](RayTracing/docs/map.md#runtime-ownership) pin resources
until their GPU markers complete. Ray Reconstruction holds independent references to hit distance, subsurface, blur and pre-blur color until its own list finishes.
[Replay recovery](tools/session/replay.py) owns durable transitions under the profile lock.
[Archived test counterparts](RayTracing/docs/lighting-tests.md#archived-regression-counterparts) use newer
local recordings and keep their results separate from the original baselines.
The vegetation patch queue now limits pending jobs and retained payload.

Session tools now [reserve profiles across checkouts and defer recovery during Steam launches](docs/development.md#session-recovery).
The [engineering review rubric](docs/review-rubric.md) fixes the criteria and weights for future assessments.

The [part inventory](Combined/parts.csv) drives CMake, settings assembly, standalone eligibility and package dependency notices.
See [the renderer map](RayTracing/docs/map.md#probe-shader-and-device-settings) for the probe shader split
and per-device memory settings. Texture pack switches require a complete pack and a closed game.

The [developer guide](docs/development.md#session-recovery) covers interrupted save swaps and GPU baseline replacement.
NpcMotion's RR guide pass now owns its GPU resources in `rr_guides.cpp`. The camera history thresholds
in `rr_camera.hpp` have CPU coverage in local checks and CI.

[Development guide](docs/development.md) · [Renderer ownership](RayTracing/docs/map.md#runtime-ownership)

The [renderer source map](RayTracing/docs/map.md#source-directories) covers the subsystem directories.
Lighting callbacks separate draw routing, scene preparation, local shadows, lamp collection and reconstruction.
Shader variant specs may use subsystem paths or unambiguous historical filenames.

The [tools index](tools/README.md#directory-guide) maps commands to their new directories. Environment capture
separates generation storage, rebuild scheduling, command recording, readbacks and fit feedback.
A/B recovery journals temporary files before renaming them and preserves conflicts for a retry.

NPC Motion keeps memory patches, shader reflection and draw callbacks in separate files. Its CPU test covers repeated poses across generated presents. Capture history rejects expired scene serials and resets its watch, verdict and cut state with the device.

The startup worker belongs to the device. Capture toggles, diagnostics and settings have separate files.
The draw pass owns shadow caster membership and resets it on device teardown. Pipeline registration
owns cache invalidation. Recording passes expose read-only counter views. The capture allocator and
device startup have CPU-only tests on Windows and Linux.
The shared queue preserves pending settings under log pressure. Local and CI CPU checks use the same inventory.
The light and indirect passes own their histories. Device shutdown clears pending guide requests, lamp lists,
camera history, sky estimates and water inputs. Diagnostics read copies of pass data.
Texture builds retain cached progress on failure and leave existing packs intact. See the [cache migration
instructions](TextureUpscaler/docs/batch.md) for older caches.
