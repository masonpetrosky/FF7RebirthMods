# Lighting roadmap

[Current build and controls](state.md) · [Lighting rules](look.md) · [Test methods](lighting-tests.md) · [Handoff](../../HANDOFF.md)

**0.1** is the first public release of the six-part lighting package. It should be enjoyable for extended play with clearly documented limits. Private 0.1.x builds already exist. The five-part Combined package has a separate version.

**1.0** is the release we recommend leaving on from the opening to the credits. It includes the 0.1 work below.

Check an item when the release candidate passes or link the evidence from an unchanged component. Record the build, scene, settings, measurements and remaining limits. Keep captures and saves private. Track any deferred defects explicitly.

## 0.1 · Public preview

Start with vegetation and finish the pickup marker investigation. Then close out water, lighting defects and performance work before the broad gameplay tour, extended sessions and archive verification.

### Vegetation · release priority

The [existing scenery patch](../../VegetationAndHairFix/README.md) removes dithering. Its defaults are a 0.40 opacity threshold and zero dither strength. That tells us little about how moving leaves look, how much grass survives at distance or what the rays hit. [Earlier scene checks](state.md) found missing grass over up to 2% of some outdoor pictures. [Kalm shadow tests](lighting-tests.md#sunlight) found differences on distant rocks behind foliage. Establish the causes before changing thresholds or shadow bias.

| Repeatable route to establish | What to inspect at full resolution |
|---|---|
| Grasslands, low camera through a meadow, then ride out and back | Individual blades, seed heads, ground contact, density changes, trails behind the rider |
| Gongaga, from open sun under the canopy | Overlapping broad leaves, ferns, vines, leaf undersides, moving patches of sunlight and exposure |
| Chapter 11 forest, slow turn then fast traversal | Branches against bright sky, distant crowns, changes of mesh detail, frame time and memory |
| Costa del Sol, pass a palm beside the water | Thin fronds, gaps, backlighting, wind, moving shadows and the reflected silhouette |
| Kalm outskirts and Corel scrub, repeat the same pan in both directions | Light through distant foliage, sparse bushes, grass over rocks and the road shadow |

- [ ] Save routes with start position, heading, camera height, travel speed and settle time. Record a stationary wind sequence, pan, lateral movement, approach and retreat. Repeat after fast travel.
- [ ] Isolate the scenery patch with character settings held fixed. Compare the game's scenery settings (0.50 / 1.00) and current defaults under identical lighting and reconstruction. Try softer edges only if the evidence warrants it. Check cold shader compilation and warm cache.
- [ ] Separately compare original lighting, shadows and AO, full RT and PT on the same foliage. Use matched reconstruction for diagnosis. Check the player-facing defaults too. Cover 4K DLSS Performance and a higher internal resolution.
- [ ] Verify which grass, leaf, branch and shrub draws enter the visible scene, shadow rays, bounced light and reflections. Compare debug masks, depth, opacity and actual ray hits. Separate streaming, culling, mesh detail changes and missing material masks.
- [ ] Check whether wind moves the visible plant, motion vectors, traced silhouette and shadow together. Look for rigid shadows beneath moving crowns, detached reflections and trails after disocclusion.
- [ ] Inspect front-lit, shaded and backlit leaves. Look for opaque rectangular cards, overly dark undersides, glowing grass, solid walls of shadow and sunlight through closed canopies. Preserve real gaps between leaves.
- [ ] Measure silhouette coverage by distance, missing traced area, edge flicker and shadow movement against repeated controls. Track wind separately from camera motion. Inspect the worst frames and the rest of the picture in motion.
- [ ] Fix reproducible losses of whole plants or patches, conspicuous popping, crawling edges, persistent ghost trails and detached shadows. Recheck hair, clothing and non-plant masked objects after shared shader changes.
- [ ] Time dense and sparse routes without recording. Report whole-frame cost, slow frames, scene update cost and peak VRAM. Check whether a faster result dropped geometry.
- [ ] Keep a regression case for each confirmed fault, labelled colour comparisons and a short motion example for the release. Document residual distant-blade omissions by scene and extent.

**Pass when** normal movement keeps nearby plants intact, silhouettes and shadows follow the wind, and fixes hold across repeat runs without replacing shimmer with conspicuous thinning or blur. Investigate any repeatable regression beyond control variation. Isolated distant blades may remain if they have no conspicuous effect on the moving picture. Missing stands of grass, flashing canopies and persistent unlit foliage block release.

### Lighting and cuts

- [ ] Close the Tiny Bronco roof leak along the rear pipe and check Barret's collar. Keep daylight through the portholes.
- [x] Inspect the dark wall after the Chapter 14 cut to Rufus. [Five film comparison](recon.md#rufus-close-up-2026-12-30) separates moving grain from the dimming behind his shoulder.
- [ ] Isolate the cause of the rail dimming after the cut to Rufus. Preserve the helicopter approach fix in RT and PT. Both wall and ceiling must stay at or below one luma level on the existing 95th-percentile moving-grain test.
- [x] Verify the [opaque cabin fix](recon.md#opaque-cabin-surfaces). Ceiling, wall and beam passed with Adaptive 6× in RT and PT and with fixed 2× and FG off in PT. Review [the party films](lighting-tests.md#party-portraits) under character checks.
- [ ] Resolve the [Chapter 2 inn floor specks](recon.md#first-frame-scenery-samples-in-kalm-2026-12-30), occasional hair flash and [door edge flash](recon.md#door-edge-flash-in-rt-2026-12-30). Normal and failing films of cuts five and six are recorded. Separate the sudden jump at the jamb from gradual dimming on both panels. Isolate probes, reflections and Ray Reconstruction (RR).
- [ ] Match Corel road turns with scene capture verified. Trace the sun mask and colour before RR. The original pulse predates reconstruction and was recorded without an active tracing scene. Establish attribution before changing the renderer.
- [ ] Film the Cosmo Canyon evening campfire and Cave of the Gi torches. Distinguish the seven point-like fires from ordinary lamps and check oil lamps in Kalm, the inn and ship. Recheck candles and the inn hearth's falloff.
- [ ] Check transitions through doors, tunnels, caves and vehicles, including rapid turns. Account for dark areas and missing sources. Check the first frames after cuts against the settled view using the existing 5% goal.
- [ ] Audit PT and traced indirect lighting for baked-light dependencies, including exposure, source strength, indoor detection and fallback decisions. Keep game lighting available for shadows and AO alone.
- [ ] Recheck Cloud's sword glow and all party equipment screens for false lamps. Verify real emissive sources still illuminate nearby objects.

### Water and reflections

- [ ] Test the 16 cm shoreline fade at Costa, river banks, steep rocks and shallow pools. Preserve submerged legs, sand, shadows, splashes, refraction and deeper reflections.
- [ ] Repeat long crossings, turns and foreground occlusions. Compare live and frozen material history when cliffs, buildings and plants leave and re-enter view. Check unseen surfaces and mesh changes.
- [ ] Check the moving Tiny Bronco, cruise ship deck, open sea and Mythril Mine puddles. Review screen edges, off-screen detail and misses.
- [x] Confirm PT includes water and RT water follows Reflections. [Chapter 12 toggle test](lighting-tests.md#water-settings-2026-12-30) checks the return to RT as well.
- [ ] Check loads and fast travel for shader stalls or transient fallback.
- [x] Measure the final fade and 32 MiB material cache together and separately. [Two river runs](lighting-tests.md#river-frame-times-with-the-fade-and-material-cache) cover RT and PT at fixed 2× generation.

### Characters and motion

- [ ] Check opacity-based sunlight shadows on the whole party. Inspect eyes, brows, eyelashes, mouths, teeth and skin in close-ups.
- [ ] Inspect Aerith, Tifa and Cloud's hair, Barret's collar and Red XIII's coat against bright backgrounds. Investigate pale dark hair, sparkling, crawling shadows and unstable highlights.
- [ ] Check motion blur, weapon trails, moving shadows and reflections in combat and cinematics. Check crowded towns for NPC ghosting and missing characters.

### Frame generation and HUD

- [ ] Test pickup interpolation at 2× through 6× and rapid Adaptive transitions. Inspect actual generated pictures for split stems, missing icons, identity swaps, overlap, true occlusion, collection and screen edges.
- [ ] Cover cuts, maps, fast travel, battle, menus, unrelated HUD artwork, resize, UI scales, SDR and HDR at 1080p, 1440p and 4K. Measure total cost and the prototype's 63 MiB scratch allocation.
- [x] Keep pickup redraw off for 0.1. [Collection and screen exits](../../NpcMotion/docs/dlss-models.md#collection-and-preview-decision-2026-12-30) still lose visible artwork. The [setup guide](setup.txt) describes standard generation artifacts.
- [ ] Verify accepted HUD settings survive repeated VRAM warnings. Check real error fallback, unsupported runtimes and restoration when automatic generation is disabled.
- [ ] Exercise the overlay, saved choices and generated-frame-value slider. Keep Game setting as default and Adaptive opt-in at 25%. Test CPU-limited towns, GPU-limited forests, menus, cuts and combat for pacing, tearing and multiplier oscillation.

### Performance and measurement

These are proposed engineering targets for the Chapter 12 flight on an RTX 5070 Ti, 4K HDR, DLSS Performance, FG off. They are not measured release figures. Review shortfalls against visible benefit before deciding what to ship.

| Mode | 0.1 average FPS | 1.0 average FPS | 1.0 slowest 1% FPS |
|---|---:|---:|---:|
| Lighting disabled | Within 5% of control | Within 3% of control | Report |
| Shadows and AO | 85 | 100 | 60 |
| Full RT Performance | 55 | 75 | 45 |
| PT Performance | 55 | 65 | 40 |
| PT Quality | 45 | 55 | 35 |

- [ ] Aim for at least 30 rendered FPS in demanding ordinary PT gameplay for 0.1 and 40 for 1.0. Report sustained drops separately from cuts and loads.
- [ ] Profile CPU, GPU, traversal, scene construction, RR, hair shadows, hundreds of lamps in the ship hall and the Chapter 11 forest. Verify replaced game passes stop running.
- [ ] Reduce the helicopter window fix from about 2 ms toward 0.5 ms by targeting extra rays. Keep the four-ray result until a cheaper version passes both motion tests.
- [ ] Investigate cut resets and Chapter 12 flight hitches. Preserve clothing simulation quality. Track sustained and peak VRAM across fast travel.
- [ ] Benchmark the extracted release build with the limiter alone, lighting disabled and every advertised preset. Alternate at least three unfilmed runs per comparison arm. Verify scene coverage, presentation mode and control variation.
- [ ] Report rendered and displayed FPS separately with FG, plus pacing, multiplier transitions and any unmeasured latency. Replace old benchmark tables.

### Gameplay tour and compatibility

- [ ] Cover Chapter 1 fire, smoke and destruction, Kalm streets and interiors, Mythril Mine wet stone, Junon crowds and parade, ship hall and Costa shallows.
- [ ] Cover Corel road and prison, Gold Saucer signs and minigames, Gongaga canopy, Cosmo Canyon sunset and fires, Nibel mountains and manor.
- [ ] Cover Chapter 12 flight, cabin and river, Temple of the Ancients moving geometry, Chapter 14 helicopter, unusual environments and final battles.
- [ ] Exercise combat, bosses, groups, summons, limit breaks, synergy abilities, particles, chocobos, buggy, sailing, Photo Mode, benches, weather, shops, materia, Queen's Blood and other minigames.
- [ ] Complete separate multi-hour sessions with PT and with RT shadows and AO. Verify normal close, saves, graphics settings and unrelated configuration.
- [ ] Film one complete run per mode. Review the entire image at native size in motion, including walls and ceilings. Label comparisons, use debug views and repeat controls for small differences.
- [x] Repeat all 81 RT combinations and both PT presets. [Kalm sweeps](lighting-tests.md#kalm-lighting-switches-2026-12-30) passed after repeating part three. Inspect the first frame when switching between modes.
- [ ] Repeat fast checks, GPU validation and guided replays on the candidate. Explain baseline differences and identify gaps from skipped fixtures.
- [ ] Test stock and updated NVIDIA libraries, SDR, HDR with RenoDX, operation without RenoDX, 1080p through 4K, all DLSS scales including DLAA, and fallback without usable RR.
- [ ] Test F2, preset changes, restarts, alt-tab, display and resolution changes. Isolate shutdown faults, verify crash diagnostics and check clean recovery.

### Settings, packaging and publication readiness

- [ ] Keep PT Performance for fresh installs subject to candidate checks. Keep shadows and AO ready in RT. Explain costs, inactive AO combinations, selected versus active modes, fallback reasons and reset behaviour.
- [ ] Verify persistence and migration from private lighting builds, standalone mods and the earlier experiment. Check keyboard conflicts and status readability without colour cues.
- [ ] Distinguish public lighting versions, the shared Combined identifier and existing experiment. Explain the five-part alternative. Leave existing listings intact.
- [ ] Validate the lighting ZIP in CI and verify the release workflow selects the right archive and notes without publishing. Check licences, dependencies, clean install, upgrades, rollback and removal. Preserve the tested binary and SHA-256.
- [ ] Correct obsolete baked-light claims. Prepare current benchmarks, requirements, known issues, troubleshooting, bug template and labelled comparisons of interiors, daylight, night, vegetation, characters, water and gameplay. Keep public drafts private until approved.

**Release decision.** Block on attributable gameplay crashes, save damage, persistent corruption, severe flashing, missing characters, conspicuous vegetation failures or repeatedly unplayable default performance on the reference setup. Document minor cut noise, small unseen reflection differences, isolated distant grass omissions, hardware coverage limits, inherited shutdown faults verified no worse, HUD limitations and unusually heavy scenes. Publication requires separate approval.

## 1.0 · Full playthrough recommendation

### Coverage and reliability

- [ ] Finish the story in PT and a second playthrough or equivalent complete RT coverage. Include all regions, dungeons, bosses, major side quests, party configurations, costumes, summons, Gold Saucer activities, Chapter Selection, postgame and relevant Hard Mode encounters.
- [ ] Keep reproducible saves and camera positions privately. Give each confirmed player-reported fault a regression case. Resolve all high-severity reports.
- [ ] Run four to eight hour sessions, repeated fast travel, combat and menu loops, component reloads, resource recreation and interrupted initialization. Eliminate attributable crashes, device removal and sustained memory growth.
- [ ] Isolate remaining shutdown faults. Detect incompatible game updates, disable only affected features and keep diagnostics useful without adding stalls.

### Global illumination and sources

- [ ] Improve indirect reach in large rooms, doors, windows and arches. Address one-sided geometry, leaks, rapid transitions, newly visible surfaces and first-load illumination.
- [ ] Improve secondary colour transfer, indirect specular response and moving characters and vehicles. Compare extra bounces and sampling changes against expanded high-sample references. Test feedback over hundreds of frames before live trials.
- [ ] Distinguish candles, oil lamps, electric fixtures, braziers, fireplaces and large fires. Match area and elongated lights to physical size. Handle signs, screens, machinery, magic, explosions and summons.
- [ ] Track attached, moving, switched, extinguished and destroyed sources. Reject decorative false lamps. Investigate retaining off-screen discoveries between sessions with safe invalidation.
- [ ] Improve sunset, storms and nighttime transitions. Investigate traced light interacting with game fog and volumetrics.

### Materials, vegetation and water

- [ ] Refine skin scattering, eye wetness and eyelid shadows, strand highlights and transmission, hair rims, dark hair in sun, fur depth, cloth sheen, leather, metal, glass, wet stone and emissive response.
- [ ] Improve light transmission through leaves, backlit canopy detail, animated geometry, distant silhouettes and stable grass density across regions. Retain 0.1 vegetation routes as performance and motion regressions.
- [ ] Stabilize off-screen reflections over long journeys, including unseen materials, characters, moving vehicles and vegetation. Check rain, night, sunset and grazing angles.
- [ ] Improve wave detail by distance and water type, shore interaction, depth absorption, underwater visibility and refraction. Explore wakes, foam, ripples and shallow caustics where compatible and affordable.

### Motion and reconstruction

- [ ] Remove visible cut flashes, delayed room lighting, material learning jumps, reflection popping, moving-surface grain, fireflies and trails around weapons and people. Test newly exposed surfaces, distant meshes and thin objects.
- [ ] Improve RR guides and interaction with depth of field and motion blur. Retain RR as the denoiser. Check temporal stability alongside retained light and reference error.

### Performance and hardware

- [ ] Pursue the performance table above. Profile asynchronous scene builds, GPU-driven geometry, static reuse, selective updates, animated meshes and hardware opacity testing.
- [ ] Evaluate adaptive ray allocation, local light selection, redundant rays, cut scheduling, callback overhead and direct integration where reliable. Reduce compilation hitches, copies, bandwidth and transient allocations.
- [ ] Build a verified matrix across RTX 20, 30, 40 and 50 series, different CPUs, 8/10/12/16 GB and larger cards where available. Establish minimum and recommended setups, memory-aware allocation and budget warnings.
- [ ] Cover 1080p, 1440p, 4K, ultrawide, SDR, HDR, RenoDX, 60/120/144/165/240 Hz, VRR on and off, drivers and runtime combinations. Verify unsupported systems retain game lighting. Other vendor tracing is outside this milestone.

### Frame generation and usability

- [ ] Stabilize pickups, objectives and enemy indicators through overlap, rate changes and disappearance. Improve Adaptive prediction, CPU-limited behaviour, cap handling and response to abrupt load changes. Quantify lost renders and missed refreshes.
- [ ] Check visible tearing, frame delivery, VSync and VRR. Measure end-to-end latency where possible. Show rendered, generated and displayed rates, current multiplier and rejection reasons.
- [ ] Unify accessible settings across all six parts. Provide measured preset guidance, advanced controls, resets, migration, restart notices, conflict detection and a shareable diagnostic report.
- [ ] Provide a repeatable benchmark, current compatibility list, consistent versions, illustrated documentation and tested install, upgrade and uninstall paths.

### Engineering and regression coverage

- [ ] Replace important missing GPU fixtures, validate a current baseline and expand beyond the existing 64 guided cases. Automate cut, face, hair, clothing, vegetation, water, shoreline, HUD transition, VRAM and lifetime checks.
- [ ] Improve recording reliability under disk pressure. Separate experimental paths, retire obsolete settings and unused shaders, consolidate duplicate code and centralize game and shader detection.
- [ ] Verify clean checkout builds and reproducible package validation for every distribution.

## Suggested release sequence

| Version | Focus |
|---|---|
| 0.1 | Playable preview, vegetation, visual fixes, validated costs and limits |
| 0.2 | Player reports, stability, compatibility and lower VRAM |
| 0.3 | Performance and pacing |
| 0.4 | Indirect light, sources and interiors |
| 0.5 | Water, reflections and materials |
| 0.6 | Character and vegetation refinements, temporal stability |
| 0.7 | Frame generation, HUD and hardware coverage |
| 0.8 | Complete game coverage and environment fixes |
| 0.9 | Feature freeze, regression testing, documentation and release candidates |
| 1.0 | Validated full-playthrough release |

Move urgent fixes forward whenever ready. The intermediate milestones are planning guidance.
