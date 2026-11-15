# FF7 Rebirth Ray Tracing: plan (2026-11-08)

## Goal

Our own ray-traced lighting for FINAL FANTASY VII REBIRTH as a ReShade add-on we wrote ourselves, published on Nexus
as our mod: ray-traced sun and local-light shadows, ambient occlusion, diffuse global illumination and reflections,
and in the end a path-traced mode, all denoised and upscaled by DLSS Ray Reconstruction. It replaces Shader Injector
(frostbone25's lighting mod) in the user's install; the user decided on 2026-11-08 to stop using it.

## Why this is bigger than Persona 3 Reload

Persona 3 Reload ships Unreal 4.27's ray tracing: the engine builds acceleration structures every frame and has a hit
shader for every material, so our work there reused the game's TLAS and hit groups and only added ray generation.
FF7 Rebirth ships none of that:

- Its project config (`End/Config/DefaultEngine.ini`) never sets `r.RayTracing`, so no ray tracing shaders were
  cooked and nothing builds acceleration structures.
- Its static environment is drawn by Square Enix's own GPU-driven mesh-shader path (`r.AllowMeshShaderForStaticMesh`,
  meshlet LODs, `r.MeshStreaming`, `r.MassiveEnvironmentStreaming`): compute passes cull "control points" and
  "primitive infos" into buffers and `ExecuteIndirect` dispatches the mesh shaders (59 `IndirectDispatchMesh` in the
  Kalm capture). There is no vertex buffer we can hand to a BLAS build as it is.

So we build the scene ourselves: the geometry, the materials at hit points and the lights.

## What carries over

- DLSS Ray Reconstruction in the game's own NGX context, with guides from this game's G-buffer (NPC Motion's
  development build, `FF7RebirthMods/NpcMotion/src/ray_reconstruction.*`, `rr_guides.hlsl`): tested in game three
  times on 2026-11-08; preset F halves static flicker for +2 ms of GPU time.
- The G-buffer layout (GBufferA-E as Shader Injector's 1.0.0.5 decoder reads it, checked by the RR guides), the base
  pass's seven render targets, the View matrices (TranslatedWorldToView, ViewToClip) read every frame.
- From Persona 3 Reload (`Persona3ReloadDLSS/docs/pathtracing.md`): native D3D12 ray tracing from a ReShade add-on,
  the primary-ray-against-depth check, the light decode and direct-light comparisons.
- FF7RebirthMods' game-wide tools: `tools/launch_rdc.ps1` and `rdc.sh` + `rdc_*.py` (captures), `noise_session.py`
  (flicker), `perf_session.py` (frame times), and the captures in `FF7RebirthMods/captures`.

## Design (target)

1. **Scene.** Per frame, from what the game draws:
   - environment (mesh shaders): the game's meshlet data decoded into one BLAS per resident mesh LOD, built once and
     cached, refreshed when streaming replaces it; instance transforms from the game's instance data every frame;
   - skinned characters (vertex-shader skinning): our own skinning pass from the game's vertex streams and bone
     matrices (NPC Motion already follows them), BLAS refit every frame;
   - other vertex-shader draws (props, foliage, anything not on the mesh-shader path): BLAS per vertex and index range,
     cached by identity;
   - a TLAS every frame. Ray masks separate characters, foliage (any-hit opacity) and the rest.
2. **Lights.** The sun from the game's directional light pass, local lights from the local light passes' constants,
   the sky and ambient from what the game's indirect lighting pass (SampleGI) reads.
3. **Effects**, each one its own stage and setting, each replacing the game's term at the pass that uses it:
   sun shadows (the directional light pass's shadow term), local-light shadows, ambient occlusion (the AO texture),
   diffuse GI (SampleGI's indirect diffuse), reflections (SSR and the reflection composite), then a path-traced mode
   (ReSTIR direct and indirect light).
4. **Denoising and upscaling.** Ray Reconstruction in place of the game's DLSS Super Resolution. The RR code moves
   here from NPC Motion's development build (never released). Open: NPC Motion's released DLSS fixes hook the same
   NGX calls by swapping the executable's pointers to `_nvngx.dll`'s `NVSDK_NGX_D3D12_CreateFeature` and
   `EvaluateFeature` for its own (`dlss_probe.cpp` `SwapPointers`); a second add-on doing the same finds those
   pointers already gone. Both add-ons are ours, so they get an explicit hand-off (for example NPC Motion exporting
   its original pointers, or calling an evaluation hook this add-on registers); settle it in stage 1.
5. **Settings, overlay, logs and development dumps** as in our other add-ons.

## Stages and checks

Each stage ends with its checks passed and written into `docs/recon.md`. In-game sessions need the user (they launch
the game and say "ready"); installs need their OK, the game closed and a backup.

**Stage 0: recon** (offline from the existing captures, then one new capture where needed)
- [x] Environment geometry: how the mesh shaders read positions and indices (buffers, formats, quantisation), where
      each instance's transform lives. Check: one mesh decoded from a capture into
      triangles, placed by its instance and projected with the View matrix, matches the capture's depth where it is
      visible (median relative difference below 0.1%). Passed with a stronger check on 2026-11-08: a whole dispatch
      (832 meshlets) decoded from the raw buffers matches RenderDoc's mesh shader output vertex for vertex
      (`docs/recon.md`).
- [x] Environment LODs and streaming: which meshlets make up a whole mesh at each LOD, which mesh a control point
      uses, and how streaming changes them. Decoded on 2026-11-08 (`docs/recon.md` "The environment's LODs"). Check:
      for control points near the camera, our camera-independent cut at the game's error limit equals the game's
      own `BatchedMeshlets` for them. Passed: all 3,045 meshlets the game selected in the Kalm chain are in our
      cut, none missing.
- [x] Skinned characters and other vertex-shader draws: vertex formats, skinning inputs. Check: our skinning of one
      character matches RenderDoc's vertex shader output (largest error below 0.1 cm). Passed 2026-11-08 in clip
      space (1.3e-7 relative), and a static GPU-scene draw likewise (`docs/recon.md`).
- [ ] Foliage and other masked materials: where the opacity comes from (texture, threshold, dithering), what an
      any-hit shader needs. Also glass and other translucent surfaces (drawn after the depth, so in game the check
      sees through them: capture session 4), and how to tell all of them apart per mesh in our capture.
      *Found (2026-11-08, Kalm, `captures/envshaders_f8775`):* the environment's masked materials are cut out in the
      depth prepass (`MainInPrePass`, 4513 and 4564) and the shadow passes (8631, 8892), never in the base pass
      (11450, 11650, 11682 have no discard: they draw where the prepass left its depth). The prepass's test:
      `MaterialTextures[t].SampleBias(View_SharedAnisotropic4XWrappedSampler, uv, View_TemporalSamplerBias.w).x >
      noise * 255/256 + 1/512` (the noise from `View_SpatiotemporalBlueNoiseVolumeTexture` at the pixel and
      `View_StateFrameIndex & 7`: the dither the Vegetation and Hair Fix turns into a plain test at its threshold, 0.40
      in the user's ini), else discard. `uv` is the vertex's `TexcoordsSRVs[group]` (half2, indexed like the
      positions); `t` = `MassiveEnvironmentCullingGroups[group].z` + the material index, which the batching passes
      carry from the mesh's material (`GenerateMassiveEnvironmentBatchedNodesCS` puts it in each meshlet node,
      14 bits; each batched meshlet's second word keeps 12 of them above its control point).
      *Found next (same day, `docs/recon.md` "Masked surfaces"):* the masked passes bind a table of their own,
      one mask slot per material (the group's first slot + the material index; a placeholder texture in the slots
      of materials without a mask); batches are formed per primitive and no material field says masked; the masked
      shadow pass keeps a texel when the mask is at least 0.5 (no noise). Characters: 42 of Kalm's 159 skinned
      draws test one texture's red channel at their first UV (`ATTRIBUTE5`) against the same noise. No glass in
      Kalm's environment passes.
      *Design:*
      1. UVs: the decode also writes each triangle's three UVs (`TexcoordsSRVs`, read through the base pass's
         tables like the positions) into a UV soup beside the triangle soup, same slots (stage 4 needs them too).
      2. Masks: a new pass kind, the masked prepass (its mesh shader declares the base pass's batch buffers and
         `MassiveEnvironmentCullingGroups` at b2; its pixel shader `MaterialTextures`). Only the masks the dispatch
         itself reads are read (as everywhere in the capture, a descriptor the game does not read may be stale): at
         its list's close a claim pass walks the dispatch's own batch, whose entries name (group, material), and
         claims each material of a requested group not captured yet (at most 64 a dispatch, into a list); a copy pass
         then reads each claimed material's mask at the game's index (`RenderDataCounters[group].z` + material,
         clamped to the pixel shader's `MassiveEnvironmentCounts.x` - 1 as the game clamps it) and writes it at the
         first mip no larger than 512 x 512, one bit a texel (at least 0.5, the shadow pass's test), into a slot of
         our mask pool (32 KB). Per group a table of 4096 records (one per 12-bit material index): not captured,
         opaque (the placeholder: every texel at least 0.5), transparent, or masked (slot and size). Kalm: the
         placeholder is a 4 x 4 of 255; the real masks are 128-2048 texels wide atlases of leaves, grass and stems.
      3. Per mesh its material (MeshInfo +0, in our culling copy) gives its record. Every BLAS geometry is built
         without the opaque flag (masks may arrive after its BLAS); per generation a pass writes each mesh's record
         (its first UV slot, its mask record) whenever the generation or its group's table changes, and the
         instances of prefabs without a masked mesh are forced opaque.
      4. Ray queries (the check, then stage 2's shadows) process the candidates on non-opaque triangles: the
         instance's ID leads to its prefab's geometry records (first UV slot, mask), the candidate's barycentrics
         give the UV, a mask texel of at least 0.5 commits it.
      5. Characters: pipelines whose pixel shader runs that test are found at creation from its DXIL (the test the
         Vegetation and Hair Fix rewrites, traced back to its texture); the add-on records the texture's descriptor
         and the UV stream at the draw; the geometry pass writes UVs; the same mask buffer and test.
      6. Glass: none in Kalm; capture session 4's shop windows to be found in a capture of that area.
      *Checks:* offline on Kalm: the decode's UVs equal the game's for every decoded vertex (bit for bit); our masks
      equal the dumped textures resampled the same way (within 1/255); through masked prepass dispatch 4564's pixels,
      our test against the game's own decision (its noise at each pixel; its depth before and after the dispatch)
      agrees on at least 98% of the pixels its triangles cover (filtering differs at the edges); clean under
      GPU-based validation. In game: "ours nearer" below 0.3% in every check (the rest distant LOD), cost logged.
      *Built for the environment (2026-11-08, capture build 5; design steps 1-4), offline:* the decode's UVs are the
      game's bit for bit on every decoded triangle (`tests/manager_test.cpp`, every streaming phase); the masks of
      Kalm's masked prepass 4564: exactly the 6 materials its batch draws claimed, their bits the BC4 data's but for
      0.1% of texels within six steps of 0.5 (the hardware's BC4 decoding, which the game samples too;
      `tests/masks_test.cpp`); end to end on Kalm's masked group (its chain, base pass and masked prepass as one fake
      game, `tests/masked_scene_test.cpp`) against the frame's depth: ours nearer 1,126 samples without the masks
      and 306 with them, none new, within 1% 1,136 and 1,050 (Kalm's depth comes from the game's dithered test, ours
      from a plain one at 0.5: where the opacity lies between, they keep different pixels; in the user's game the
      Vegetation and Hair Fix makes the game's test plain at 0.40). The prepass-coverage check above was replaced by
      this one (same question, the whole path). All clean under GPU-based validation. Still to do: characters (step
      5) and glass (step 6).
      *Session 12 (build 5) pass:* the masked prepass found in game (its pipelines and runs in the log); masks
      captured (rounds with masked materials) with no hang and a clean exit; in views with foliage, ours nearer at
      most 0.5% (session 11: up to 2.08%) once the area's groups are built, the rest hair, glass and distant LOD;
      within 1% at least session 11's in the same kind of view; our GPU time per frame and per check in the log.
      *Session 12 (build 5):* the masked prepass found in game (2 pipelines, about 6 dispatches a frame), but no mask
      captured: the add-on's close hook skipped the lists that hold only masked prepass dispatches (`docs/recon.md`,
      "Capture session 5"); the check without masks had ours nearer up to 10.85% in palm views. Build 6 fixes the
      hook; session 13 has session 12's criteria.
      *Session 13 (build 6):* the masks run in game and the palms are cut out (`docs/recon.md`, "Capture session 6"):
      ours nearer in palm views 4.7% (10.85% without masks), the rest along the frond edges both ways (the game's
      test at the Vegetation and Hair Fix's 0.40, ours at 0.5; masks at most 512 wide; distant LOD); the 0.5% aim was
      too strict for edges, the solid cards are gone. Masks running, no hang, clean exit: passed for the environment.
- [ ] The kind of draw the add-on still misses: a thin pole near the camera in capture session 4 is in the game's
      depth and in none of the draws we record (skinned or GPU scene, indexed).
- [x] Lights: the sun's direction and colour, local light parameters (`DeferredLightUniforms` per light draw). The
      sky and the 2% reproduction of the sun pass move to stage 5 (GI needs light at hit points; stages 2-4 keep
      the game's own lighting and only replace its shadow and AO inputs).
- [x] Integration points: the shadow term in the directional light pass, the AO texture and its readers, SampleGI's
      inputs and outputs, the reflection composite (`docs/recon.md` "Lighting passes"). The encodings of
      `EnvironmentIrradianceA/B` and the SSR texture are decoded in their stages.
- [ ] The game's device: DXR tier 1.1 (inline RayQuery), free VRAM at 4K.

**Stage 1 design** (from stage 0's findings):
- Find the game's pipelines by the resource names in their DXIL (NPC Motion's `shader_reflection.cpp` reads them):
  the environment mesh shaders bind `MeshletsSRVs`/`ControlPointsSRVs`, the LOD passes `MeshletLODHierarchyNodesSRVs`,
  skinned draws `BoneMatrices`, GPU-scene draws `View_PrimitiveSceneData`.
- Resolve the bindless arrays (one element per rendering group) to buffers with NPC Motion's descriptor mirror
  (`descriptors.cpp`), keyed by rendering group; drop a group's BLASes when its buffers are destroyed (streaming).
- BLAS per primitive (prefab), one geometry per mesh: our compute pass walks each mesh's LOD hierarchy at the
  error limit of `CurrentMeshMipIndices` and writes a uint32 index buffer (`UniqueVertexIndices[vertex offset +
  local]`); the vertex buffer is the group's own `Positions` buffer (R32G32B32_FLOAT, stride 12), so no copies.
  Built a few per frame, compacted later.
- TLAS every frame from the control points (rotation + position + group origin, in translated world around the
  camera), plus characters: our skinning pass into a buffer, BLAS refit every frame; GPU-scene draws from their
  vertex and index buffers.
- Check in game: inline ray queries from the camera, distance against the game's depth (dev dump compared offline).
- Open until measured in game: the descriptor mirror's CPU cost with both add-ons installed (NPC Motion has its
  own), how often the environment's descriptor arrays change, DXR tier and free VRAM. The first build is a probe
  that logs exactly these.
- **Revised after the first probe session (2026-11-08):** ray tracing tier 1.2, about 7 GB of video memory free
  next to the game; the descriptor mirror costs 1.2-2.5 ms of CPU time per frame (4,000 copies, 20,000 descriptors),
  so there is no mirror. Instead our compute passes read the game's data on the GPU through the descriptor tables
  the game binds for its own passes (our root signature repeats the game's table ranges; the tables' GPU handles
  come from the bind events, which cost nothing to follow). A pass only indexes the array elements (rendering
  groups) that the game's own data of that frame references (its LOD node and meshlet lists): RenderDoc reports
  only the elements a dispatch read (sparse, e.g. 2-4 and 6-9), so nothing on the CPU says how far an array is
  valid, and an empty descriptor read on the GPU can hang the game. A mesh lives in one group, so one referenced
  meshlet makes its whole mesh safe to read; over frames and views (the main view and the shadow cascades) the
  scene fills with what the game draws around the camera. Bounding positions are copied into our own buffers for
  the BLAS builds (no CPU knowledge of the game's buffers needed).
- Names in DXIL are LLVM bitcode strings at any bit offset: the probe's byte search missed the environment, LOD,
  culling and GPU-scene shaders; the Vegetation and Hair Fix's bit-shift search finds them all (checked offline on
  the captured containers: shifts 1-7). The skinned shaders' names happened to be byte-aligned (NPC Motion uses the
  plain search too: to be checked whether it misses some).

**Stage 1 progress (2026-11-08):** probe builds 1-4 in seven short sessions; build 4's GPU read test reads the
environment's meshlets through the game's own tables at the command list's close and decodes them in game
(`docs/recon.md`, probe sessions 1-7). (The table-handle and plain-search notes above are superseded: the tables are
per dispatch, and NPC Motion's search finds all skinned shaders.) Then the capture, built and checked offline
(below), and capture build 1 in game (`docs/recon.md`, "Capture session 1"): the surveys at the culling-chain
dispatches with the game's state put back ran about 3,600 times without a skip, and every group the main view's
chains surveyed was copied and cut without an error, at 30 us of CPU time a frame. Capture build 2 in game
(`docs/recon.md`, "Capture session 2") adds the decode through the base pass's tables, one BLAS per prefab, the TLAS
and the check against the game's depth: with the environment alone, 85-97% of the samples where the game shows a
surface agree within 1% (median difference about 1e-6), and what does not is understood: characters and props stand
in front (not captured yet), and alpha-tested foliage is solid in ours (0.75-2.6% "nearer" in foliage-heavy views,
under 0.35% elsewhere). Its weak point is streaming: every change of a group's resident mips rebuilt the whole group
from scratch, about 10,000 prefab BLAS builds every 10 s while walking, with groups missing mid-rebuild and the
add-on's CPU time up to 2 ms a frame. Capture build 3 (offline, 2026-11-08) fixes that: a group keeps the
generation in use (its cut, soup and BLASes) until a rebuild is complete, and a rebuild builds only the prefabs with
a mesh whose cut changed (a mesh with the same cut decodes to the same triangles in the same order, so every other
prefab keeps its BLAS); rebuilds are spaced per group and limited in number, BLAS builds budgeted per frame, and the
requests' status words reused (build 2 took a new one per request and would have run out after about 15 minutes of
walking). In game it holds (`docs/recon.md`, "Capture session 3"): 81.6-97.2% within 1% while walking, about 20
times fewer BLAS builds than build 2 (a rebuild rebuilt 18% of a group's prefabs), 0.19 ms of CPU a frame. Capture
build 4 adds the characters and props to the check in the frame it samples, and passes stage 1's check in game
(`docs/recon.md`, "Capture session 4"): 16 of 17 checks at or above 97% within 1% (97.0-99.7%; the other one with
groups not built yet), characters and props white in the images. Next, before stage 2's shadows: the surfaces that
are not plain opaque (alpha-tested foliage and hair, glass) and the kind of draw still missing.

**Stage 1 environment capture design (draft, 2026-11-08).** Two facts shape it: a BLAS build needs its vertex and
triangle counts on the CPU when it is recorded, while our cut runs on the GPU; and the game's tables are valid only
in the command list of their dispatch. So the capture keeps its own copy of each rendering group and works from that:
1. *Group sizes.* At the close of a list whose base pass or shadow dispatch references a group (its own list says
   so: the safety rule), a pass writes the group's array sizes (`GetDimensions`) and a fingerprint (a hash of its first
   control points, meshlets and positions) to a readback buffer.
2. *Group copy.* A few frames later the CPU knows the sizes, allocates our buffers, and at the next list that
   references the group a pass copies its Positions, UniqueVertexIndices, PrimitiveIndices, Meshlets and ControlPoints
   (and, at the culling chain's lists, its MeshInfos, PrimitiveInfos, LOD hierarchy, LOD groups, MeshletGroupIndices,
   CullData and CurrentMeshMipIndices) into them. A fingerprint that changes later means streaming replaced the group:
   its copies and BLASes are dropped and it starts again. Budget: the groups seen so far hold 5-30 MB each.
3. *Cut, decode and BLAS.* From our copies, the cut (`src/capture_cut.hlsl`) walks each mesh's LOD hierarchy at the
   error limit of its streamed mip and lists its meshlets as (mesh, meshlet) entries, each mesh's run contiguous. The
   decode (`src/capture_decode.hlsl`) first sizes every mesh (triangle counts to a readback); once the CPU has placed
   the meshes it writes their triangles as a triangle soup, three mesh-space float3s per triangle and no index buffer,
   which a BLAS build reads directly. Root descriptors have no bounds checks, so both passes check every index against
   the copies' sizes without overflow and bound every loop (a torn copy must not hang the GPU): bad entries are
   skipped, triangles with a bad vertex stored inactive (NaN), all of it counted. When the counts arrive the CPU
   records the BLAS builds (one per prefab, one geometry per mesh), a few MB of triangles per frame, compacted later.
4. *TLAS.* Every frame a pass writes the instances of the control points whose BLAS exists (quaternion and position
   plus the group origin, translated around the camera, the group origins from the base pass's b2); an upper bound
   of instances from the readbacks, unused ones masked out.
5. *Check.* Inline ray queries from the camera at the base pass list's close, distance against the game's depth.
Characters and GPU-scene draws come after: their vertex and index buffers are bound through the input assembler,
which ReShade reports with their resources, so their BLASes need no copies (skinned ones through our skinning pass).
Built offline first: the copy, cut, BLAS and ray query passes run on synthetic groups in the game's formats with the
debug layer, checked against CPU results, before the next game session.

Offline results so far (debug layer on, no errors):
- The cut on the Kalm capture's culling chain (`tests/cut_test.cpp`, data from `tools/export_cut_reference.py`):
  7 groups, 561 meshes, 28,081 meshlets, every mesh's set identical to the Python cut (`tools/check_lod_cut.py`).
- The decode on the two groups Kalm's base-pass dispatch 11450 draws (`tests/decode_test.cpp`, data from
  `tools/export_decode_reference.py`): 3,665 and 16,941 triangles bit for bit as decoded in Python, every offset and
  count exact. With corrupted data appended (meshlets past the mesh shader's 128 vertices or triangles or the copies'
  ends, ranges that wrap, vertex references out of range, an entry of another mesh, runs out of range) every piece
  is skipped or stored inactive and counted exactly; with the soup five triangles short those five are dropped and
  nothing lands past its end. Also clean under GPU-based validation.
- Acceleration structures and rays on the same dispatch (`tests/rt_test.cpp`, data from
  `tools/export_rt_reference.py`): its 829 work-list entries decoded as one mesh per control point (33), one BLAS
  each (1.7 MB for 27,959 triangles, about 62 bytes a triangle before compaction), the TLAS from our instance pass
  (`src/accel_instances.hlsl`: the game's offset summed in float in its order, the quaternion as a matrix; every
  description identical to the CPU's), and 22,592 camera rays traced with inline ray queries (`src/ray_test.hlsl`):
  8,192 aimed through drawn triangles and a 160 x 90 grid. Against a CPU ray tracer on our triangles placed with
  the game's formula, and against the game's own triangles (RenderDoc's mesh shader output taken back to translated
  world): no ray disagrees on hit or miss, every hit is the same triangle, and the worst distance difference is
  2.4e-5 relative (about 0.07 cm at 30 m). Also clean under GPU-based validation.
- Pass recognition (`tests/pass_test.cpp`): all 23 environment shaders of the Kalm frame classified right: the main
  view's culling, LOD and meshlet passes of both chains dumped, the four base pass variants, and none of the
  others (control point culling, the second occlusion pass, prepass and shadow variants; the shadow chains' passes
  have their constants or registers elsewhere). The game's integer buffers are `Buffer<uint>`.
- The survey and copies on fake game tables (`tests/survey_test.cpp`, data from `tools/export_survey_reference.py`:
  Kalm chain 2570/2600/2622 and base pass 11450 with every view as the game made it): in all four kinds the
  referenced groups (0 and 1), their fingerprints (the same in all four kinds), array sizes and origins match the
  Python answers, every requested array is copied bit for bit, and the four request outcomes (copied, not here,
  sizes differ, outside the arena) and the skip of done requests are exact. Every descriptor past the two groups is
  left uninitialized and GPU-based validation reports no read of one; with one referenced descriptor left
  uninitialized on purpose (`--poison`) it reports exactly that read, so the clean run means something.
- The whole capture over simulated frames (`tests/manager_test.cpp` on the same fake tables, with the scene depth
  RenderDoc saved at 11450 and its View): both groups found in the first frame, copied (6.0 MB, bit for bit), cut
  (identical to the Python cut on all 660 meshes), sized and decoded through the base pass's own tables (640,405
  triangles; every mesh identical to a Python decode of its cut from the game's arrays, `tools/export_chain_reference.py`),
  a BLAS for every one of the 555 prefabs (39 MB), and the check: 45,158 instances, 129,600 rays through the game's
  depth samples. No sample has our geometry in front of the game's (0.00% nearer); 26.3% agree within 1%; 54.1% are
  farther (characters, the lamp post, bushes and the scenery of groups not captured stand in front: the agreement
  image, `tools/check_image.py`, shows white exactly on the arcade and floor of groups 12-13 and gray exactly on
  those); 19.5% hit nothing (floor of other groups). Clean under GPU-based validation.
- Streaming over simulated frames (the same test, phases B-E; the cut and decode references ported to C++ from
  `tools/export_cut_reference.py` and `tools/export_chain_reference.py`, identical to them on all 660 meshes, so
  mips the game capture never had can be checked). A third of group 12's coarsenable meshes one mip coarser: 13
  meshes cut differently, in 13 prefabs; group 12 alone was rebuilt, in 10 frames, with both groups ready on every
  frame; every mesh cut and decoded as the references say for the new mips, the other 265 stored byte for byte as
  before, exactly those 13 prefabs rebuilt and the other 239 keeping their BLASes. The mips back: rebuilt no sooner
  than the test's 30-frame spacing after the first rebuild began, everything as in the first build, the check's
  counters identical to the first check's. Ten more rebuilds back and forth, one with the mips changed again just
  after it began (cut with the newer mips; the next rebuild found nothing to rebuild). With the base pass not drawn,
  a rebuild waiting longer than stuck_frames no longer held the other group's back, and the base pass was asked for
  only at the surveys of every dispatch; drawn again, both finished. At the end the memory and status words in use
  exactly as after the first build. At most 64 BLAS builds a frame; without the debug layer the manager's calls take
  0.04-0.08 ms a frame on average while rebuilding, 1.5 ms in a frame with 64 BLAS builds (about 23 us a build, near
  the game's: capture session 2). Clean under GPU-based validation. The survey test now also gives the same status
  words to new requests (new tickets) and checks that every request runs again.

**Stage 1 in game: the capture (design, 2026-11-08).** Replaces steps 1-2 of the draft above. The facts it rests on
are in `docs/recon.md` ("How the passes number the groups"): each pass's arrays are numbered locally, a group has
the same buffers in all its passes, and each pass's work list says which elements it reads.
- *Group identity:* a fingerprint of an element's control points (the array's size and a hash of its first 64
  records), computed on the GPU in every pass. The CPU keeps one record per fingerprint.
- *Survey and copies at the game's passes* (`src/game_survey.hlsl`, `src/survey.cpp`). For one dispatch of one of
  the four passes (culling 3988, LOD 4001, meshlets 4003, base pass 3944): a survey pass reads the dispatch's work
  list through the game's own tables exactly as the game's shader does, marks the referenced elements and writes
  each one's fingerprint and array sizes (`GetDimensions`) to a readback; then a copy pass copies what the CPU asked
  for, for a wanted fingerprint found among this dispatch's referenced elements: culling pass MeshInfos,
  PrimitiveInfos, CurrentMeshMipIndices and ControlPoints; LOD pass hierarchy nodes and LOD groups; meshlet pass
  MeshletGroupIndices and CullData (a few MB a group). Sizes are checked again on the GPU; the status goes to the
  readback. Elements a dispatch does not reference are never read. *Where:* the base pass's work lists stay put for
  the frame, so its survey runs at the list's close (as the read test did). The culling chains do not: every chain
  of a list uses the same work-list buffers from offset 0 (`buf372`, `buf373`, `buf374` in Kalm), so by the close
  they hold the last chain's lists, and reading them through an earlier dispatch's tables would index groups that
  table does not hold. So the chains' surveys run at the game's dispatch itself, just before it, and the game's
  compute root signature, root arguments and pipeline are put back for its dispatch (probe builds 3-3d did this in
  game; it runs only when every root buffer the game set in that list is known).
- *Cut, size, decode, BLAS.* Once a group has all its copies, the cut runs on them at the next list close. At the
  next base pass close that references the group, Size reads its meshlets through the game's tables; when the counts
  are back the CPU places the meshes and sizes one BLAS per prefab (`PrimitiveInfos`: a range of meshes, one geometry
  each); at the next base pass close that references it, the decode writes its soup through the game's tables and
  the BLASes are built from the soup in the same list. Reading through the game's descriptors is bounds-checked by
  the views; only our own copies (root descriptors) need the shaders' own checks.
- *TLAS:* for the check, at a base pass close: the instance pass over every captured group's control points (prefab to
  BLAS through a table; prefabs without a BLAS inactive; the offset from the base pass's own $Globals and View), then
  the TLAS build. Every frame once stage 2 needs it.
- *Readbacks:* ReShade's execute event comes before the game's submission, so a list's results count as done when a
  fence we signal on its queue at the present after its submission has passed.
- *Streaming and budgets:* a group is kept until its global slot shows another group and it has not been seen for
  2 s since (out of view is no reason: its scenery still casts shadows); one whose sizes change is copied and built
  again from scratch. The culling survey hashes the resident mips; when they differ from the copy's, the mips are
  copied again and a new generation is cut, sized and decoded beside the one in use (build 3). The cut's runs (per
  mesh its meshlet count, root and error limit) come back with it: if no mesh's cut changed, the new generation is
  dropped; otherwise only the prefabs with a changed mesh get new BLASes, the others keep theirs, and the new
  generation replaces the old one once its last BLAS is built (the old one's memory reused 32 frames later). Per group
  a rebuild at most every `RebuildFrames` (300), `MaxRebuilding` (2) at a time, the longest waiting first; at most
  `BlasBuildsPerFrame` (64) builds and `BlasTrianglesPerFrame` (512 K) triangles a frame, first builds before
  rebuilds. A request waiting longer than `StuckFrames` (300) for a pass that does not come (its group out of view)
  is offered only at the surveys of every dispatch and no longer holds a rebuild slot. The base pass is surveyed only
  for decode requests and at the surveys of every dispatch: cuts, BLAS builds, prefab reads and the check need only
  its list's close. A request's status word holds its ticket once done, so words are reused (after 32 frames) without
  being cleared. Buffers (ini): copies, work arrays, soup, BLASes and scratch, each its own buffer with its state
  followed per command list; groups past them wait and are counted.
- *The check* (`src/depth_check.hlsl`): once per log window at a base pass close. The scene depth is D32S8 and the
  base pass keeps its depth plane in DEPTH_READ | NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE (Kalm, from the
  first environment dispatch to the last character draw: `tools/rdc_depth_state.py`), so it is read as it is, with no
  barrier; a barrier on it after the dispatch skips the check. Every 4th pixel: the game's surface point from its
  depth with `View_ClipToTranslatedWorld`, our ray from the camera through it. Logged: samples, sky, within 1%,
  farther, nearer, no hit, median difference; with `DumpFolder` the distances for an image.
- *Session 2 (capture build 2) passed* except for streaming (`docs/recon.md`, "Capture session 2").
- *Capture build 4 in game* (2026-11-08): the add-on records the base pass's skinned and GPU scene draws (four or
  more render targets bound) in the frame a check samples: the vertex streams and offsets from each pipeline's input
  layout (four or eight influences), the registers from one reflection of its vertex shader, the vertex and index
  buffers bound, the SRV table and root constant buffers, every size checked; a draw that does not fit is skipped and
  counted, with the reason, in the log. The check samples at the environment's close and traces at the present.
- *Pass for the next session* (build 4): characters and props white in the agreement images (Cloud, townspeople,
  umbrellas, café furniture, benches); "farther" left only on scenery not captured; within 1% at least 95% in most
  checks (stage 1's 97% where no foliage or uncaptured scenery is in view); "nearer" only on foliage, alpha-tested hair
  and distant LOD; draws recorded for every check with few or no skips (each reason understood); the check frame's
  cost in the log; no hang, a clean exit.
- *Session 3 (capture build 3) passed* (`docs/recon.md`, "Capture session 3"): no check below 80% within 1% while
  walking (81.6-97.2%), BLAS builds per 10 s window 10-967 against session 2's 1,600-12,400, callbacks 0.19 ms a frame
  on average, a clean exit. Open: about half the groups are one rebuild behind the game's resident mips while walking
  (the rebuild spacing), and "ours nearer" is foliage plus distant LOD differences (the game draws distant meshes
  coarser than the finest resident LOD we cut).
- *Offline first:* the four passes recognized by reflection on the captured shaders; survey and copy passes on fake
  game tables (a descriptor heap laid out like the game's, real arrays of the Kalm chain 2531-2622 and base pass
  11450, the work lists as the game left them) with exact fingerprints, sizes and copied bytes; the whole manager over
  simulated frames on that data up to the TLAS, with rays against a CPU reference.

**Stage 1 in game: characters and props (design, 2026-11-08).** The facts are in `docs/recon.md` ("Characters and
other vertex-shader draws"): Kalm's base pass draws 159 skinned sections (479 K triangles) and 18 GPU scene props.
- *At the draw* (the base pass first: a skinned or GPU scene pipeline drawn with four or more render targets, the
  G-buffer, bound; the shadow passes later, for casters off screen): the add-on already knows the skinned and GPU
  scene pipelines by their shaders' names. At each such draw it records, with no GPU work, the vertex buffer views
  (positions in slot 0; skinned: bone indices and weights in slot 3; GPU scene: primitive IDs in slot 1), the index
  buffer view, the draw's counts and offsets, the vertex shader's SRV table (`BoneMatrices` or
  `View_PrimitiveSceneData` at t0) and its root constant buffers (skinned: `Primitive` b2, `View` b1; GPU scene:
  `View` b0). All of it is valid in that command list, so the work happens at its close.
- *Sections:* a section is (vertex buffer 0, index buffer, first index, index count, base vertex). Unreal suballocates
  its buffers and a freed mesh's range can later hold another, so a section is also known by a fingerprint of its
  first indices and their unskinned positions, computed on the GPU with its geometry.
- *Geometry pass* (one dispatch per section, a thread per triangle): it reads the section's three indices (16- or
  32-bit) and their positions from the game's buffers, skins them for a character (only the vertices a section's
  indices reference: each section has its own bone map; four or eight influences, `BoneMatrices` as 4x3 rows), and
  writes the triangle to our soup in mesh space, as the environment's decode does (no index buffer). Every index,
  vertex and bone row is checked against its view's size; a triangle out of range is stored inactive and counted.
- *Props:* the geometry pass and one BLAS per section when the section is new (and again when its fingerprint,
  checked at the surveys of every dispatch, changes); BLASes kept while drawn and dropped least recently used past
  their budget. Instances every frame: a dispatch per prop draw reads each instance's primitive ID and `LocalToWorld`
  (GPU scene rows 0-3 of 28) and `View_PreViewTranslation`, as the vertex shader does, and writes its instance.
- *Characters:* every frame the geometry pass skins each drawn section into the soup and writes its instance
  (`Primitive_LocalToWorld` plus `View_PreViewTranslation`); a BLAS per section is built when the section is new
  (allow update) and refit every frame after, rebuilt now and then. Sections not drawn for a while are dropped.
- *Cost:* GPU timestamps around our work at each close, summed per log window, before anything runs every frame.
- *Checks offline* (`tests/draws_test.cpp` on the Kalm capture's 177 draws, `tools/export_draws_reference.py`; the CPU
  reference `tools/check_draws_reference.py` already rebuilds all of them within 1.9e-7): every section's soup times
  its instance's transform, rebuilt by our passes from the raw inputs placed as the game had them (offsets and
  alignment kept), matches RenderDoc's clip positions within 1e-5 relative; rays through triangles hit them; a refit
  after the bones move equals a CPU skinning; clean under GPU-based validation; then the depth check on Kalm's frame
  with the environment, characters and props together.
- *Offline result (2026-11-08, `tests/draws_test.cpp`):* all 177 sections (490,020 triangles) through our geometry
  pass, a BLAS each and their instances, against RenderDoc: worst relative clip difference 2.8e-7; 2,804 rays through
  their triangles all hit, 412 their own triangle and the rest a real triangle in front (every hit point on the
  triangle the GPU names, within 2.5e-7 of the distance); every bone moved 25 cm, the characters skinned again and
  refit in place: within 2.2e-7 of a CPU skinning, the rays all hit; the fingerprints unchanged by the pose. Clean
  under GPU-based validation.
- *Where the check runs:* the characters' lists run after the environment's (`docs/recon.md`), so the check moves:
  at the environment pass's close (the depth already holds everything: the prepass drew it, and it is readable there)
  a pass copies the check's depth samples and the View rows it needs into our own buffers; at the present, in a
  command list of our own submitted on the present's queue after all of the frame's lists, the TLAS is built from
  the environment's groups and this frame's character and prop instances and the rays are traced against our copy.
  Stage 2 needs the same shape (a TLAS complete after the base pass). Built 2026-11-08 (`depth_check.hlsl` Sample and
  Check, `RecordSample`, `RecordCheckList`): offline the check gives exactly the counters it gave in the base pass's
  list, clean under GPU-based validation.
- *For the check (built 2026-11-08):* characters and props are only needed by the check, so for now they are
  processed only in the frame it samples: every section drawn gets its geometry pass, a BLAS of its own (fast to
  build, freed after the check) and its instances in that frame's region, which the check's list appends after the
  environment's (`ProcessDraws`). That is right for any number of characters sharing a mesh and costs nothing in the
  other frames; persistent BLASes refit every frame come with stage 2, which needs them every frame. Offline
  (`tests/manager_test.cpp --draws`, Kalm's frame with groups 12-13): 177 character and prop instances in the check,
  42,639 samples within 1% instead of 34,108 (Cloud and the townspeople white in the agreement image), 43 nearer
  (0.03%: single samples on their silhouettes where the game's alpha-tested hair and cloth leave holes in its depth);
  clean under GPU-based validation.
- *Check in game:* stage 1's: at least 97% of the samples within 1% where the scene is captured (the rest foliage and
  distant LODs), characters and props white in the agreement images, and the GPU cost of skinning, refits and builds
  per frame in the log.
- *Session 4 (capture build 4) passed* (`docs/recon.md`, "Capture session 4"): characters and props white in every
  image, from the first check on; within 1% 97.0-99.7% in 16 of 17 checks (91.6% in one 45 s in, groups not built
  yet); every draw of the two kinds recorded, none skipped; a clean exit. Ours nearer 0.12-2.08%: alpha-tested
  foliage and hair, glass, distant LOD. Ours farther: groups not built yet and one thin pole drawn by a kind of draw
  we do not record. The characters and props took about 1-4 ms of GPU time a check (offline 1.2 ms for 0.49 M
  triangles), the check's TLAS 0.34 ms offline for 45,335 instances (now logged per check). Found after the session
  and fixed: the log's counts of inactive triangles and bone rows out of range summed stale memory past the counters.

**Stage 1: the scene in an acceleration structure**
- [ ] BLAS and TLAS built in game from the game's own data (environment cached, characters every frame).
      Environment done (capture builds 2-3, 2026-11-08, streaming in build 3); characters and props in the check's
      frame (build 4); every frame, with BLASes kept and refit, comes with stage 2, which needs them every frame.
- [x] Check: primary rays from the camera against our TLAS match the game's depth: median relative difference below
      0.1% and at least 97% of pixels within 1% (P3R reached 96.8%, the rest alpha-tested leaves and glass).
      Environment alone, 2026-11-08: median about 1e-6, 85-97% within 1% (the rest characters, props, foliage);
      81.6-97.2% while walking with streaming (build 3). Passed with characters and props (build 4, capture session
      4): median about 1e-6, 97.0-99.7% within 1% in 16 of 17 checks while walking.
- [ ] Debug view: ray-traced depth and normals beside the G-buffer's, in grayscale.
- [ ] Cost: TLAS build below 0.3 ms a frame, BLAS builds spread over frames, acceleration structures below 1.5 GB.
      BLAS builds at most 64 a frame (build 3); BLASes 23-82 MB in game; the check's instances and TLAS 0.34 ms
      offline for 45,335 instances, to measure in game (logged per check since build 4's session) and to bring under
      0.3 ms for stage 2's TLAS every frame.

**Stage 2: ray-traced sun shadows** (the first visible feature)
- [ ] The directional light pass uses our ray-traced visibility instead of the game's shadow maps.
- [ ] Checks at three spots (Costa del Sol bar, a Kalm street, the Grasslands): no light leaks and no shadow acne
      where the game's shadows are right; contact shadows under feet and props; leaves cast leaf-shaped shadows.
- [ ] Flicker A/B (`noise_session.py`) and cost (`perf_session.py`): at most 1.5 ms at 4K with DLSS Performance.
- [ ] The user's eye, switching it by key.

**Stage 2 design (draft, 2026-11-08):**
- *Where:* the sun's full-screen draw (`DirectionalLight` pixel shader, Kalm 14481) reads `LightAttenuationTexture` at
  the pixel (no filtering) and lights with `.x * .z`, then fades that toward 1 with distance (`DeferredLightUniforms`,
  Unreal's cascade fade) and adds its own 8-step screen-space contact shadow. The cascaded shadow maps are projected
  into it by three draws before (14422 the static scene's precomputed shadow map, 14430 and 14433 the cascades), all
  into `.x` and `.y` combined by minimum; `.z` stays 1 (`docs/recon.md`, "The sun's shadow texture"). Ours replaces
  `.x` and `.y`; the fade stays the game's in the first version.
- *How:* at the sun's draw (recognized by its vertex shader's `DrawRectangleParameters` and its pixel shader's
  `LightAttenuationTexture` and `DeferredLightUniforms`), before it: our pass writes `.x` and `.y` through the
  texture's render target (a draw of ours writing only those channels; the texture is the render target of the
  projection draws, recognized by their `ShadowDepthTexture` or `StaticShadowDepthTileData`; its state followed through
  the list's barriers), then the game's state goes back for its draw. Per pixel one ray from the depth's surface point, offset along the G-buffer normal and by a
  distance-scaled bias (our finest LOD against the game's coarser distant one: capture session 3), towards the sun
  (`DeferredLightUniforms`' direction; its source radius, 0.0047, gives soft penumbras later, with Ray Reconstruction
  or a denoiser); masked surfaces tested as in the check (alpha.hlsli).
- *The scene every frame:* a TLAS built before the sun's draw from the environment's groups (as the check's) and the
  characters and props of this frame. Characters get persistent BLASes, one per section (known by its fingerprint),
  built once and refit every frame after their skinning in the base pass lists' closes; props keep theirs (their
  instances move, their geometry does not); both dropped when not drawn for a while. Replaces the check's per-frame
  fresh builds (1-4 ms).
- *Key:* M4 (Delete) switches between ours and the game's shadows (free since Shader Injector went; the key list in
  FF7RebirthMods' CLAUDE.md gets it).
- *Checks offline first* (Kalm: the sun pass's inputs dumped, `captures/lighting_f8775`): our visibility against the
  game's `.x` where the game's cascades are sharp: lit and shadowed agree on at least 95% of those pixels, no acne
  (lit, flat, facing the sun: at least 99.5% lit), leaf-shaped shadows under the palms of a capture with foliage; the
  TLAS every frame within 0.5 ms and the rays within 1.5 ms at 1080p (Kalm's internal size at 4K with DLSS
  Performance); clean under GPU-based validation. Then in game with the key: the user's eye, `noise_session.py`,
  `perf_session.py`.
  Offline visibility passed 2026-11-08 (`tests/sun_shadow_test.cpp`; `docs/recon.md`, "Our sun shadows against the
  game's"): 99.92% lit where the game is fully lit away from its own shadows (the rest real contact shadows its depth
  bias loses), 98.2% of our shadows inside the game's (the rest its blur band: its shadows are filtered over several
  pixels, ours sharp). The "agree where the cascades are sharp" check became these two, which separate acne and
  wrong occluders from the game's blur.
- *What casts:* as in the game: a section none of its shadow depth passes draws (faces, eyes, lashes; the lamp posts
  and shrine lanterns) is in our TLAS without the casters bit of the instance mask (`docs/recon.md`, "What casts the
  game's shadows"); built 2026-11-08.
- *Masked characters:* hair casts cut out by `Material_Texture2D_5 >= 0.5` at the vertex UV, as the game's shadow
  pass does; without it hair cards shadow solid. Built 2026-11-08 (offline: every mask copied exactly; recon "Our sun
  shadows against the game's"). Left: `Primitive_DynamicCoverage` (a fading character casts until it is gone), masked
  GPU scene props (their UVs come from `LocalVF_VertexFetch_TexCoordBuffer`, none cast in Kalm's base pass).
- *By shading model* (G-buffer B): hair (7) holds its tangent in G-buffer A, so its rays start toward the sun only;
  subsurface, skin, foliage, hair and eyes are traced when facing away too. Built 2026-11-14 (`docs/recon.md`, "By
  shading model"): the game's sun reads only `.x * .z` (`.y` equals `.x` everywhere), so one visibility goes into both;
  hair 8 cm toward the sun (false shadows on hair 281 -> 35 pixels), skin facing away traced with its normal offset
  (lit where the game lights it: 0 -> 633 of 699).
- *Casters off screen:* our characters and props come from the base pass, so one outside the view casts no shadow
  into it; the shadow depth passes draw them (with their bones and transforms), to take from there.
- *Penumbra:* the sun's disk (`SourceRadius`, 0.0047) by one jittered ray a pixel a frame, blue noise over frames, left
  to the game's temporal upscaler (and Ray Reconstruction later): physically about 1 cm per metre, much sharper than
  the game's blurred cascades.

**Stage 2 in game (built 2026-11-14, stage 2 build 1).** The facts (Kalm, `tools/rdc_lighting_state.py`,
`captures/lighting_state_f8775`; `docs/recon.md` "The lighting list"): the whole lighting is one command list of the
RHI thread, submitted after the base pass lists; the light attenuation texture is cleared and stays a render target
through the static shadow projection (write mask .x .y, blend min) and the two cascades (.x .y, alpha blend), and one
barrier right before the sun's draw (14480) makes it ALL_SHADER_RESOURCE; the sun's draw binds scene colour and the
read-only depth, and its pixel shader's one SRV table holds the scene depth (t2), G-buffers A (t3) and B (t4); no
compute work comes before it in that list.
- *At the sun's draw* (`addon.cpp` AtSunDraw): the pipeline is the sun's when its vertex shader has
  `DrawRectangleParameters` and its pixel shader `LightAttenuationTexture`, `DeferredLightUniforms` and
  `SceneTexturesStruct_GBufferBTexture` (registers by reflection); the attenuation texture is render target 0 of the
  list's sun projection draws (pixel shader with `ShadowDepthTexture` or `StaticShadowDepthTileData`, write mask .x
  .y), its state followed through the list's barriers. Then: the frame's scene (below), our pass (`sun_pass.cpp`:
  the texture to RENDER_TARGET, our render target view, a full-screen triangle of `SunPS` writing .x and .y, the
  texture back) reading the scene depth and G-buffers through one-descriptor tables into the game's own table (no
  heap change) and the direction from the game's `DeferredLightUniforms`; then the game's render targets and depth,
  graphics root signature with every root argument set in the list (an unseen root buffer: no pass), compute state
  (when set in the list), pipeline and topology back. Delete (M4, `SunShadowsKey`) switches ours and the game's,
  with the per-frame scene work.
- *Frames and views by the View's contents* (2026-11-15, after the review of build 1). Presents say nothing about
  frames: with frame generation ReShade's present comes for every shown frame, generated ones included (FF7RebirthMods
  FrameLimit, measured), and Unreal 4.26 records base pass lists on worker threads, which can close frame F+1's lists
  before F is presented. So a frame and view is the View's own `View_StateFrameIndex` and `View_PreViewTranslation`
  (`ViewKey`, read by the CPU from the game's upload buffer once per list and View address; offsets in
  `src/view_layout.h`, checked by reflection: `docs/recon.md`, "The View uniform buffer"). Each list's character and
  prop instances go into a block of a ring, keyed by its view, once the list is submitted (draws of another view in
  it are left out); at the sun's draw, the view's scene takes the environment's instances (with the sun's own View
  and the last submitted base pass's `$Globals` for `MassiveEnvironmentOrigin`) and the blocks of that view; a
  character's occurrence (two characters of one mesh, each its own BLAS) is counted per view. The RHI thread submits
  a frame's base pass lists before it records that frame's lighting, so they are all in. A list with characters
  submitted after its view's scene is counted in the log (left out of those shadows).
- *A BLAS a list builds before it is submitted* (lists of two frames close interleaved): no other list refits, builds
  again or places that BLAS until the list is submitted (it may run after them on the GPU); they leave the section out
  for that frame (`sections_pending`). By lists, not by frame indices, which each view counts on its own; likewise
  draw blocks live 8 presents, the draw ring's own reuse window. A section whose opacity changes is built into a range
  of its own, so that instances written before keep a BLAS of their own kind (the alpha test also never reads a
  record for an instance without one).
- *The check traces the scene:* the depth check's rays go through the scene of its sample's view: the one the sun's
  draw built (the very TLAS our pass traces), once that list is submitted to the same queue; when none comes (the
  scene is off, no sun's draw for that view: a later frame's list is submitted), the check builds the scene the same
  way itself (`RecordScene`, with its copies of the View rows and origin). One builder for both, so the check's own
  environment pass is gone. Our own lists are submitted to the queue of the lists they follow, not the present's.
- *The scene every frame* (`capture_manager.cpp`): each character's and prop's section kept with its BLAS (props
  built once, again every 600 frames; characters skinned and refit every frame, built again every 64 frames,
  staggered; masked ones rebuilt non-opaque once their mask is in; dropped after 120 frames unseen); at the sun's
  draw, the environment's instances, the submitted blocks of its view copied after them and the TLAS, recorded in the
  game's list (two scene regions and TLASes alternating; the BLAS tables in six upload regions, each given back when
  the GPU is done with the list that read it).
- *Offline* (`tests/sun_shadow_test.cpp`, `tests/draws_test.cpp --timing`, all clean under GPU-based validation):
  the pixel pass equals the compute form on every Kalm pixel, leaves .z and .w alone, and a stand-in for the game's
  sun draw after it is bit-identical to its draw over the expected texture (breaking any one restore fails it); in a
  frame of its own the TLAS built at the stand-in sun's draw (45,335 instances) gives the same shadows; with frame
  F+1's character list closed before F's lighting, F's scene holds one frame's instances and F+1's its own, both
  right. GPU without the debug layer: the pass 0.4-0.6 ms at 1920 x 1080, the frame's instances and TLAS about 0.35
  ms, skinning and refitting all of Kalm's characters 0.22-0.24 ms (building them 1.3-1.5 ms). Since 2026-11-15
  (frames by the View's contents) also: presents of generated frames between them and F+1's lists in one
  ExecuteCommandLists change nothing, and a check sampled in F traces F's scene with exactly the numbers of a check
  that built its own (42,639 samples within 1%, 62,307 farther, 13 nearer; `tests/manager_test.cpp` and
  `tests/masked_scene_test.cpp` the same, sample for sample, the masked one with its masks); a second view's lists
  (its View 10 m off) go into its own scene only; a later frame's list that builds 64 BLASes before it is submitted
  keeps them out of the earlier frame's scene (that list waits for all 64); every dumped game shader with a View has
  the six members we read at our offsets (`tests/view_layout_test.cpp`). All clean under GPU-based validation; it
  found the in-place opacity rebuild above.
- *Session 14 (2026-11-15, `docs/recon.md` "Session 14"):* our pass on every sun draw, the check against the sun's
  scene 99.4% within 1% standing, every character in it; 96.5 against 112.0 fps (GPU-bound: our 1.6 ms); a clean exit;
  the user: "it looked good", more defined and higher resolution than the game's shadows.
  Failed: no characters in the check while ours is off, nor at once when switching back; sections left out for a frame
  while a pending list builds them; late character lists while walking; 6.5 ms of CPU a frame in our callbacks.
- *Stage 2 build 2:* (1) sections kept while ours is off (unseen counted in frames whose draws are processed, not in
  presents); (2) a section being built again keeps its last BLAS for the other lists until the build's list is
  submitted (no frame without it); (3) the late lists logged in detail (their frame and view against the scene's, the
  time), then fixed; (4) our callbacks' CPU time per kind in the log, then the per-section passes batched; (5) the flat
  shapes on the ground: which draws they are. Then session 15.
  Built 2026-11-15: (1) offline, after 150 frames off the check has all 177 of Kalm's character and prop instances
  and the first scene back on all of them (with sections aged by presents: 64, and 113 waiting; `manager_test`);
  (2) a later frame's list building 2 sections again: the earlier frame's list refits their BLAS before and its
  scene has all 177 with the same shadows (with them left out: 175, and 1,496 pixels of shadow differ; `sun_shadow_test`);
  (3) each late list noted (instances, frame, presents after its scene, a base pass in it or not), 4 a window; (4) the
  callbacks' time by kind and the capture's own work under its lock (list closes, of them the sections, sun draws,
  submissions, presents) in the log. `tools/session_summary.py` reads a session's log one window a line.
- *Session 14 pass:* the log shows our pass on every sun draw in the open world (sun draws = our passes, skips with
  understood reasons only), no character lists late and no sections waiting for an unsubmitted list in steady play,
  the views' frame index read, no pipeline left alone for its View layout, the checks against the sun's scene (none
  dropped) and within 1% as in session 13 (97-99.7%); the user sees ray-traced shadows
  (Delete switches): contact shadows under feet and props, leaf-shaped palm shadows, no acne or light leaks, hair not
  speckled, characters' shadows moving with them; the GPU time of the scene and pass in the log, and the frame rate
  with ours against the game's at the same spot; no hang, no flicker between ours and the game's, a clean exit.

**Code health before stage 3** (the survey of 2026-11-14; its items 1-3, the copied instance pass, the View layout
and the drifted comments, went in with the review fixes of 2026-11-15):
- (4) `capture_manager.cpp` and `addon.cpp` split by concern: the capture's bookkeeping, the environment, the
  characters and props, the scenes and the check; the add-on's pipelines, command list state, the passes it hooks,
  and the device, present and log. Done 2026-11-15: `capture_manager.cpp` (2,936 lines) into `capture_manager.cpp`,
  `capture_environment.cpp`, `capture_draws.cpp` and `capture_scene.cpp` with `capture_internal.hpp`, 70 functions
  moved verbatim; `addon.cpp` (1,573) into `addon.cpp`, `addon_pipelines.cpp`, `addon_lists.cpp` and
  `addon_passes.cpp` with `addon_state.hpp` (the state they share; what one file alone uses stays private to it),
  120 items moved verbatim (both checked by script). The add-on's load line now names the commit it is built from
  (`cmake/build_info.cmake`).
- (5) One root-signature helper for the five hand-written builders. Done 2026-11-15: `compute::MakeRootSignature`
  with `RootView`, `RootConstants`, `RootTable`, and `compute::MakeBuffer`, for every pass and the sun test.
- (6) Tests: the three near-identical frame loops and the two texture uploads shared, the older test on the shared
  setup.
- (7) This plan without the superseded drafts kept inline (the history is in `docs/recon.md` and git).
- (8) In FF7RebirthMods: one shared header for the helpers each add-on copies (logging, ini reads and writes, the key
  check; the code-patching helper of Frame Limit and NPC Motion).
Checks: every move is verbatim (the old files' code lines all in the new ones), every offline test passes under
GPU-based validation, and the add-on's log in game reads as before.

**Stage 3: ray-traced ambient occlusion, then local-light shadows**, with the same kinds of checks.

**Stage 4: materials at hit points** (needed for GI and reflections). Decide from stage 0 and 1 facts between:
(a) baking each mesh's material into UV-space textures with the game's own pixel shaders (our mesh shader puts the
mesh in UV space and feeds the game's pixel shader, which writes its G-buffer into our textures); (b) a world-space
cache filled from the G-buffer where surfaces were seen; (c) a constant per material. Check: base colour returned at
hits against the G-buffer for primary rays (P3R's check: median difference below 0.02).

**Stage 5: ray-traced diffuse GI** (one bounce: sun, sky and local lights at the hit), denoised by RR.

**Stage 6: ray-traced reflections.**

**Stage 7: path-traced mode** (ReSTIR direct and indirect light), denoised by RR.

**Stage 8: release.** README, settings, Nexus page and zip. Every public step needs the user's OK.

## Risks

- The meshlet format may be quantised or compressed and mesh streaming may evict data a BLAS needs; the scene only
  holds what the game has resident around the camera.
- Foliage needs opacity at any-hit; the Vegetation and Hair Fix's soft-edged hair fringe has no geometry of its own.
  Glass and other translucent surfaces are in our capture as solid triangles: they must not block the sun.
- Level of detail: our cut takes the finest resident LOD, while the game draws distant meshes coarser (capture session
  3: mostly 1-5% depth differences 13-60 m away, up to 11% at a grazing silhouette 27 m away). A shadow ray leaving
  the game's surface can hit our finer version of it: ray origins need an offset growing with distance, or a cut at
  the LOD the game draws near the camera.
- Cost at 4K on an RTX 5070 Ti, and VRAM next to the game's own.
- Game updates change shaders and buffer layouts.
- Until stages 2-6 land, the game runs without Shader Injector's SSGI, SSR and water changes.
