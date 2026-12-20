# Ray Tracing's developers' settings

See [the shipping defaults](../FF7RebirthRayTracing.ini). The contract check compares
those keys with the code. In 0.2.0 the renderer requires RR and keeps the game's passes
available. It cannot enable path tracing, GI, extra local shadows, emissive lights or
reflections via old settings or hotkeys alone. Those experiments require
`ExperimentalLighting=1` **and** their individual settings. The defaults in this file
refer to the current binary. For the earlier experiment use the archived revision.
Test hotkeys are listed in [the registry](../../docs/keys.md).

```ini
[FF7RebirthRayTracing]
; RequireRayReconstruction: 1 (the default) ours start at NPC Motion's DLSS Ray Reconstruction's first evaluation
; (BeginStart, src/addon.cpp: on a thread of their own; before it nothing of ours runs in the game's lists and the
; capture's memory is not made) and light only while it runs (FollowRayReconstruction: off at once where NPC
; Motion has it off, else after 30 frames of ours without it, back at its next evaluation, a line in ReShade.log
; each time). Only ExperimentalLighting=1 permits 0 for capture sessions without RR.
RequireRayReconstruction=1
; Ray-traced sun shadows (stage 2) and ambient occlusion (stage 3) in the game's picture. Every frame the scene (the
; environment captured so far, the characters and props drawn) is ray traced toward the sun, and the result replaces
; the game's shadow maps for the sun's light; and around every pixel, and the result replaces the game's AO, which
; the lights and the sky's and reflections' light read. F2 switches the lighting together. Individual keys are
; unbound by default. When the scene doesn't fit (pause or loading), the game retains its lighting regardless of what
; the keys say. Our AO is raw (a few rays a pixel, moving every frame): DLSS Ray Reconstruction (FF7 Rebirth NPC Motion's,
; RayReconstruction=-1 in the combined profile) denoises it with the rest of the picture. Once every LogSeconds seconds what it did is
; written to ReShade.log, and one frame's scene is checked against the game's depth.
; LampLog=1 also writes a line for each lamp the game draws, the first time it does (at most 256 a game): where it
; stands, its radius, colour and source (for test sessions; 0, the default, none).
LampLog=0
; Keep experimental lighting disabled in the release profile.
ExperimentalLighting=0
; Capture=0 disables scene capture and traced lighting.
Capture=1
; 1: our sun shadows at the start (0: the game's at the start); the key switches them (0: none; 46 =
; Delete). The hybrid mode's: in the path-traced mode the switch changes nothing seen.
SunShadows=1
SunShadowsKey=0
; Ray-traced shadows for the game's lamps. 1 (LocalShadows): the lamps the game shadows by shadow maps are ray traced
; instead, their edges as soft as the lamp's source is large (its rays move every frame; DLSS Ray Reconstruction
; denoises them). LocalShadowsKey switches them (0: no key). LocalShadowsUnshadowed=1 shadows the lamps the game never
; shadows too: those at least MinRadius cm in radius within MaxDist cm of the camera, the nearest each frame, at most
; MaxCount of them and MaxScreens screens of their boxes (about 0.02 ms a lamp and 0.06 ms a screen at 4K with DLSS
; Performance). A ray stops Clearance cm short of the lamp's point (UnshadowedClearance for the lamps the game never
; shadows), and at least 1.2 x its source's radius, so the lamp's own fixture does not shadow its light.
LocalShadows=1
LocalShadowsKey=0
LocalShadowsUnshadowed=0
LocalShadowsClearance=0
LocalShadowsUnshadowedClearance=25
LocalShadowsUnshadowedMinRadius=250
LocalShadowsUnshadowedMaxDist=10000
LocalShadowsUnshadowedMaxCount=32
LocalShadowsUnshadowedMaxScreens=8
; FaceShadows: 1 the faces cast our shadows (the sun's, the lamps' and the AO's): the game leaves every face, the eyes
; and lashes (and some characters' heads whole) out of its shadow maps; 0 (the default) as the game. FaceShadowsKey
; (tests) switches them (0: none; 225, an OEM key of no US keyboard, which the session tools press).
FaceShadows=0
FaceShadowsKey=0
; Where the sun's rays start, in cm: off the surface along its normal (plus NormalScale per cm of distance from the
; camera), toward the sun, and for hair toward the sun only (strands nearer than this do not shadow each other).
NormalBias=2
NormalScale=0.002
LightBias=1
HairBias=8
; 1: our AO at the start (0: the game's at the start); the key switches it (0: none; 45 = Insert).
; The hybrid mode's: in the path-traced mode it only leaves the game's AO chain undrawn.
RtAo=1
RtAoKey=0
; AoRays is for the non-RR sampling pattern. The release profile uses RrAoRays, below.
; Radius is in centimeters. A hit at distance t occludes by 1 - (t / AoRadius)^2.
; Five meters darkened entire interiors in Kalm. The default keeps AO close to contact points.
AoRays=2
AoRadius=150
; Where the AO's rays start, in cm: off the surface along its normal, plus AoNormalScale per cm of distance (the
; sun's; at twice that the rays miss what touches the surface: feet on the ground).
AoNormalBias=2
AoNormalScale=0.002
; Ours is the sky's visibility (1: nothing within AoRadius); written into the game's AO as
; (1 - AoStrength * (1 - ours)) ^ AoPower: AoStrength below 1 lightens the occlusion, AoPower above 1 darkens it.
AoStrength=0.80
AoPower=1
; Path Tracing (stage 7): ReSTIR DI local lights + soft-disc sun + Software-SER 3-pass indirect (SHaRC bounce cache +
; DDGI far-field + GGX specular + bake-floor exposure calibration). With experimental GI enabled, PathTraced=0 runs Hybrid RT (separate sun/local
; shadows, RT AO, per-pixel RR indirect, and GGX reflections). PathTracedKey switches between PathTraced and Hybrid RT
; (0: none; 231 in test sessions' ini).
PathTraced=0
PathTracedKey=0
; Ambient lighting & DDGI cascades: Gi=1 patches the composite and runs our SampleGI passes; GiOn=1 enables ours at
; startup (GiKey switches ambient lighting alone, 0: none). ProbeRays: rays per probe update (16-256).
; ProbesAoSpacing: AO radius multiplier while DDGI probes light directly (Low preset or RrForm=0).
; ProbesLamps=1: local lamps light DDGI probe rays. ProbesAdaptive=1: adaptive per-texel hysteresis.
; AmbientQuality (0=low DDGI probes, 1=medium, 2=high default, 3=ultra): active when ShowDebugState=1; release mode
; locks quality to High. AmbientQualityKey cycles it when ShowDebugState=1 (0: none; 112=F1).
AmbientQuality=2
AmbientQualityKey=0
Gi=0
GiOn=0
GiKey=0
ProbeRays=64
ProbesAoSpacing=1.0
ProbesLamps=1
ProbesAdaptive=1
; GlowLights: 1 in the path-traced mode, a prop that glows (a lamp's globe or bulb, a lantern's glass)
; lights what is round it as a light of its own shape, where a ray toward it meets it (docs/plan.md, stage 7 item 6);
; 0: a ray that meets it takes at most 8 nits of it, as before.
GlowLights=0
; Reflections & water: Reflections=1 patches the composite specular path and water reflections (0: game's SSR).
; EmissiveReflections=1 injects screen/prop emissive into SHaRC and specular reflections (EmissiveReflectionsCap: 0 auto,
; 255 unclamped). ReflectionsKey switches ours and the game's (0: none; 128=F17).
Reflections=0
ReflectionsKey=0
EmissiveReflections=1
EmissiveReflectionsCap=0
; SkipGamePasses=1 (experimental): where ours replace them, the game's SSR, AO and sun shadow projections are not drawn
; as well underneath (about 0.3 ms of GPU at The Hold's bar); where our scene does not fit the view (the pause menu) or
; ours are switched off, the game draws them as before. 0: the game's passes always drawn.
SkipGamePasses=0
; The RR form (docs/plan.md, stage 6, "Every effect as NVIDIA intends"): each effect as NVIDIA's DLSS Ray
; Reconstruction guide asks, each pixel's own samples every frame by white noise with nothing of ours averaged in
; front of Ray Reconstruction: the sun's rays at random points of its disc (soft shadows), the AO's by white noise,
; the ambient light each pixel's own ray (no screen probes), the reflections every pixel every frame with their hit
; distance handed to NPC Motion's Ray Reconstruction. RrFormEffects: which (a sum of 1 the sun shadows, 2 the AO, 4 the
; ambient light, 8 the reflections; 15 all). RrForm: 1 on at the start. RrFormKey switches it (0: none; 129 = F18,
; which the session tools press). RrFormHits: the ambient light's and the reflections' traced hits (with the bounce
; cache 1, the default: as near the path-traced reference as 2 and cheaper; without it 2, 1 being too bright there).
; BounceCache: 1 (the default) the bounce cache (docs/plan.md, "The indoor cost"): a ray's hit on the environment
; takes the light arriving there from a cache of cells on the surfaces the rays meet, kept over the frames, instead of
; tracing on or the cascades (The Hold's bar, session 86: 9.2 ms a present against 12.0 with two hits and no cache,
; and nearer the path-traced reference).
; RrCharacterHits: the characters' and detail pixels' own pass's traced hits (2: nearly free with the cache, and no
; cascades where their rays meet a character). BounceCacheKey (tests): switches between the cache with one hit and no
; cache with two (0: none).
; PropsAsEnvironment: 1 (the default) the characters alone take their own pass, a prop's pixels (stools, pots, plants)
; the environment's rays, which RR averages as it does the walls' (The Hold's bar offline: that pass 24% cheaper, the
; props nearer the path-traced reference); 0 the props in the characters' pass too. PropsKey (tests) switches it.
RrForm=1
RrFormKey=0
RrFormEffects=3
RrFormHits=1
RrRoughOneHit=1
RrAoRays=1
BounceCache=1
RrCharacterHits=2
BounceCacheKey=0
PropsAsEnvironment=1
PropsKey=0
; The RR form's ambient light on the characters and props, where Ray Reconstruction keeps little history, so a rare
; bright ray (the sky through an opening) shows as a dot. RrCharacterReach (0-7): their first ray traced 25 cm x
; 2^(code - 1) (3 = 1 m, the default), the far field past it from the cascades (smooth: no dots; hair ~17% darker than
; the path-traced reference); 0 their rays all the way. RrCharacterRays (1-15): their rays a frame (3, the default).
RrCharacterReach=3
RrCharacterRays=3
; The same reach and rays on the characters' and props' reflections: their matte parts' rays to the reach, the far field
; past it. Their glossy and metal parts, RrGlossyForm: 0 (the default, builds 57-59) all the way while they hold still,
; where Ray Reconstruction keeps its history (the far field's light, a cosine-wide average, made Cloud's sword matte),
; and to the reach as they move on their own and a moment after (the sword swinging as Cloud runs and as he stops, where
; rays all the way showed as crumpled foil); 1 to the reach always (build 55); 2 all the way always (build 56); 3 a debug
; view, white where they take the reach.
; GlossyFormKey cycles 0, 2 and 3 (0: none; 230, an OEM key on no US keyboard, which the session tools press).
; GlossyMotionLog=1 writes a line a frame into ReShade.log of how far those parts moved on their own and how much of
; the reach's form they took (for test sessions; 0, the default, none).
RrGlossyForm=0
GlossyFormKey=0
GlossyMotionLog=0
; RrCharacterFarLookups (0-60, a multiple of 4): that many directions over the hemisphere, each asked whether it is
; open within the reach and, open, given the far field at its end, their rays bringing only what they meet within
; it (12, the default: the same light, a third of the noise on faces, which Ray Reconstruction keeps little history
; of while the camera moves); 0 their rays alone.
RrCharacterFarLookups=12
; RrCharacterOpenTests (0-60, a multiple of 4): how many directions are asked whether they are open, of which the far
; field takes RrCharacterFarLookups of the open ones and the rays that many of the closed ones (0, the default: twice
; RrCharacterFarLookups; fewer is cheaper and noisier where the characters' own bodies shade them).
RrCharacterOpenTests=0
; RrFarKey (tests) switches the characters between those open directions and build 40's four rays alone (0: none;
; 223 = VK_OEM_8, which the session tools press).
RrFarKey=0
; RrCharacterKey switches both off and on (0: none; 132 = F21, which the session tools press).
RrCharacterKey=0
; RrFormFloor: 1 (the default) the RR form's ambient light at the game's bake's level, our rays' shape (a floor held in
; the world, fitted so that ours averages to the bake: indoors the bake is ~3x the path-traced light and each room's
; exposure was tuned to it); 0 our rays' level alone.
RrFormFloor=1
; RrFloorKey switches it (0: none; 133 = F22, which the session tools press).
RrFloorKey=0
; RrFormContact: contact shading, the RR form's ambient rays meeting the characters and props too: 1 the rays from the
; environment, so what stands on a floor shades it (feet, chairs, stools); 2 the rays from the characters, so what is
; near them shades them (an arm by the body, a seated person's legs); 3 (the default) both; 0 neither (the rule before
; build 48).
RrFormContact=3
; RrFormDetail: 0 (the default since session 71) treats all static environment pixels uniformly with 1 full-reach ray
; (eliminating edge outlines and saving ~0.5 ms GPU time while characters keep RrCharacterRays/RrCharacterReach);
; 1 traces RrDetailRays full-reach rays on foreground silhouette & normal-jump detail pixels.
RrFormDetail=0
; RrDetailKey switches it (0: none; 134 = F23, which the session tools press).
RrDetailKey=0
; RrDetailNormal: a neighbour's normal at a smaller cosine than this marks a detail pixel (0.95, ~18 degrees: rounded
; bevels too; 0.8 only sharp edges).
RrDetailNormal=0.95
RrDetailRays=2
; RrDetailViewKey (tests): the ambient light shows the detail pixels white, the characters half as bright (0: none;
; 135 = F24, which the session tools press).
RrDetailViewKey=0
; ShowDebugState=1: show full per-pass debugging rows (and enable quality preset cycling) for development.
ShowDebugState=0
; LampsMemory (a test setting, read at the game's start): where the lamps' light reads them from. 0 (the default): in
; video memory where the PC has a GPU upload heap (Resizable BAR on), else a copy in video memory made as they change;
; 1: that copy even with a GPU upload heap; 2: in system memory, slower where many lamps are kept (as before build 46).
LampsMemory=0
; A character's BLAS is refit every frame it is drawn in and built again after this many of them (frames, not
; presents: frame generation's do not count).
CharacterRebuildFrames=64
; Frames between surveys of every environment pass (pending work is surveyed at every pass): they find what comes
; into view, so a place first seen is built with its own colours within frames.
SurveyEvery=5
; Streaming: a group whose resident mips changed is rebuilt beside the one in use, at most every RebuildFrames frames
; and MaxRebuilding groups at a time. A cut that is only coarser than the one in use (the game streamed mips out) is
; left until it has stood CoarsenFrames frames (0: taken at once) or memory runs short: finer meshes come at once,
; coarser ones late. Work waiting StuckFrames frames for a pass that does not come (its group out of view) is only
; offered at the surveys of every pass.
RebuildFrames=20
MaxRebuilding=8
CoarsenFrames=1800
StuckFrames=300
; BLAS builds recorded a frame, at most, and the triangles in them.
BlasBuildsPerFrame=64
BlasTrianglesPerFrame=524288
; The check traces every CheckStep-th pixel in x and y.
CheckStep=4
; The check's distances are written to this folder, to look at as images (empty: not written). Each run of the
; game numbers them from 1, so a session's installed copy names a folder of its own (captures\sessionNN).
DumpFolder=
; Native in-addon swapchain A/B frame capturer (tests): CaptureKey starts or cancels CaptureSequence into DumpFolder,
; reading back exact swapchain frames inside OnPresent (0: off; 220 = '\' in test sessions' ini). CaptureSequence is
; semicolon-separated steps: name[:frames[:settle[:toggle=val,...]]] (e.g.
; detail_on:16:60:detail=1,detail_view=0;detail_view:4:30:detail=1,detail_view=1;detail_off:16:120:detail=0,detail_view=0).
; Every toggle changed is restored when the sequence finishes or cancels. Empty sequence captures 16 frames as-is.
CaptureKey=0
CaptureSequence=
; Tests: when our scene stops fitting the view (the frame goes back to the game's lighting), at most this many times a
; run, the swapchain's frame is written to DumpFolder's unfit folder and a depth check starts, to see what the game
; shows there that our scene lacks (0: never; needs DumpFolder).
UnfitSnapshots=0
```
