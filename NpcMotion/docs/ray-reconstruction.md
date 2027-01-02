# DLSS Ray Reconstruction in place of Super Resolution (plan, 2026-11-08)

## Evaluation ownership

The [evaluator](../src/ray_reconstruction.cpp) holds one lock through evaluation. SelectHistory observes
camera reset edges even before a complete view is available. Evaluation owns the frame's matrices,
guide inputs and completion marker. ReadInputs checks subrects and feature dimensions. PrepareGuides
reserves a ticket before creating features. The binding steps run in draw order. Only successful
submission advances the view history and evaluation counters in NoteSuccess.

For the hair transparency input, `FF7VH_AcquireColorBeforeSoftEdges` returns an owned
reference under the soft-edge lock. The evaluation pins it through its own GPU marker.
Legacy callers of the borrowing export get one retained generation per format.
Older standalone hair producers supply a borrowed texture to which the evaluator adds a reference.

The combined renderer acquires hit distance, subsurface, blur and pre-blur color through the
`FF7RT_Acquire*` exports. Each export takes a COM reference under the producer lock.
The producer and the NGX consumer
each keep a reference until their own GPU work finishes. An older standalone producer without the
corresponding acquire export supplies no such guide to this evaluator. An older consumer using the borrowing
export receives the original texture until a resize, then no guide. Use matching builds for both parts.

With the full DLSS SDK, `tools/check_fast.ps1 -Build` compiles both NGX harnesses. CI also compiles
them. To exercise the evaluator on the supported GPU, run `build/NpcMotion/rr_test.exe` with the
game's Win64 directory and a scratch directory for NGX logs, in that order, with the game closed.

## Command list completion (2026-12-30)

The evaluator checks for a fresh G-buffer of sufficient size before reserving a slot or
recording NGX work. If the host discards a list after this input check fails, the evaluator
has no ticket to wait for. Once recording starts, even a failed evaluation needs its marker.

Each RR recording ends with a D3D12 WriteBufferImmediate MARKER_OUT to its own readback word.
Each of eight descriptor sets stays reserved until its own marker arrives. A delayed or
unsubmitted list pins its slot. Later recordings skip it and keep using the remaining sets.
Retired features and guide textures wait for all pending tickets in their lifetime, from
creation through retirement. A missing older ticket cannot retain newer generations.
Neither elapsed time nor a later submission proves that a missing list was discarded.

If all eight slots are pending, markers are unavailable or the 32-bit sequence is exhausted,
the game uses its own DLSS. Only a matching write releases a slot during operation. Device
shutdown still assumes the host has drained GPU work.

`rr_completion_test` covers reversed completions, 10,000 recordings with a hole and counter
exhaustion. `rr_test` holds the first D3D12 list across five laps of the other seven sets,
then submits it and verifies that the reused word cannot falsely signal completion.
It discards eight frames without a fresh base pass and verifies that all eight slots remain
available. It then fills the ring, submits just the last recording and requires RR to resume
on the same device while the other seven slots stay pinned.

It also discards eight recorded evaluations without submitting them, checks that the next
frame falls back because the ring is full, shuts down the evaluator and requires a fresh
successful evaluation. This runs twice on the same D3D12 device with the game closed.
Shutdown clears the NGX parameters and initialization state together. Only teardown with
the old lists discarded or idle can release outstanding slots. Never reclaim them on a timer.
This test does not simulate a driver reset or physical device removal.
The Chapter 12 measurement on this PC peaked at two outstanding recordings.

## Goal

Let NPC Motion run DLSS Ray Reconstruction (RR) instead of the game's DLSS Super Resolution (SR), switchable live, so
that the random per-pixel noise of screen-space effects is denoised instead of upscaled: Shader Injector's one-ray SSGI
and SSR and its contact shadows. SR treats that noise as detail or rejects it, so it boils (2026-11-08 at the Costa del
Sol bar: `captures/noise/2026-11-08-costa-bar*`, `tools/noise_session.py`). If RR cleans it, Shader Injector's
stronger reflections (its x100000 SSR weight, cut to x100 that day to stop the boiling) may come back.

## Why it can work here

- The game ships RR: `Engine/Plugins/StreamlineSubset/Binaries/ThirdParty/Win64/nvngx_dlssd.dll` 310.3.0 (with
  `sl.dlss_d.dll`), unused by the game itself.
- NPC Motion already wraps the game's NGX `CreateFeature` and `EvaluateFeature` (`src/dlss_probe.cpp`) and sees every
  input of the SR evaluation (colour, output, depth, motion vectors, jitter, reset, scales, pre-exposure).
- The driver's `_nvngx.dll` exports `NVSDK_NGX_D3D12_AllocateParameters`, `GetCapabilityParameters`,
  `CreateFeature`, `EvaluateFeature`, `ReleaseFeature` and `DestroyParameters`: the add-on can create an RR feature in
  the game's NGX context with the SDK's headers only (no static library, no second `Init`).
- `Persona3ReloadDLSS` (Unreal 4.27) has a working RR integration (`src/dlss.cpp`, `src/rr_guides.hlsl`). There RR cut
  foliage flicker about 3x (temporal deviation 1.12-1.28 -> 0.41-0.43) and cost about +1.9 ms of GPU time over SR at
  4K Performance on the same PC (RTX 5070 Ti); flat textures about 10% softer.

## Design

1. **Evaluation.** In `EvaluateFeatureHook`, with RR on, the game's SR call is replaced by: our guide pass, then RR's
   `EvaluateFeature` on the same command list with the game's inputs (colour, output, depth, motion vectors, jitter,
   motion vector scale, reset, render subrect, pre-exposure as NPC Motion passes it, frame time), our guides and the
   view matrices. Any failure falls back to the game's SR call for that frame (logged once, counted).
2. **Feature.** Any render size up to the output's works (2026-12-25; the sizes seen in the game are in recon.md, "Dynamic
   resolution limits"). RR takes frames of one size, so with two different dynamic resolution limits the upper one is
   held at the lower while RR runs (`HoldRenderSize`, the render thread's copy of the variable alone), and another
   size must come 20 evaluations in a row before a feature is made for it (`SizeStays`). Created at the first RR
   evaluation and again when the output size, the render size or the mode changes, with the create flags of the game's SR feature (as `CreateFeatureHook` sees them), denoise mode DLUnified,
   roughness packed in the normals' .w, hardware depth, the model asked by name for every mode ("Presets" below;
   before 2026-11-20 NVIDIA's default, which in the game's own 310.3.0 is the older D). At its creation the log names
   the model and why, and the Ray Reconstruction library loaded with its version. Released when RR is switched off for a while, at shutdown and before the game's
   NGX goes away.
3. **Guides** (port of `rr_guides.hlsl`, with this game's G-buffer as Shader Injector's 1.0.0.5 decoder reads it):
   GBufferA = normal x 0.5 + 0.5 and, in .a, the packed specular; GBufferB = metallic, -, roughness, shading model
   (low 4 bits of .a); GBufferC = base colour, material AO. Diffuse albedo = base colour x (1 - metallic); specular
   albedo = EnvBRDFApprox2(F0, roughness^2, N.V) with the fork's F0: dielectric = clamp(s < 2/3 ? 0.06 s : 0.36 s -
   0.20, 0, 0.16) of s = GBufferA.a, F0 = dielectric + metallic x (base colour - dielectric); world normal with the
   linear roughness in .w. Unlit pixels (shading model 0: sky, cleared) get NVIDIA's defaults. Hair (shading model
   7) keeps the normal across its strand that faces the view in GBufferA (stock Unreal 4 keeps the strand there), and
   takes the game's fixed roughness 0.48; skin's roughness x 0.93655 and the eye's metallic 0, as the game decodes them.
4. **G-buffer.** Found at the base pass: the render target set with the scene colour, GBufferA-E and velocity,
   recognised by count, size and formats (logged on first sight). States followed through barriers as in P3R; the
   guide pass reads them at the evaluation.
5. **Matrices.** TranslatedWorldToView (View rows c20-c23) and ViewToClip (c36-c39) join the View values NPC Motion
   already reads every frame (`TakeView`; whose frame they are: "Which frame it is" below); layout from Shader
   Injector's 1.0.0.5 includes.
6. **Jitter.** RR wants at least 32 jitter phases: `JitterPhases=32` is already the user's setting.
7. **Settings.** `RayReconstruction` (-1, the default: while Ray Tracing's lighting is on, by the link
   `LightingWanted` (`common/links.hpp`), since 2026-12-26; 1 always, 0 never; the overlay's checkbox decides for the
   session), `RayReconstructionKey` (0 = none; F13 = 124 for scripted A/B tests, a key the user's keyboard doesn't
   have); counters and the RR status in the overlay and ReShade.log.

## Stages and checks

Stage 1, development build, one game session at the Costa del Sol bar (install needs the user's OK):

- [ ] The RR feature is created in the game's NGX context (log: success). If NGX says the feature isn't found,
      `nvngx_dlssd.dll` isn't on the game's NGX search path: put the game's own copy next to the executable (game
      folder change: OK + backup) and retry.
- [ ] The base pass's G-buffer is found (log: formats and sizes); guides dumped once and checked offline: diffuse
      albedo = base colour on non-metals, unit normals, plausible roughness, hair normals smooth over the head.
- [ ] With RR on, RR runs every frame with 0 fallbacks; switching back to SR works (reset on each switch); no NGX
      errors in ReShade.log; frame generation still works.
- [ ] Noise A/B with the RR key (noise_session-style bursts, A/B/A): floor flicker p99 with RR at most SR's; dots on
      hair not worse; no new artifacts on the soft-edged hair fringe, character outlines, fog, transparency, HUD.
- [x] Shader Injector's SSR temporarily back at x100000 (its menu): RR's floor flicker p99 within 20% of SR's at x100,
      and the glossy window reflections kept. If so, recommend the stronger reflections with RR. (Third session:
      preset F at x100000 has half the floor flicker of SR at x100, reflections kept; static camera only.)
- [x] Cost: PresentMon GPU busy, RR vs SR at the same spot (expected +1.5-2.5 ms at 4K Performance). (D +1.5 ms,
      F +2.0 ms.)
- [ ] Reflections in motion: a scripted camera pan at the glossy floor, SR vs RR at x100000; how long the reflection
      takes to settle after the pan stops, and whether it trails (see Risks).
- [ ] Sharpness: Laplacian energy of flat textures, RR vs SR; then the user's eye.

Stage 2: user-facing setting and defaults from stage 1, docs (README, shipped ini, release notes), release with the
user's OK.

## Results so far

Offline (`tests/rr_test.cpp`, RTX 5070 Ti, 2026-11-08): every check passes with the game's nvngx_dlssd.dll 310.3.0
(default preset D) and with the driver's built-in 310.9.0 (`--dlss-folder-only`, default preset F, "RR2" = DLSS 4.5
Ray Reconstruction).

In game, Costa del Sol bar, 2026-11-08 (3cae70f; `captures/rr/2026-11-08-costa-bar-guides`,
`captures/noise/2026-11-08-costa-bar-rr`, `captures/perf/2026-11-08-costa-bar-rr`):

- The game's NGX loads the game's own `nvngx_dlssd.dll` 310.3.0 from its Streamline folder, so NVIDIA's default is
  preset D (DLSS 4's first transformer), not F. Preset F needs a 310.9 or newer nvngx_dlssd.dll where the game's NGX
  looks, or NVIDIA's own override.
- The base pass binds 7 targets: scene colour RGBA16F, GBufferA R10G10B10A2, B and C BGRA8 (C sRGB), D and E BGRA8,
  velocity R16G16_UNORM: Unreal's order, recognised as intended. The guides look right on screen (base colours,
  normals, roughness, metals' specular).
- Open: at the first evaluation the G-buffer was still tracked as a render target (0x4): no transition to a shader
  resource state reached OnBarrier after the base pass. Either the game's barriers don't reach it, or the targets are
  bound again later in the frame. The guides read correctly anyway; to be checked with a barrier log before release.
- RR ran every frame, no fallbacks, view matrices read (ViewToClip 1.732 / 3.079: 60 degrees at 16:9).
- Flicker (temporal deviation of PQ luminance, the calmer of two windows per state): whole-frame median 0.0011 ->
  0.0005; 99th percentile on the left floor 0.0033 -> 0.0012, the wooden floor 0.0042 -> 0.0012, the ceiling 0.0072 ->
  0.0012. Characters (all animated, so partly motion) flicker more with RR, and RR is visibly softer on them (hair
  strands, the sword's engraving, a face).
- Cost: GPU busy 10.74 -> 12.24 ms (+1.5 ms), 72.0 -> 64.5 fps at that spot.

Second session, same spot (1b08a37, the game's nvngx_dlssd.dll replaced by NVIDIA's 310.9.1 with the user's OK, which
the game's NGX loaded: preset F, DLSS 4.5 Ray Reconstruction; `captures/noise/2026-11-08-costa-bar-rr-f`,
`captures/perf/2026-11-08-costa-bar-rr-f`):

- Flicker, game's DLSS -> preset F: whole-frame median 0.0012 -> 0.0006; 99th percentile left floor 0.0032 -> 0.0018,
  wooden floor 0.0040 -> 0.0026, ceiling 0.0077 -> 0.0021 (D left a little less: 0.0012), the back wall and windows
  behind Cloud 0.0093 -> 0.0061 (D made it worse). The flicker F adds (0.00037) is below the A/A floor (0.00046);
  D's was above it. Characters are as crisp as with the game's DLSS (Cloud's hair, the sword's engraving, a face),
  where D was soft.
- Cost: GPU busy +2.0 ms (D +1.5), 72.0 -> 64.3 fps (the spot is close to CPU-bound).
- The barrier trace: the base pass is recorded on about ten worker threads; the main (RHI) thread records the
  G-buffer's transitions (0xC0 -> 0x4 at a frame's start, 0x4 -> 0xC0 after the base pass), the DLSS call and the
  present. The game's 0x4 -> 0xC0 sometimes comes before the DLSS call and sometimes after it in recording order,
  so the state seen in recording order is not the state the GPU has at DLSS (the game resolves some transitions when
  it submits). In one of three traced frames the pass therefore saw 0x4 and issued its own 0x4 -> 0xC0 -> 0x4, which
  left the targets in the wrong state. The G-buffer only ever alternates between 0x4 and 0xC0 and the lighting reads
  it before DLSS, so at DLSS it is 0xC0 on the GPU: the fix is to issue no G-buffer barriers at all.

Third session, same spot (9f9835d, preset F; Shader Injector's reflection include at x100, then at x100000 by its
menu's Recompile All, hair excluded in both, then back to x100; `captures/noise/2026-11-08-costa-bar-ssr-x100-rr`
and `-ssr-x100000-rr`, A/B/A with the RR key, the calmer of two windows per state):

| 99th percentile of flicker | SR x100 (installed) | RR x100 | SR x100000 | RR x100000 |
|---|---|---|---|---|
| left floor, glossy | 0.0034 | 0.0012 | 0.0063 | 0.0017 |
| its window reflection (1380-1700 x 1150-1700) | 0.0031 | 0.0012 | 0.0099 | 0.0021 |
| wooden floor, right | 0.0046 | 0.0032 | 0.0039 | 0.0025 |
| ceiling | 0.0072 | 0.0020 | 0.0081 | 0.0027 |
| back wall and windows | 0.0094 | 0.0080 | 0.0181 | 0.0093 |

- Median flicker on the floors 0.0012 / 0.0006 / 0.0012 / 0.0006. RR at x100000 is calmer than SR at x100 everywhere
  measured, and equal on the back wall.
- The look (`floor-dlss-vs-rr-x100-x100000.png`, grayscale flicker maps `floor-flicker-dlss-vs-rr-x100-x100000.png`
  in the x100000 folder): at x100000 SR turns the window reflection into sparkling grain that changes every frame; RR
  shows a smooth reflection with the floor's ripples that stays the same from frame to frame. At 2x zoom RR's
  reflection looks slightly painted, with small stair-steps along the ripples. At x100 the floor shows almost no
  window reflection with either.
- RR's reflection is brighter: the reflection patch's mean (SDR preview) is 0.308 / 0.312 / 0.366 / 0.393. SR's
  neighbourhood clamp probably throws away part of the sparse bright samples that RR keeps; not proven from screen
  captures.
- Conclusion: with RR F on, Shader Injector's own x100000 works without the boiling. With RR off it boils as before, so
  the two settings go together. Not covered: camera motion (all static camera).

## Risks

- RR is trained on ray-traced noise. Screen-space noise looks alike per pixel, but its disocclusions differ (P3R mixed
  RR with Unreal's screen-space AO without trouble).
- The soft-edged hair fringe (Vegetation and Hair Fix) is blended into the colour before DLSS while the guides show
  only the opaque core: RR may smear or drop the fringe.
- RR replaces SR's preset: the user's SR preset choice doesn't apply under RR.
- Model selection (2026-12-20, `src/rr_preset.hpp`). `RayReconstructionPreset=Auto` requests F,
  the [310.9.16 RR guide](https://github.com/NVIDIA/DLSS/blob/v310.9.16/doc/DLSS-RR%20Integration%20Guide.pdf)
  default, on every GPU with a compatible runtime. D and E remain available. E is the variant for a
  depth-of-field guide, which we do not provide. The library guard below still applies. Check NGX's model
  line at creation, since the NVIDIA app can override a hint. Use `rr_test` with no preset and with
  `--preset D`, `--preset E`, and `--preset F` to exercise the four paths.
  The previous note misattributed a large general 3090 penalty to
  [TechSpot](https://www.techspot.com/article/3164-nvidia-dlss-45-ray-reconstruction/).
  RR cost changes with render size. On our RTX 5070 Ti, isolated 4K DLAA passes took 12.66 ms for F
  vs 14.50 for D. At 4K Performance those times were 4.00 and 3.51 ms. NVIDIA's Performance-mode
  table also gives no consistent generation cutoff for F. We did not benchmark older cards locally.
- SR has a separate policy. See [the model and HUD tests](dlss-models.md) for Rebirth's original E
  hints, automatic selection, timing method and the limits on verifying FG preset B.
- The library: on 2026-11-20 NVIDIA's newest is SDK 310.9.16 (2026-10-16, bug fixes; preset F came with 310.9.1, no
  later preset). Its `nvngx_dlssd.dll` (48,343,664 bytes, NVIDIA-signed, the SDK release's own file) replaces the
  310.9.1 in the game's StreamlineSubset folder, where the game's NGX loads it from; the driver also keeps its own
  copies (built in 310.9.0; fetched over the air 310.9.16, a 79.7 MB package). `tools/fetch_dlss_sdk.ps1` pins
  310.9.16 for the headers and the test's library.
- The library a player has (2026-12-13, FF7RebirthMods' `RayTracing/docs/plan.md`, stage 8 item 2): the game's NGX
  takes the Streamline folder's file alone (not one put beside the exe or in the DLSS plugin's folder, not the
  driver's newer own), so without ours a player runs the game's 310.3.0. Asked for F, a model it does not have, it
  takes B and the picture is black with specks; `PresetForLibrary` (`src/rr_preset.hpp`) asks a library only for
  what it has (F from 310.9, E from 310.3), so 310.3.0 gets D, by the loaded library's version, or where NGX loads
  it at the creation, by its version after it, the feature made again. Offline (`rr_frames --dlssd <folder>`) D
  through 310.3.0 had 1.3-3.9x F's fireflies; E more than D. In the game (2026-12-25, D asked of 310.9.16, the cabin's
  close-ups under PT and RT) faces and eyes are as clean with D as with F, and white cloth in shade keeps its grain
  (RayTracing's recon.md, "White cloth").
- Reflections in motion: we don't give RR its optional reflection inputs (`DLSSD.SpecularHitDistance` or
  `GBuffer.SpecularMvec`; the reflection is Shader Injector's, and its hit distances never leave its shaders), so a
  moving camera may make strong reflections (x100000) trail or lag.
- A second NGX feature in the game's context: release it before the game's NGX shuts down (device loss, exit).

## The specular hit distance from FF7RebirthRayTracing (2026-11-27)

NVIDIA's DLSS-RR Integration Guide (3.4.9; `third_party/dlss/doc`, fetched with the SDK) names the specular hit
distance, or specular motion vectors, as what reflections need to be denoised in motion; this evaluation gave neither.
Our ray tracing's reflections (FF7RebirthRayTracing, its "RR form": every pixel's own ray a frame, nothing averaged)
now write each pixel's first hit distance (R32_FLOAT, world cm, 65504 at the sky, in NON_PIXEL_SHADER_RESOURCE) and
export it as `FF7RT_SpecularHitDistance`; `RayTracingHitDistance()` in `src/ray_reconstruction.cpp` takes it from that
add-on's module at each evaluation and passes it as `pInSpecularHitDistance` beside the matrices already given. None
is given while that add-on is absent, its RR form's reflections are off, or its count of writes has not moved for two
evaluations; the log says when it starts and stops. rr_test passes unchanged (no ray tracing add-on there: none given).

## Offline on our ray tracing's frames (2026-12-05)

`tests/rr_frames.cpp` (with `rr_test`, sharing `tests/rr_harness.hpp`: the device, NGX initialised as the game's, the
game's super resolution feature) runs `npcmotion::rr::Evaluate` over colour frames written offline from a RenderDoc
capture, as the game calls it: the capture's depth, G-buffer A, B and C, its View's matrices, jitter and pre-exposure,
motion vectors 0, the colour packed to R11G11B10 as the game's upscaler input, and the specular hit distance through
`npcmotion::rr::SetTestHitDistance` (a test hook beside `RayTracingHitDistance()`; `--no-hit-distance` gives none).
FF7RebirthRayTracing's `probes_test --rr-frames` writes the frames (see the [offline commands](../../RayTracing/docs/rr-offline.md) and results in
its docs/plan.md, "Ray Reconstruction offline"). The camera is still: what RR does in motion is not tested here.

## The view before a camera cut kept (2026-12-06)

The game resets DLSS's history at each camera cut: two evaluations as the pause menu opens (the camera to the menu's
stage) and two as it closes (back to where it was). With our ray tracing's light, a history started again is noisy
and patchy for a second or two (RayTracing/docs/plan.md, "Session 96": 47% of the hall's tiles more than
5% off 1.2 s after the menu, against 16% at rest), although after the menu the world and the camera are as before it.
So `RayReconstructionKeepView` (default 1; 0: one feature, its history reset at each cut, as before) keeps the view
before a cut. A second Ray Reconstruction feature is made at the first cut (464 MB of video memory at 1920x1080 ->
3840x2160, measured by rr_test), only on a card with room for it: 8 GB and sixteen times the feature's size, so 16 GB
at 4K output, 12 GB at 1440p, never 8 GB. As a cut's run of reset frames starts, the view with the longer history is kept with
its last frame's camera (the world's: at the menu's opening the view before the cut, at its close the one kept at the
opening, not the menu's), and the run's frames go to the other feature, reset as the game asks. The first frame after
the run decides: where the cut began in another view than the kept one (the menu's close), and its camera is the
kept one's (every matrix entry within 1e-4, the translation within 1 mm), the kept history resumes there, with no
reset; otherwise the new view goes on from the run's frames. A cut that ends where it began (the game resets its
history with the camera unmoved) starts that view anew as the game asks and drops the history kept of it (the first
build of this rule resumed it, and rr_test's reset before its menus caught that). The decision waits
for the run's end because the camera read in its first frame can still be the one before the cut (FF7RebirthRayTracing
session 97: at the menu's close 29 m from the world's, the menu's stage; the first build decided there and never
resumed), and after the run it waits for a frame whose camera was read that frame (at a character draw before the
evaluation), at most 90 frames: session 98 found the screen black for a few frames after the close, no character
drawn, and the camera read still the menu stage's at the run's end; those frames go on in the run's feature. Both are
forgotten when the game makes its DLSS anew or Ray Reconstruction is switched off. The log has a
line as each run starts (which view was kept) and one as it ends (resumed, or a new view, with how far the kept
camera was).

**Only a world that stood still (2026-12-24).** The view's camera was all that was compared, and two cuts passed that
are no pause menu. A scene that cuts from one speaker to the other and back to the same camera resumed a history of
seconds before: right for the walls, but with the first speaker's old face under the new one. And after a load no
camera is read (its pictures have no character), so the wait of 90 frames ended with the last camera compared with
itself: twice in the logs the title's 3,080 frames came back for the first picture of a cutscene. A history now
resumes only with a camera read that frame and the world's clock (`View_GameTime`) within 0.25 s of where it was, and
a cut keeps the view just left, not one the world has moved on from. rr_test has a conversation and a load for it.

`FF7NM_CameraCuts` (exported by `src/dlss_probe.cpp`) counts the cuts, a run of the game's evaluations with its
history reset, as the run's first is evaluated: FF7RebirthRayTracing reads it each present, and at a cut out of a view
its scene did not fit (the menu) takes the menu's stage out of its scene at once, so that the first frame after the
menu is lit by our ray tracing and continues the kept history. `FF7NM_InCameraCut` says whether the latest evaluation
had the game's reset (the run still going): the game draws the menu's last frames in its reset run (both frames of the
close's), and FF7RebirthRayTracing keeps the menu's stage out of its scene until the run is over (its build 63b).

rr_test checks it on the game's own Ray Reconstruction: view A's input a fine checkerboard of light under stronger
noise (no jitter: the pattern is fixed to the render's pixels), 40 frames after a reset with the camera unmoved, a cut
to a darker view B 5 m away for 20 frames, a cut back, and the same menu again; each cut's first frame has the camera
before it, as the game's, and the close's run is followed by 4 black frames whose camera is not read that frame (the
menu stage's still). After 40 frames the pattern is resolved to 0.183 (0.4 in the input); the first frame after
the cut back has 0.184 with the view kept, after the second menu 0.195, and 0.000 with `RayReconstructionKeepView=0`;
the level 0.503 and 0.491 (0.5 in); the log has the reset in place started anew once and the history resumed twice.

## Which frame it is: frame generation and shots without people (2026-12-25)

Everything here that is a frame's was once told by ReShade's present. With DLSS Frame Generation a present comes for
every shown frame, from Streamline's own thread, in the middle of the recording of the game's next one. At 4x (53
rendered frames a second, 212 shown) that made four faults:
- Ray Reconstruction was told 0.21 to 0.35 ms a frame, the time between two presents, instead of 19. It is now the time
  from evaluation to evaluation (`FrameTime`).
- It got the camera and the pre-exposure read last, mostly another frame's. An evaluation now finds its own View by the
  jitter: `Jitter.Offset.X/Y` is `View_TemporalAAParams.zw` to four decimals (`ViewOf`; 204 of 204 logged).
- The sets of bone buffers that say whose animation stood still were split by a present, or two frames' ran together.
  They now go by the number in the View bound to each draw (`View_FrameNumber`, `BonesOf`).
- The hair fix cleared its fringe at the present, and gave its copy of the colour by the present's number. A frame of its
  now begins where the game clears the scene depth it draws against, and a copy is given once.

And with or without it, the View was read at characters' draws alone. A shot of a hotel or a beach had the camera and
the pre-exposure of the shot before it (41 of 1,800 frames of Chapter 6's opening), as had the title and every load. Now
any draw that fills the G-buffer serves (`SeekView`): a View is told from the other constant buffers by its two
matrices, three axes at right angles and a projection whose w is the depth. In the same opening at 2x all of 14,400
evaluations had their own frame's camera. The log says so every 1,800: "N of M evaluations used measured frame time, K
their own frame's camera".

## The colour before transparency: soft hair over a surface with history (2026-12-06)

(Since 2026-12-27 the Vegetation and Hair Fix puts all hair together from layers and has no fringe: its
`docs/layered-hair.md`. With that this guide makes no difference to still hair: 84.0 with it, 84.1 without.)

The Vegetation and Hair Fix blended the thin parts of hair and fur (its fringe) over the lit scene after the fog pass.
Where a fringe overhangs a head the G-buffer holds what is behind it, so our ray tracing lights the plants or wall
there, and as the hair moves over them their colour keeps changing: Ray Reconstruction keeps no history there and a
rare noisy ray shows through the hair as a sparkle (RayTracing/docs/plan.md, "The hair sparkles' cause":
a man's curly hair at the bar, 0.40-1.97 lonely specks a frame against the game's own lighting's 0.17-0.90). NVIDIA's
answer is the colour before transparency (DLSS-RR Integration Guide 3.4.11, `pInColorBeforeTransparency`): the noisy
colour before any transparency, in the colour's format, so that what a transparency adds is told apart from the
surface below, whose history is kept. `RayReconstructionTransparencyGuide` (default 1) gives the hair fix's copy of
the scene colour as it was right before its fringe (its export `FF7VH_AcquireColorBeforeSoftEdges`, which NPC Motion calls
at each evaluation with its colour's DXGI format; the call asks for the copy, and the hair fix stops making it 32
presents after the last call). The game can switch its upscaler input
from R11G11B10_FLOAT to RGBA16F for a single frame at a camera cut. It chooses after the blend. Using the
previous evaluation's format lost the guide on 23 transitions in the Chapter 12 flight, with both DLSS
310.3.0 and 310.9.16. The mismatch guard correctly withheld those copies. RR still ran.

Composite now writes the pre-fringe pixel to two typed UAVs before its first early return for a valid pixel.
This shares the scene read with the blend and removes the separate snapshot dispatch. Both textures persist
across format changes. Relative to a single packed copy this costs another 8 bytes per render pixel, about
16 MiB at 1920×1080 and 63 MiB at 3840×2160. The export chooses the current format at evaluation and gives
each copy once: a frame without a blend finds none. The consumer still rejects a different format or extent. Allocation failure can leave
one format unavailable. The other remains usable. Retire both copies when the request expires or the view
resizes. The log's cumulative transparency counters count inputs to successful evaluations only.

Run `softedges_test.exe` for a synthetic fringe, alternating formats, a stale frame, a disabled request,
re-enabling the guide and resizing. For an uninterrupted flight, run
`python tools/check_lighting_session.py --flight <ReShade.log>` from the repository root. It compares
successive counters after the first guide, discards the lighting interval overlapping the load and requires
both input formats in the remaining sample. Use the [lighting report](../../RayTracing/docs/state.md) for
measured coverage. `RayReconstructionTransparencyGuideKey` (test sessions use 233) toggles the guide.

Guide view 5 (`RayReconstructionGuide=5`, or `RayReconstructionGuideKey` five times) shows where the colour and the
colour before transparency differ, grey by the relative difference (white: 25% or more). At the bar (2026-12-06) the
frame is black but for every character's hair fringe, the game's glows (the floor lights, the neon strip, a sign),
and the player character's body and NPCs' arms while they move, in a fine speckle on textured cloth and solid on a
fast arm; standing still the player's body is black. So the game does something to moving characters between the
fog pass and its upscaler input (its motion blur, traced 2026-12-29: "The blur guide" below). Over the whole frame in three rounds of the
guide on and off (32 frames each, 4K tiles of 240 x 216), no tile flickered more with it in every round and the
level is unchanged (median ratio 1.000; the two tiles past 5% in every round were a moving arm and the player
turning). The man's hair: lonely specks 0.53, 0.33, 0.77 a frame with the guide against 1.57, 0.87, 1.13 without (the
game's own lighting's range); the window's median 0.98, 1.10, 0.98 nits against 0.96, 0.98, 0.92 (his gestures move
it; the frame's level is unchanged).

**Frames without it (2026-12-09).** In a 37-second run with turns the log's line about the guide went off and on for
single frames, 2 to 14 times ("no soft edges blended this frame"), sometimes every other frame for a quarter second.
The hair fix had left its blend out in those frames: the game there takes the scene colour out of the render-target
state right after the fog draw (to 0xC0, a shader resource), before any command the blend can run at, and the blend
ran only on a render target. So those frames showed hair without its soft tips, and Ray Reconstruction got no colour
before transparency. The blend now takes the scene colour in whatever state it is in
(`VegetationAndHairFix/src/addon.cpp`, `RunPendingComposite`); two runs after: no frame without the blend, the
guide's line written once, and the hair fix's log names the other state the first time it blends in it. Its log also
counts frames with fringe drawn and none blended (a warning once in 600 frames).

## The subsurface guide: skin's light blurred before Ray Reconstruction (2026-12-09)

The game's subsurface pass (skin and eyes; RayTracing/docs/recon.md, "The subsurface pass and Ray Reconstruction")
blurs those pixels' diffuse light at half resolution before the upscaler's input. With our ray tracing that light
is one sample's noise a pixel, which Ray Reconstruction takes out where it sees it; blurred first it arrives as soft
blotches a few pixels wide that only many frames of history average away, and a camera cut's first frames have none
(the user's note of 2026-12-08: "Noisy on people's skin, more so on camera cuts but even just normally too").
NVIDIA's answer is the screen-space subsurface scattering guide (DLSS-RR Integration Guide 3.4.12,
`pInScreenSpaceSubsurfaceScatteringGuide`): luminance(colour after the pass - colour before it), its luminance
(r + 2 g + b) / 4, one FP16 channel of the input's size, exactly 0 on every pixel without a subsurface material.

`RayReconstructionSubsurfaceGuide` (default 1) gives the ray tracing's texture (its export `FF7RT_SubsurfaceGuide`,
`common/links.hpp`), made right after the game's recombine draw from that draw's own inputs and output. The call at
each evaluation is what keeps it made, and it comes with the count of passes that wrote it: only a texture written
since the last evaluation is given, as a frame with no skin on screen has no such pass and the last frame's guide
would be of another picture. The log says when it starts and stops being given (the first 20 times); a guide of
another size than the colour is not given (a warning names both).

Guide view 6 (`RayReconstructionGuide=6`, or `RayReconstructionGuideKey` six times) shows it: mid grey where the pass
changed nothing, lighter where it added light and darker where it took light away (the change against the pixel's
own luminance, twice over), black while no guide is given.

Guide view 7 (`RayReconstructionGuide=7`) shows the colour itself as Ray Reconstruction gets it, at the render size,
noise and jitter included. Filmed beside the ordinary picture it tells a fault of the lighting (in both) from one
Ray Reconstruction makes (in the picture alone).

Guide view 8 (`RayReconstructionGuide=8`) shows the blur guide the same way as view 6 shows this one.

Measured with the ray tracing's own changes for skin (its docs/recon.md has the table): the blotch on the player
character's skin in a cut's first frame, 2.41 thousandths of PQ with the build before, 1.53 with the guide alone,
0.66 with the ray tracing's more rays for skin beside it; the game's own lighting 0.44, and for the skin's
brightness ours is then at the game's level.

## The blur guide (2026-12-29)

The game blurs its picture before the upscaler: a cutscene's depth of field, then the motion blur (RayTracing's
docs/recon.md, "What the game blurs before the upscaler"). With our ray tracing the picture there is one sample's noise
a pixel, and a blur makes streaks and soft spots of it, which Ray Reconstruction keeps as picture: the grain on Cloud
in the cockpit of Chapter 10 (the user's note of 2026-12-29). NVIDIA's guide for it is the one for depth of field
(DLSS-RR Integration Guide 3.4.13): luminance(colour after the blurs - colour before them), its luminance
(r + 2 g + b) / 4, one FP16 channel of the input's size, exactly 0 where they changed nothing.

`RayReconstructionBlurGuide` (default 1) gives the ray tracing's texture (its export `FF7RT_BlurGuide`,
`common/links.hpp`): the colour is kept before the frame's first blur and compared with what the upscaler is given.
Only a guide made in this frame is given; the log says when it starts and stops being given.

It helps and is not enough: in the same scene filmed with it and without it the grainy share of the worst picture went
from 40% to 7%, but fast turns still left streaks on Cloud's collar and sword. So the motion blur moved:

## The motion blur after it (2026-12-29)

`RayReconstructionMotionBlurAfter` (default 1): Ray Reconstruction is given the colour from before the game's motion
blur, and the blur is made on its output, at the size of the screen. That is the order NVIDIA recommends for post
processing, and Unreal's own. The ray tracing does both (`FF7RT_BeforeMotionBlur`, `FF7RT_MotionBlur`;
`RayTracing/src/reconstruction/motion_blur.hpp`), from the game's own velocity textures and length limit, so what is blurred and how
far stays the game's; its samples lie at even steps, as nothing after it would average the grain of random ones, and each
pixel has the motion of the nearest surface beside it, or the tips of moving hair keep sharp dots. The
depth of field stays before Ray Reconstruction, with the guide above: made after it, the sharp edges in front of a
blurred ground would shake with the upscaler's jitter.

A frame whose motion blur was not found, or drew into another picture than the upscaler's input, is given as the game
made it. While a guide view is shown the blur is left out. Transparency's guide and the blur guide are made against
the colour that is given, so with this on the blur guide holds the depth of field alone.
