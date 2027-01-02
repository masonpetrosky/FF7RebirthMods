# Recon: what the game gives us for ray tracing

Evergreen renderer findings from RenderDoc captures and DXIL analysis. Chronological Nov 2026 in-game session logs (Probe sessions 1–7, Capture sessions 1–6, Sessions 14–45) and superseded Stage 1–4 design drafts live in [archive/recon-sessions.md](archive/recon-sessions.md).

## Contents
- No ray tracing in the game (2026-11-08)
- The Kalm frame (FF7RebirthMods `captures/ff7r_frame8775.rdc`, survey in `captures/survey_f8775`)
- The environment's mesh shader, decoded (2026-11-08)
- The environment's LODs (2026-11-08)
- Characters and other vertex-shader draws (2026-11-08)
- Masked surfaces: where the game cuts out leaves and hair (2026-11-08)
- Lighting passes and where each effect plugs in (2026-11-08)
- The sun's shadow texture (2026-11-08)
- The lighting list (2026-11-14)
- The View uniform buffer (2026-11-15)
- What casts the game's shadows (2026-11-08)
- The sun's shadow passes' draws (2026-11-15)
- The cruise ship's deck: two captures (2026-11-15)
- Our sun shadows against the game's (2026-11-08, offline)
- The game's meshes wind their front faces counter-clockwise (2026-11-21, offline on Kalm)
- The scene depth's state at the light draws and at SampleGI (2026-11-22, Kalm's capture 8775)
- The game's lights (2026-11-22, captures 8775, 7739 and 10115)
- The game's light shaders (2026-12-07, captures 9367, 8760 and 8775)
- NVIDIA's Ray Reconstruction guide against our inputs (2026-11-27)
- A frame with no world in it: a Queen's Blood match (2026-12-08)
- A camera ray as the game shows along it (2026-12-09)
- The subsurface pass and Ray Reconstruction (2026-12-09, capture 8760)
- Camera cuts (2026-12-09)
- Characters' glossy parts while they move: the hold (2026-12-09)
- Lamps that come into view (2026-12-09)
- Frame-time spikes while running (2026-12-09)
- The bake's extra light indoors (2026-12-09, capture 9367)
- Glowing props as lights (2026-12-10, captures 9367 and 8760)
- Our light where Ray Reconstruction has no history (2026-12-11)
- The picture gone white: a section's running mean past its cap (2026-12-11)
- Light that comes back with the view (2026-12-12)
- Light that came and went (2026-12-29)
- Bruises after a cut (2026-12-24)
- Bruises where skin meets skin (2026-12-25)
- The last shot's light after a cut (2026-12-25)
- People's light after a cut (2026-12-26)
- The first frame in the inn (2026-12-26)
- The lamps' shadows in a cut's first frame (2026-12-25)
- Hair under our lights (2026-12-24)
- Light from real sources alone (2026-12-28)
- What the cast is lit by (2026-12-24)
- The sun's dimmers (2026-12-24)
- The game's bake (2026-12-24)
- The probes' memory (2026-12-24)
- The light round a character (2026-12-24)
- Ambient occlusion beside our bounced light (2026-12-25)
- Rays that the game's shading makes useless (2026-12-25)
- Cut-out clothes are mostly whole (2026-12-25)
- Few lamps: a ray each (2026-12-25)
- White cloth: more rays (2026-12-25)
- The light on what moves (2026-12-26)
- Rays for faint lamps (2026-12-26)
- What a lamp costs in a close-up (2026-12-26)
- One pixel in four asks first (2026-12-26)
- Two pixels, one ray (2026-12-26)
- The game's passes beneath ours (2026-12-26)
- Water at the first flight transition (2026-12-26)
- Where the graphics card stopped (2026-12-26)
- What the instance table holds (2026-12-24)
- What our scene takes of the video memory (2026-12-25)
- Our copy before the drawn surface (2026-12-24)
- Cut-out props: whose mask, and where their UVs come from (2026-12-25)
- Props drawn twice: the ground of Chapter 10's airstrip (2026-12-25)
- The sun's shadow map of the level (2026-12-24)
- A place first seen (2026-12-12)
- Our noise after a turn (2026-12-12)
- Out of view, and a cache cell's one point (2026-12-13)
- Beyond the boat: a decode's sizes and a river's waterline (2026-12-13)
- When two lists offer the same Size (2026-12-13, session 116)
- The Chapter 12 flight (2026-12-13 and 14, sessions 117 to 139)
- Streamed opacity and water inputs, 2026-12-23
- Character samples

## No ray tracing in the game (2026-11-08)

- `End/Config/DefaultEngine.ini` (unpacked in `FF7RebirthMods/gamedata`) sets no `r.RayTracing`; Unreal 4.26's default
  is off, so the cooked shaders have no ray tracing permutations. `BaseEngine.ini` and `DataDrivenPlatformInfo.ini`
  only describe what the platform could support.
- Renderer settings that matter: `r.AllowMeshShaderForStaticMesh=1`, `r.AllowMeshShaderForPrefabStaticMesh=1`,
  `r.AllowMeshletLODOnlyForStaticMesh=1`, `r.AllowMeshletLODOnlyForPrefabStaticMesh=1`, `r.MeshStreaming=1`,
  `r.MassiveEnvironmentStreaming=1`, `r.Shadow.PerObject=0`, `r.Shadow.Preshadows=0`; D3D12, SM6.

## The Kalm frame (FF7RebirthMods `captures/ff7r_frame8775.rdc`, survey in `captures/survey_f8775`)

- 2,088 actions: 770 `DrawIndexedInstanced`, 524 `Dispatch`, 332 `ExecuteIndirect` (98 indirect dispatches,
  59 `IndirectDispatchMesh`, 9 indirect indexed draws).
- Mesh-shader dispatches at 4413-4596 and 7913-8096 (depth-only passes before the base pass), 8211-9787 and
  10280-10313 (shadow passes), 11435-11682.
- GPU culling before them: compute passes with `NumCulledControlPointsSRV`, `CulledControlPointsSRV`,
  `ControlPointsSRVs` (several buffers) and `PrimitiveInfosSRVs`; a mesh-mip request pass (`RequestedMeshMipIndices`,
  `RequestedTextureSizes`) feeds streaming. The game's shaders keep their reflection names, so RenderDoc shows
  binding names.
- Base pass 12323-13958: 177 `DrawIndexedInstanced` into scene colour RGBA16F, GBufferA R10G10B10A2, B and C BGRA8,
  D and E BGRA8, velocity. Shadow passes 8912-8986 and 9841-11031 into a 4096x2048 R16 depth atlas.
- Lighting after the base pass (event IDs from the Shader Injector work): local lights 14287-14320, sun 14481,
  SampleGI 14538 (compute: volume irradiance, ambient cube, sky/ground gradient), SSR 14550, ambient/reflection
  composite 14568, water 14659, fog 14682.
- From the Texture Upscaler's work: the environment's UV0 reaches the pixel shader in `COLOR0.xy`.

## The environment's mesh shader, decoded (2026-11-08)

Kalm event 11450 (`tools/rdc_meshdispatch.py`, dump in `captures/meshdispatch_f8775_11450`): an indirect mesh
dispatch of 64 x 13 groups in the pass before the base pass, mesh shader `MainInBasePass` (SM 6.6, hash
fc09557e...), no amplification shader, 128 threads, one meshlet per group. It reads (array `[]` = one element per
rendering group, indexed non-uniformly; two elements in use there):

| Binding | Contents |
|---|---|
| `BatchedMeshletsSRV` (uint2) | the culled, LOD-selected meshlets: `x & 0xFFFFFF` meshlet, `x >> 24` rendering group (minus `MassiveEnvironmentCounts.x`), `y & 0xFFFFF` control point, `y >> 20` 12 bits passed on to the pixel shader |
| `BatchedMeshletsOffset0`, `RearrangedIndirectDispatchMeshInstanceCountSRV` | start and count of this dispatch's entries (indexed by `MassiveEnvironmentCounts.y`); groups past the count output one zero triangle |
| `MeshletsSRVs[]` (`FMeshlet`, 16 B) | vertex count, vertex offset, triangle count, triangle offset (DirectXMesh's layout) |
| `UniqueVertexIndicesSRVs[]` (uint) | meshlet vertex -> vertex index |
| `PrimitiveIndicesSRVs[]` (uint) | one triangle per word: three 10-bit meshlet-local indices |
| `PositionsSRVs[]` (float) | plain float3 positions, 12 bytes a vertex (a pool: the buffer is larger than its data) |
| `TexcoordsSRVs[]` (half2), `TangentsSRVs[]` (R10G10B10A2) | UV0; an octahedral tangent frame |
| `ControlPointsSRVs[]` (`FMassiveEnvironmentControlPoint`, 32 B) | `int` (unused here), float3 position at +4, float4 rotation quaternion at +16: an instance, rigid, no scale |
| `$Globals` | `MassiveEnvironmentOrigin`, `MassiveEnvironmentCounts`, culling planes and HZB parameters |
| `MassiveEnvironmentRenderingGroups` | `RenderDataPositions[128]` (each group's origin in world space), `RenderDataOffsets[128]` |

Vertex: `translated world = rotate(q, position) + control point + RenderDataPositions[group] +
MassiveEnvironmentOrigin.xyz + View_PreViewTranslation`, then `View_TranslatedWorldToClip`. Instances are rigid
transforms, so each one maps onto a ray-tracing instance as it is.

**Check passed** (`tools/check_meshlet_decode.py`): every meshlet decoded from the raw buffers in Python matches
RenderDoc's mesh shader output: 832 of 832 meshlets with the same vertex and triangle counts, identical triangles,
largest clip-space difference 0.0004 (4e-7 relative, float32 rounding). The decoded vertices are Kalm's buildings
around the camera (24 x 30 x 9 m). This is stronger than the plan's depth comparison.

The pixel shader is bindless: `MaterialInfosSRVs[]` (112 B per material) and one large `MaterialTextures` array
(per material a BC1 sRGB base colour, a BC5 normal map and BC4 masks). So hit points can likely read the
environment's materials the way the game does (stage 4).

`View_DirectionalLightColor` and `View_DirectionalLightDirection` are in the View constant buffer (offsets 2832,
2848): the sun for stage 2.

## The environment's LODs (2026-11-08)

Three compute passes per view pick the meshlets (Kalm main view: 2334, 2478, 2500; dumps in
`captures/meshdispatch_f8775/eid_2334` and `captures/lodpasses_f8775`). Structures as typed in the DXIL; field
meanings from how the shaders use them:

| Structure | Size | Fields used |
|---|---|---|
| `FMassiveEnvironmentControlPoint` | 32 | +0 int: primitive index (`& 0x3FFFFFFF`; bit 30 switches the group's LOD scale off), +4 float3 position, +16 float4 quaternion |
| `FMassiveEnvironmentPrimitiveInfo` | 144 | +0 first mesh, +4 last mesh (a prefab = a range of meshes), +12 flags (bit 1: its meshes have the LOD hierarchy; session 31), 16 ints, then float3/float4 bounds |
| `FMassiveEnvironmentMeshInfo` | 112 | +0 material, +12 root LOD hierarchy node, +20 number of mips, +32 bounding sphere (mesh space), +48 float[16] error limit per mip |
| `FMeshletLODHierarchyNode` | 416 | 8 children: +16 c bounding sphere, +256 + 16 c `.w` the child's error, +384 + 4 c reference (-1 empty, top bit set = LOD group `& 0x7FFFFFFF`, else a node) |
| `FMeshletLODGroup` | 64 | +0 first entry, +4 count (entries in `MeshletGroupIndices`), then 3 float4 |
| `MeshletGroupIndices` | 4 | entry -> meshlet index |
| `FMeshletCullData` | 68 per meshlet | +0 culling sphere, +16 LOD sphere, +32 the meshlet's own LOD error (0 = finest), +36 float3, +48 float, +52 float3, +64 int |
| `CurrentMeshMipIndices` | 4 per mesh | the finest mip streamed in |

1. **2334 (shader3988, instance culling):** for each culled control point, for each mesh of its primitive: the mip
   the screen size wants (requested from streaming through `RequestedMeshMipIndices`), then
   `mip = max(wanted, CurrentMeshMipIndices[mesh])`, so never finer than what is resident; writes a LOD node
   `{material << 16 | control point int & 0xFFFF, group << 24 | control point, root node, asint(error limit of mip)}`.
2. **2478 (shader4001, `ComputeMassiveEnvironmentGenerateBatches`):** walks the 8-wide hierarchy from the root;
   visits a child when `error limit < child error` and its projected error is large enough; a LOD group child is
   written out in chunks of 64 meshlets: `{flags 0xC0000000 | ..., group << 24 | control point, first entry |
   count << 24, asint(error limit)}`.
3. **2500 (shader4003, `GenerateMassiveEnvironmentBatchedMeshlets`):** per entry, `meshlet = MeshletGroupIndices
   [first + i]`; frustum test on the culling sphere; LOD test: drawn when the meshlet's error is 0, or
   `scale * error <= max(scale * error limit, projected bound)` (the scale is `LODParameters.x` times the group's
   `RenderDataLODParameters`); appends `BatchedMeshlets`.

For ray tracing the same cut works without the camera: from `MeshInfo` +12 with the error limit of
`CurrentMeshMipIndices[mesh]`, visit children whose error is above the limit, and take the meshlets whose own error
is at most the limit. That is the finest detail streamed in, independent of the view, and a BLAS holds one mesh at
one cut, shared by all its control points.

**Check passed** (`tools/check_lod_cut.py`, Kalm chain 2334/2478/2500, dump in
`captures/lodpasses_f8775_bufs`): for each of the 477 LOD nodes the game walked, our camera-independent cut at the
game's error limit was computed from the capture's buffers. All 3,045 meshlets the game selected (772 drawn, 2,273
occluded and kept for its second occlusion pass) are in our cut; none missing, none coarser. Our cut holds 77,988
meshlets for those 404 control points: their whole meshes, including the parts outside the view. Notes: the
meshlet pass's `BatchableCountsParameters` sits at packoffset 416 (400 in the other two), and its `.y` (5 here)
is added to the local rendering group in the stored entries.

**How the passes number the groups** (`tools/rdc_group_map.py` over the whole Kalm frame, 172 dispatches that read
`ControlPointsSRVs`, in `captures/group_map_f8775.json`). The environment runs as chains of four compute passes,
one chain per set of groups and view: shader 3941 (culls the control points), 3988 (the culling pass above,
`GenerateMassiveEnvironmentBatchedNodesCS`), 4001 (LOD), 4003 (meshlets), e.g. 2531/2570/2600/2622 for global groups
12-13, which the base pass draws at 11450. Each chain's four passes give their array elements the same buffers (a
local numbering); the meshlet pass makes them global with `BatchableCountsParameters.y` and the base pass makes them
local again with `MassiveEnvironmentCounts.x`. Every one of the 20 global groups that both a meshlet pass and a base
pass read has the same `ControlPoints` buffer in both, so a group's buffers are the same in its chain and its base
pass, and a fingerprint of an element's control points identifies its group in any pass. Each pass finds its work
and indexes its arrays like this (the safety rule needs exactly these):

| Pass | Work count | Work entry | Array element |
|---|---|---|---|
| culling (3988) | `NumCulledControlPointsSRV[4 BatchableCountsParameters.w]` | `CulledControlPointsSRV[i]` (uint; i = thread) | `entry >> 24` (control point `& 0xFFFFFF`) |
| LOD (4001) | `RearrangedIndirectDispatchInstanceCountSRV[BatchableCountsParameters.w]` | `BatchedNodesSRV[i]` (int4; i = group) | `.y >> 24` (control point `.y & 0xFFFFFF`) |
| meshlets (4003) | `RearrangedIndirectDispatchInstanceCountSRV[BatchableCountsParameters.x]` (at 416) | `BatchedNodesSRV[i]` (int4; i = group) | `.y >> 24` |
| base pass (3944) | `RearrangedIndirectDispatchMeshInstanceCountSRV[Counts.y]` | `BatchedMeshletsSRV[BatchedMeshletsOffset0[Counts.y] + i]` | `(x >> 24) - Counts.x` |

The shadow views run their own compute shaders (110022-110045) and mesh shaders (109982, 109985, 110012).

## Characters and other vertex-shader draws (2026-11-08)

The base pass's 177 `DrawIndexedInstanced` draws (Kalm 12323-13958) are characters and what they carry: 159 GPU
skinned (NPC Motion's recon), the rest static meshes on Unreal's GPU scene. Dumps in `captures/vsdraws_f8775`
(`rdc_meshdispatch.py` now also saves the input assembler: `ia.json`, vertex and index buffers).

- **Skinned** (event 12361, Unreal 4.26's GPU skin vertex factory): positions `R32G32B32_FLOAT` (stream 0),
  bone indices `R8G8B8A8_UINT` and weights `R8G8B8A8_UNORM` (stream 3, offsets 0 and 4; `ATTRIBUTE14`/`15` alias
  them: 4 influences), 16-bit indices, the draw a section of its mesh (`indexOffset` 192). Bone `b` is four float4
  rows `BoneMatrices[4 b + r]`, `.xyz` used: a 4x3 matrix with the translation in row 3. `skinned = [p, 1] x
  sum_k w_k B_k`, then `x Primitive_LocalToWorld` (constant buffer, row vectors) `+ View_PreViewTranslation`.
- **Static** (event 12347, local vertex factory): positions in stream 0 and a per-instance `R32_UINT`
  (`ATTRIBUTE13`) = the GPU scene primitive ID; `View_PrimitiveSceneData` holds 28 float4 rows per primitive in this
  game, `LocalToWorld` rows 0-3, `PreviousLocalToWorld` rows 10-13.

**Check passed** (`tools/check_vs_draw.py`): both rebuilt from their raw inputs match RenderDoc's vertex shader
output: the skinned section's 430 vertices (1,752 indices) within 0.00034 in clip space (1.3e-7 relative), the
static mesh's 1,097 vertices (GPU scene primitive 2956) within 0.00031 (1.1e-7). A compute pass of ours can skin
characters exactly as the game does, for a BLAS refit every frame.

**Census of the base pass** (`tools/rdc_draw_census.py` on Kalm 12323-13958, `captures/draw_census_f8775`):
- 159 skinned draws: 140 distinct sections (vertex buffer, index buffer and index range), 478,926 triangles, 11 vertex
  shaders, 16-bit indices in 145 and 32-bit in 14. 18 GPU scene draws: 14 sections, 11,094 triangles, one vertex
  shader, 16-bit indices, one instance each. All have float3 positions in vertex buffer 0. In game (capture session
  3's counts, every pass, shadows included) 106-397 skinned and 74-642 GPU scene draws a frame.
- Where the inputs are (reflection of the two vertex shaders): skinned: `BoneMatrices` (`Buffer<float4>`) at t0 of
  the vertex shader's SRV table, `$Globals` b0, `View` b1, `Primitive` b2 (`LocalToWorld`), bone indices and weights
  in vertex buffer 3 (8 bytes: four uint8, four unorm8). GPU scene: `View_PrimitiveSceneData` at t0 (one 3.5 MB buffer,
  28 float4 per primitive), `View` b0, the primitive ID per instance in vertex buffer 1 (uint32).
- States at the draw as RenderDoc tracks them: the static vertex and index buffers still show their creation upload's
  state (COPY_DEST for most, COMMON or GENERIC_READ for a few), which is in effect COMMON: every buffer decays to
  COMMON when an ExecuteCommandLists finishes and is promoted on use, so our compute passes and BLAS builds can read
  them in the same list after the game's draws (promotions to read states accumulate). The bone matrices, the
  `Primitive` and `View` constants and the instance IDs live in upload-heap rings (GENERIC_READ: readable as they
  are; the same 8 MB buffers hold all three); the GPU scene buffer is in ALL_SHADER_RESOURCE.
- **Every draw rebuilt on the CPU** (`tools/export_draws_reference.py` saves each draw's inputs and RenderDoc's clip
  positions per index to `captures/draws_f8775`; `tools/check_draws_reference.py`): all 177 match the game's vertex
  shaders, the props within 1.6e-7 and the characters within 1.9e-7 relative. Two facts on the way: a skeletal mesh's
  vertex buffer holds all its sections, each with its own bone map, and a draw binds only its section's bones, so
  only the vertices its indices reference can be skinned (others index bones past the view); and the largest mesh
  (165,255 vertices, 14 sections drawn with 32-bit indices: Cloud, by its size) has eight influences, a 16-byte skin
  stream with the extra indices and weights (`ATTRIBUTE14`/`15`) at 4 and 12 (with four they alias `ATTRIBUTE3`/`4`).
  Unreal suballocates static buffers: one prop's vertices and indices are two ranges of the same resource.
- **Which lists draw what** (`tools/rdc_submissions.py`, `captures/submissions_f8775`): the environment's base pass is
  eight parallel command lists submitted together (event 11396; its dispatch 11450 is in the list 11407-11453), and
  the characters and props are four more lists submitted later (12298: lists 12304-12751, 12752-13162, 13163-13550,
  13551-13960). So a check at the environment pass's close can never hold this frame's characters: they are recorded
  in other lists, maybe on other threads at the same time, and run after it.

## Masked surfaces: where the game cuts out leaves and hair (2026-11-08)

From the Kalm frame (`captures/envshaders_f8775`; `tools/rdc_batches.py` and `tools/batch_materials.py` for the
environment's batches and materials, `captures/batches_f8775.json`; `tools/rdc_draw_ps.py` for the characters' and
props' pixel shaders, `captures/draw_ps_f8775`).

**The environment.** The base pass never discards (its three variants, 11450, 11650 and 11682, draw where the depth
prepass left its depth). Masked surfaces are cut out in the depth prepass and the shadow passes, by their own
pipelines: the environment's mesh dispatches come in six kinds, each drawing one batch of the batched meshlets
(`$Globals.MassiveEnvironmentCounts.y`; the prepass reads its first entry at `BatchedMeshletsOffset0[4 b]`, the base
pass at `[b]`):

| Mesh shader | Pixel shader | Dispatches | What |
|---|---|---|---|
| 3939 | 3938, no discard | 20 (4413-4596, 7913-8096) | opaque prepass, batches 0-8 and 14 |
| 109937, 109999 | 109936, discards | 10 (4513-4582, 8013-8082) | masked prepass, batches 9-13 |
| 109982 | none | 6 | opaque shadow depth |
| 109985, 110012 | 109984, discards | 6 | masked shadow depth |
| 3944, 110033, 109996 | no discard | 11 (11435-11682) | base pass |

- The masked prepass keeps a pixel when `MaterialTextures[t].SampleBias(View_SharedAnisotropic4XWrappedSampler, uv,
  View_TemporalSamplerBias.w).x > noise * 255/256 + 1/512`, the noise from `View_SpatiotemporalBlueNoiseVolumeTexture`
  at (x & 127, y & 127, `View_StateFrameIndex & 7`). The masked shadow pass keeps a texel when the same channel
  (bias 0) is at least 0.5: a plain test, no noise. Stage 2's shadows replace these, so 0.5 is our threshold.
- `uv` is UV0 from `TexcoordsSRVs[group]` (`R16G16_FLOAT`). In events 11450 and 11650 use the vertex index.
  Event 11682 uses twice that index for UV0 and the next entry for UV1. See session 133.
  The base pass's mesh shader binds the same arrays (space 7, and `TangentsSRVs` in space 8), so the decode we run
  through its tables can write the UVs beside the positions.
- `t` = `MassiveEnvironmentCullingGroups[group].z` + the material index: the masked passes bind a table of their own
  with one slot per material (in the prepass's constant buffer each group's int4 is (material count, running total,
  first slot, first slot)). The batching passes carry the mesh's material index (MeshInfo +0) down to every batched
  meshlet (`GenerateMassiveEnvironmentBatchedNodesCS` puts 14 bits of it in each meshlet node, and each batched
  meshlet's second word keeps 12 of them above its control point). Checked: dispatch 4564 draws group 0's materials
  2 and 6-10 and reads exactly mask slots 2 and 6-10; dispatch 4526 reads group 2's materials 11, 12, 13 and 57 at
  slots 41, 42, 43 and 87 (first slot 30) and group 3's at 102 plus theirs.
- The masks are `BC4_UNORM` textures that only the masked passes read (none of 40 real ones is read by a base pass
  dispatch). A material without a mask has a shared placeholder in its slot (resource 774 here): 8 of the 48 masked
  pairs drawn. So batches are formed per primitive (a masked prefab's opaque meshes are drawn in the masked batch,
  their test always passing), and the 112-byte material record has no field that says masked: its first ints are
  texture indices (relative to the group's first texture in the base pass's own table), the rest -1, then one
  texel-density float repeated seven times (the texture streaming's: `RequestedTextureSizesUAV`).

Found while building the capture of the masks (2026-11-08):
- The masked prepass's `MassiveEnvironmentCullingGroups` (b2) holds per group `RenderDataCounters` (int4: `.z` and `.w`
  the group's first mask slot, a running total of the groups' material counts; `.x` is not the material count: 3,572
  for a group of 12 materials), then `TextureOffsets` (the texture streaming's), `RenderDataPositions` and
  `RenderDataLODParameters`. Its pixel shader has a `$Globals` of its own (`MassiveEnvironmentCounts` at +16, its
  `.x` the slots it clamps a mask index to: 32 in dispatch 4564, while a later group's first slot is 102), so only the
  masks a dispatch's own batch draws are safe to read.
- The opaque prepass (mesh shader 3939, Kalm 4413) has a pixel shader without `MaterialTextures`: that is what tells
  the two prepass pipelines apart (their mesh shaders declare the same resources).
- The placeholder in the slots of materials without a mask (resource 774) is a 4 x 4 `BC4_UNORM` of 255; another, of
  0 (776), sits in the base pass's tables. Kalm's real masks are 128-2048 texel atlases of grass, stems, flowers and
  leaves, 8-78% of their texels at least 0.5.
- The GPU's BC4 decoding (RTX 5070 Ti) differs from the format's exact interpolation by up to 5/255: of Kalm's masks
  0.1% of the texels, all within six steps of 0.5, come out on the other side of 0.5 than a decode by the spec.
- **BC4 metallic, 2026-12-24.** On ship metal maps the discrepancy reaches 6.2/255. To measure it independently,
  make a 256×4 texture of 64 blocks. A pair of adjacent blocks holds the same endpoints with codes 0–3 and 4–7
  in the top row. Use (255, 0), (0, 255) first, then (73n, 151n) mod 256 for n from 2 to 31. Read the red
  channel through the same 256-load shader as the sRGB ramp. The interpolants of the second endpoint have
  numerators 36, 72, 113, 144, 185, 221 over 257 in eight-value mode and 48, 96, 161, 209 over 257 in
  six-value mode. The two special codes remain 0 and 1. All 256 readings agree within 0.00007 on the byte
  scale. Use this second decoder with the measured BC1 decoder in the albedo test. The CPU comparison still
  requires agreement within one step of a byte and the mean still uses the specification.

**Characters and props.** Of Kalm's 177 base pass draws, 43 skinned ones have a pixel shader that discards (four
shaders), the GPU-scene props none (Costa del Sol's and Junon's do: "Cut-out props"). Three of the four shaders (42 draws, 0.24 M triangles) first fade by
`Primitive_DynamicCoverage` (the dither for characters close to the camera) and then keep a pixel when
`Material_Texture2D_5.SampleBias(View_SharedAnisotropic4XWrappedSampler, TEXCOORD0, View_TemporalSamplerBias.w).x`
beats the same noise; `TEXCOORD0` is the first UV, vertex attribute `ATTRIBUTE5` (vertex buffer 2, `R16G16_FLOAT` at
offset 0); the first such mask is a 64 x 64 `BC4_UNORM`. The fourth (one draw, 616 triangles) is an effect material
(a texture's alpha with `View_PerlinNoiseVolumeTexture`). No base pass draw is of a third kind (neither skinned nor
on the GPU scene), so the pole capture session 4 lacks is drawn elsewhere: to find in a capture of that area.

## Lighting passes and where each effect plugs in (2026-11-08)

Kalm events after the base pass (vanilla: the capture ran without hook DLLs, so this is what runs now that Shader
Injector is gone). Dumps in `captures/lighting_f8775`.

| Pass | Event | What it does | Our effect's slot |
|---|---|---|---|
| SSAO | 14258 | writes `ScreenSpaceAOTexture` (R8 1920x1080, tex 2294) | ray-traced AO: overwrite it after this pass; the sun pass, the local lights and the composite read `.x` |
| Sun shadow projection | 14422-14433 | 3 draws into `LightAttenuationTexture` (B8G8R8A8 1920x1080, tex 3904) | ray-traced sun shadows: write our visibility into `.x` (and `.z` = 1) after these draws |
| Sun (`DirectionalLight` PS) | 14481 | full-screen draw into scene colour; shadow = `LightAttenuation.x * .z`; screen-space contact shadows from the closest HZB; `DeferredLightUniforms`: direction (0.504, 0.646, 0.574), colour 70,000, source radius 0.0047 (the sun's angular size: soft penumbras for free) | the game's own lighting with our shadow term |
| Local lights | 14287-14320 | one draw per light; `DeferredLightUniforms`: position, inverse radius (here 1/800 cm), colour, direction/tangent, spot angles (-2, 1 for a point light), source radius (25 cm); unshadowed lights get a 1x1 dummy `LightAttenuationTexture` | ray-traced local shadows: our own attenuation texture bound at the light's draw |
| SampleGI | 14538 | compute: the game's precomputed light probes (14 "light environments", probe bounds, occluder triangles) -> `EnvironmentIrradianceA/B` (RGBA16F full screen) | ray-traced diffuse GI: these two textures (encoding to decode in stage 5) |
| SSR | 14550 | `ScreenSpaceReflectionsTexture` (RGBA16F, tex 3905) | ray-traced reflections: this texture (decoded 2026-11-23: pre-exposed colour, alpha the weight of a log-space blend with the cubemaps; docs/plan.md, stage 6) |
| Ambient + reflection composite | 14568 | compute: G-buffer, SSR, AO, `EnvironmentIrradianceA/B`, the reflection cubemaps (bindless) -> scene colour | unchanged; it blends what we put in its inputs |

The sun is also in the View constant buffer (`View_DirectionalLightColor` at 2832, `View_DirectionalLightDirection`
at 2848).

## The sun's shadow texture (2026-11-08)

Kalm, `captures/shadowproj_f8775` (the projection draws) and `captures/lightatten_f8775` (`LightAttenuationTexture`,
tex 3904, 1920 x 1080 `B8G8R8A8`, saved before 14422, at 14429 and before the sun's draw 14481):
- The texture starts the frame at 1 in every channel. The static shadow projection (14422, `MainStaticShadowPS`: a
  precomputed shadow map of the static scene in tiles, `StaticShadowDepthTileData`) and then two cascade draws (14430
  and 14433, the 4096 x 2048 `ShadowDepthTexture` atlas) write `.x` and `.y` only, combined by minimum: after the
  static projection 44% of the pixels are 0, after the cascades 46% (35% fully lit). `.z` and `.w` stay 1 (no per-object
  shadows in this frame). In Unreal's layout `.x` and `.y` are the whole-scene shadows of opaque and subsurface
  materials, `.z` and `.w` the per-object ones; every projection shader writes one value to all four outputs, the
  blend state choosing the channels.
- The sun's draw (`DirectionalVertexMain` with `DrawRectangleParameters`: full screen; `DeferredLightPixelMain`) reads
  the texture at the pixel and lights with `.x * .z`, then fades toward 1 with `DeferredLightUniforms_DistanceFadeMAD`
  (the first two floats of that buffer: `saturate(depth * x + y)` squared) and adds an 8-step screen-space contact
  shadow. Local lights use `RadialVertexMain` (light volumes) with the same pixel shader's other permutations.
So our visibility goes into `.x` and `.y` (write mask red and green), `.z` stays the game's.

## The lighting list (2026-11-14)

Kalm, `tools/rdc_submissions.py` from 13960 (`captures/submissions_f8775_lighting`) and `tools/rdc_lighting_state.py`
over 14199-14490 with the state at 14422, 14430, 14433 and 14481 (`captures/lighting_state_f8775`):
- Everything from the SSAO (14258) through the sun (14481), SampleGI, SSR and the composite is ONE command list
  (14199-15536), the RHI thread's own, submitted after the character lists (12298) and two small lists in between. In
  Unreal 4.26 the base pass lists are translated by worker tasks (they may close before the RHI thread presents the
  frame before), and the RHI thread submits them (its wait-and-submit command) before it goes on recording the frame's
  lighting: so at the sun's draw, that frame's lists are all submitted. Which lists are that frame's is told by their
  View's contents, not by presents ("The View uniform buffer").
- The light attenuation texture (res3904) is cleared at 14412 and is the render target (`RENDER_TARGET`) of the static
  projection (14422: write mask 3 = .x .y, blend One/One Min) and the cascades (14430, 14433: write mask 3,
  SrcAlpha/InvSrcAlpha Add: their fade), with the read-only scene depth (res2289, D32S8) bound for depth bounds
  tests; draws into a 3D texture follow (14434-14464: the translucency lighting volume); then one barrier (14480)
  takes it `RENDER_TARGET` -> `ALL_SHADER_RESOURCE` right before the sun's draw.
- The sun's draw (14481): `DrawIndexedInstanced` of 3 indices, viewport and scissor 1920 x 1080, render target scene
  colour (res2374, R16G16B16A16_FLOAT) with the read-only depth; vertex shader View (b0) and `DrawRectangleParameters`
  (b1); pixel shader one SRV table (t0 blue noise, t1 thin film, t2 scene depth, t3-t7 G-buffers A-E, t8 SSAO, t9
  light attenuation, t10 closest HZB), `$Globals` b0, View b1, `DeferredLightUniforms` b2 as root constant buffers;
  root signature res3957 of 7 parameters. No compute work in the list before it (only draws from 14199 to 14481).
- `View_StateFrameIndex` is at byte 2800 of the View uniform buffer in the sun's pixel shader and in the characters'
  and props' vertex shaders alike (the same View layout everywhere).

## The View uniform buffer (2026-11-15)

- The members our code reads, by byte offset (`src/gpu/view_layout.h`, included by C++ and HLSL alike):
  `View_ClipToTranslatedWorld` 768 (rows 48-51), `View_TranslatedWorldCameraOrigin` 1216, `View_PreViewTranslation`
  1248, `View_ViewRectMin` 2528, `View_ViewSizeAndInvSize` 2544, `View_StateFrameIndex` 2800. In all 66 of the 92
  game shaders dumped from Kalm that declare a View (the environment's culling chains, mesh and pixel shaders, the
  lighting, the shadow projections' pixel shaders, the character and prop draws) all six are at these offsets
  (`tests/view_layout_test.cpp --all`); DXC's reflection lists a constant buffer's members whether the shader uses
  them or not. The other 26 declare no View (the shadow projections' vertex shaders, some compute and prepass
  shaders).
- The add-on checks them in the reflection of each shader whose View it reads (the base pass's mesh shader in its
  constant table, the characters' and props' vertex shaders, the sun's light pixel shader) and leaves a pipeline alone,
  with a log line, when one differs.
- A frame's View is bound at several addresses with the same contents (Kalm: the base pass's res70466 +7118848, the
  sun's res109877 +2876928), so a view is known by its contents: `View_StateFrameIndex` with
  `View_PreViewTranslation` (`ViewKey` in `capture_manager.hpp`), read by the CPU from the upload buffer the game's
  single-frame uniform buffers live in.
- With frame generation (DLSS-G; the game offers 2x to 4x, NVIDIA's app up to 6x) ReShade's present event comes for
  every shown frame: N of them between two frames of the game's, at even times, from Streamline's own thread, in the
  middle of a frame's recording. And the base pass is recorded on some ten threads, perhaps before the frame before it
  is finished. So no present says where a frame begins. What does (2026-12-25):
  - the game's DLSS evaluation, once a frame. `FrameClock` (`src/gpu/frame_clock.hpp`) lets one present a rendered frame
    through, and that is what the add-on counts and its log calls a present (`g_presents`, `kPresentsLately`). After
    twelve shown frames without an evaluation (a menu, a movie, loading) each counts.
  - `View_FrameNumber` (+2792), the same in every View of a frame, a shadow pass's too. What belongs to one frame asks
    for it, or is decided once a view (Tier 2's lamps, the lights path tracing takes).
  - The jitter in pixels, `View_TemporalAAParams.zw`: the evaluation's own to four decimals in 204 of 204 logged. It
    comes back after 32 frames (8 in the game's own setting). NPC Motion finds an evaluation's camera by it
    (`../NpcMotion/docs/ray-reconstruction.md`).
  - The clear of the scene depth before the prepass. Its stencil is cleared a second time after the base pass, for which
    ReShade's event has no depth. The hair fix begins its frames there.

## What casts the game's shadows (2026-11-08)

Kalm, every indexed draw with its depth target (`tools/rdc_draw_targets.py`, `captures/draw_targets_f8775`) and the
shadow passes' pixel shaders (`tools/rdc_draw_ps.py` with `RDC_MIN_TARGETS=0`, `captures/shadow_ps_f8775`):
- The cascades' atlas (4096 x 2048 `R16_TYPELESS`) gets 209 indexed draws in 8912-11031, every one a skinned or GPU
  scene draw whose vertex shader binds `ShadowDepthPass` (vertex shaders 109955, 109949, 109977, 117963 and six
  more), no colour target, a 2040 x 2040 viewport per cascade. They draw the same sections as the base pass: Cloud's
  hair, body and sword are the same index buffer ranges.
- A base pass section casts when a shadow depth draw draws its index buffer range (`tools/export_casters.py`): 104 of
  Kalm's 177 do, 73 do not. Left out per section while the rest of the mesh casts: the small parts of every
  character's face (Cloud's lashes, 17,916 triangles of solid strands, pixel shader 3986; the eyes, 110087, 64
  triangles on an NPC; the teeth, 150-170 triangles with 110061; the masked brows and lashes, 110084). Left out whole:
  the lamp posts (a 4.45 m pole, 1,951 triangles, and its 108-triangle head), the lanterns of the wall shrines, two
  other props, and one 225-234 triangle masked mesh per NPC (110084). So in this game the lamp posts cast no sun
  shadow at all.
- **The skin of the face casts** (corrected 2026-12-24: the 17,916 triangles stood here as Cloud's face). In Costa's
  frame 22745 Cloud's head, ears and neck are one skin section of 19,818 triangles, drawn into the cascade, and the
  17,916 cover 21 x 4 pixels at the eyes. So a head is solid in our scene, and what lies on its skin (brows, stubble)
  has a solid surface a millimetre or two below it ("Hair under our lights").
- Masked casters (24 of the base pass's draws: hair 110152 seventeen times, 110169 twice, 110084 four times, one
  616-triangle section of the sword) are cut in the shadow pass by `Material_Texture2D_5.SampleBias(uv, 0).x >= 0.5`
  at the vertex UV (`TEXCOORD0`) and `Primitive_DynamicCoverage > (checker ? 0.666 : 0.334)`, a fade dithered on a
  2 x 2 checker of the pixel position (pixel shaders 109950, 109953, 109988; 109980, the sword's, loads
  `Material_Texture2D_15` instead): the environment's masked shadow pass's plain threshold, no noise.
- The add-on follows the game: shadow depth pipelines are known by `ShadowDepthPass`, the sections they draw (index
  buffer, first index, count) are kept for the session, and a base pass section none of them drew goes into our TLAS
  without the instance mask's casters bit, which the sun's rays ask for (`draws.hpp`).

## The sun's shadow passes' draws (2026-11-15)

Kalm, for casters out of view (stage 2 build 3): every skinned and GPU scene draw of the cascades (8912-11031) and
of the base pass (12323-13958) with what it binds (`tools/rdc_shadow_draws.py`, `captures/shadow_draws_f8775`), read
with `tools/shadow_draws_report.py`.
- Two cascades in the atlas: the near one 13 draws, the far one 196. 183 skinned (`BoneMatrices`, `View`,
  `Primitive` and `ShadowDepthPass`, 27 also `$Globals`), 26 GPU scene: 22 with `View_PrimitiveSceneData` alone,
  their primitive IDs a per-instance `R32_UINT` at `ATTRIBUTE1` (slot 2), and 4 with `LocalVF` and the base pass's
  `ATTRIBUTE13` (slot 1). The other vertex inputs are the base pass's: positions in slot 0, bone indices and weights
  in slot 3, the first UVs at `ATTRIBUTE5` (slot 2).
- Each cascade binds a View of its own (elsewhere in the same upload buffer) with the base pass's
  `View_StateFrameIndex` (8777) and `View_PreViewTranslation`: our ViewKey is the same, so the cascades' draws are
  the main view's and are placed in its translated world.
- The same character in both: 111 of the 183 skinned shadow draws have a base pass draw with the same section and
  the same `Primitive` constant buffer (resource and offset), and with it the same `BoneMatrices` view and
  `LocalToWorld`. No shadow draw has a base pass Primitive with another section (the same LODs).
- Only in the shadow passes: 54 of the 113 characters' Primitive buffers (72 draws), 10.4-54.7 m from the camera,
  by their origin in the main view's clip space 51 outside the view, 2 behind the camera, 1 inside (hidden); and all
  26 props' primitive IDs there (22 sections, 14-49 m), 21 outside the view and 5 inside (no vertex shader draw of
  the base pass draws them: hidden, or drawn by the environment's mesh shaders).
- What the base pass draws and the cascades do not is its non-casters: 42 sections of casting characters (faces,
  eyes: 31,798 triangles), 18 characters of one 225-425 triangle mesh each (13.7-28.4 m) and its 18 props (the lamp
  posts and lanterns). Every character in view that casts at all is in the cascades.
- So the cascades hold every caster near enough to shadow the game's picture, in view and out of it; of the far
  cascade's characters about half are out of view (54 Primitive buffers to the 59 also in the base pass).
- Order: the cascades' lists run (11119) before the base pass's lists and the lighting (14481).

## The cruise ship's deck: two captures (2026-11-15)

Sessions 14 and 15 were on the cruise ship's deck (not a town square). The user took two captures there under
RenderDoc 1.47 (`..\captures\ff7r_frame7739.rdc` by the Midship Market and its crowd,
`ff7r_frame10115.rdc` on the upper deck with the yoga class and its mats), rendered at 1920 x 1080 (no DLSS under
RenderDoc). `tools/rdc_shadow_draws.py` over every draw, read with `tools/shadow_draws_report.py`:
- As in Kalm, every shadow draw's View has the base pass's frame index and translation (four View buffers at the
  market), and a character drawn in both passes has the same Primitive buffer, bones and LocalToWorld (171 of 171
  draws at the market, 183 of 183 on the upper deck). At the market a third viewport, 504 x 504 (115 draws), beside
  the two 2040 x 2040 cascades.
- At the market 116 of the 211 characters' Primitive buffers the shadow passes draw are not in the base pass, nor
  are 84 props' primitive IDs (98 instances): over half the casters near enough to cast are out of view. 52
  characters drawn only in the base pass, 37-84 m away (beyond the cascades), cast nothing in the game. On the upper
  deck, looking down, every caster is in view.
- The flat shapes on the ground (session 14's misses): the pixel history of the scene depth at four points on the
  yoga mats (`tools/rdc_pixel_history.py`) has their depth written by mesh-shader dispatches of another kind: one
  `IndirectDispatchMesh(1, 1, 1)` per mesh, binding `View_PrimitiveSceneData`, `MeshShaderParameters_Meshlets`,
  `MeshShaderParameters_UniqueVertexIndices`, `MeshShaderParameters_PrimitiveIndices`,
  `LocalVF_VertexFetch_PositionBuffer` and `MeshletIndicesSRV` (mesh shader 80541, depth only, in the prepass), and
  again in the base pass with seven targets and the UVs (80736): GPU scene meshes drawn by mesh shaders, neither the
  environment's chains nor a vertex shader draw. That is the draw kind the capture lacks. The dark panels and the
  planks around them are the environment's.

## Our sun shadows against the game's (2026-11-08, offline)

`tests/sun_shadow_test.cpp` on Kalm: one ray per pixel (`src/direct/sun_shadow.hlsl`) from the scene depth's surface, offset
2 cm + 0.2% of its distance from the camera along G-buffer A's normal and 1 cm toward the sun, against the game's
`.x` before the sun's draw. Our scene is groups 12-13 and the characters and props, so the game has shadows we lack
(442,110 pixels); what counts is where we shadow and the game does not.
- First run, every section casting: of 591,614 pixels we shadow, 2.50% are lit in the game. The rays' hits
  (`--detail`: instance, triangle, distance per pixel) put them on: sections the game does not cast with (4,137
  pixels: the lamp posts and shrine lanterns, then nothing else), a banner (record 141: 3 m of cloth 8 m up, one mesh;
  its shadow agrees on 71% and is offset on the rest, as cloth the game sways in its shaders while ours keeps the
  rest pose), hair cards casting solid (about 920 pixels: no masks for characters yet), Cloud's sword, and pixels
  next to the game's shadow edges.
- The game's sun shadows are blurred over several to tens of pixels (filtered, with temporal noise); ours are sharp,
  as the sun's 0.27 degree disk gives about a centimetre of penumbra per metre between occluder and receiver. A thin
  occluder's shadow (the Buster Sword's blade, hair spikes) crosses the game's 50% line in a dotted line.
- Where the game is fully lit with no shadow of its own within 6 pixels (418,373 pixels): we shadowed 0.63%, nearly
  all of it from the sections the game does not cast with. With them out of the sun's rays: 0.081% (339 pixels), of
  them 109 with the occluder closer than 10 cm, every one on a wall shrine's pilasters and pediment, which stand 10-20
  cm out from the wall: contact shadows the game's depth bias loses, not acne. Our offsets cause none here.
- With the casters' mask: 1.82% of our shadowed pixels lit in the game, 8,023 of those 10,645 in its blur band.
  Checks kept in the test: at least 99.8% lit where the game is fully lit away from its shadows, at most 2.5% of ours
  lit in the game, clean under GPU-based validation.
- Masked characters (built the same day): a section the game's shadow pass cuts out (its pixel shader reads
  `Material_Texture2D_5`; the add-on keeps that flag with the section), or since 2026-12-24 one whose own pixel shader
  reads it and discards ("Cut-out props", for the props too), gets, from the base pass draw, the mask's
  descriptor and its first UV channel (`ATTRIBUTE5`, `R16G16_FLOAT`, vertex buffer 2). Its mask is copied on the GPU
  through that descriptor into the mask pool as a 512 x 512 bit grid (bilinear at each cell's centre at the mip nearest
  512 across, kept at 0.5), once per section and again every 600 frames (the game streams finer mips in by replacing
  the texture; Kalm's NPC hair masks were 64 x 64 that frame); its triangles' UVs go to the UV soup and a mesh record
  makes the environment's alpha test (`alpha.hlsli`) work for it unchanged. Offline: all 23 of Kalm's masked casters,
  0 of 5.8 million cells differing from a decode of their BC4 mips (196,502 within 0.02 of a half left out); the depth
  check's "ours nearer" samples 42 -> 13.
- The hair still self-shadows where the game's is lit: on Cloud's head 172 pixels, rays from one strand hitting the
  next 0.1-3 cm away. G-buffer B (`captures/lightatten_f8775/gbuffer_14481/tex2320`, B8G8R8A8: alpha's low four bits
  the shading model) has default lit (1) almost everywhere, preintegrated skin (3, faces and arms, 6,768 pixels), hair
  (7, 5,873 pixels), cloth (8, Cloud's clothes) and eye (9). Hair is lit from every side, so a facing test is wrong
  there, and a start along the normal meets the next strand (what G-buffer A holds there: "Hair under our lights").
  Next: by shading model, hair
  offset toward the sun only (a few cm), and skin, foliage, hair and eyes traced also when facing away (offset to the
  sun's side), as the game lights their transmission from `.y` of the same texture.

**By shading model (2026-11-14).** What the game does with the texture, first (Kalm, `captures/lightatten_f8775`,
`captures/lighting_f8775/eid_14481/shader_Pixel.txt`):
- `.y` equals `.x` on every pixel of every shading model (2,073,600 pixels): this game's projections write one value
  to both. And the sun's pixel shader reads only `.x * .z`: it fades that with distance (`DistanceFadeMAD` 10,000 and
  -1.8e9: no fade nearer than 1.8 km), skips the lighting where it is 0, and otherwise branches on the shading model
  (1 default lit, 5 subsurface profile, 3 preintegrated skin, 9 eye, 7 hair, 8 cloth) with that one shadow value for
  all of each model's light. So there is no separate transmission shadow to compute: ours goes into `.x` (and `.y`,
  as the game's does), and only which pixels get a ray, and from where, depends on the model.
- Default lit facing away from the sun gets no light from it (its N.L is clamped; the sphere light's horizon term
  reaches only 0.0047 below 0), so 0 there is exact. Skin's wrap term and hair's lobes light past the terminator:
  of the 983 skin pixels facing away the game lights 699 (its shadow map's bias and blur); hair is lit from every
  side (5,873 pixels, 1.6% "facing away" by its normal).

`src/direct/sun_shadow.hlsl` reads G-buffer B: hair (7) starts its ray `HairBias` + 0.002 per cm of distance toward the
sun with no normal offset or facing test; skin (3), subsurface (2, 5) and eyes (9) are traced when facing away too,
with their normal offset (just past the terminator it carries the ray clear of the surface, as the game's bias does);
two-sided foliage (6, none in Kalm) facing away starts on its sun side. Against the game (`tests/sun_shadow_test.cpp`,
per shading model; agreement = lit/shadowed the same as the game's `.x`, our scene being part of Kalm's):

| | Before | Now (hair 8 cm) |
|---|---|---|
| Hair: agreement; ours shadowed, the game's lit | 89.24%; 281 | 93.38%; 35 |
| Skin: agreement; ours shadowed, the game's lit | 83.84%; 788 | 91.74%; 155 |
| Skin facing away lit (the game: 699 of 983) | 0 | 731, 633 of them where the game lights |
| Default lit, cloth | | unchanged |

Hair against its offset toward the sun: 0 cm 484 pixels shadowed where the game lights them, 1 cm 284, 3 cm 144, 6 cm
70, 8 cm 35, 10 cm 24; what is left at 3 cm hits other strands 0.2-4 cm past the start (Cloud's spikes are stacked
cards). 8 cm was the default until 2026-12-24, at the price of all the shade hair casts on itself ("Hair under our
lights": the strands on the way now dim the light instead). The skin pixels left are other sections' contact shadows
0.1-9 cm away (hair on the face, an arm), sharper than the game's blurred cascades. The test fails if hair's sunlight in
all is not within a quarter of the game's, or if fewer than 80% of the skin pixels facing away that the game lights are
lit.
Whole frame unchanged: 0.080% shadowed where the game is fully lit away from its shadows, 1.74% of ours lit in the
game; clean under GPU-based validation.

## The game's meshes wind their front faces counter-clockwise (2026-11-21, offline on Kalm)

Our instances had DXR's default facing (a front face is clockwise seen from the ray's start, in object space). The
probes tell inside geometry from outside by the faces their rays meet, and their first run on Kalm had only 13% of the
finest probes outside geometry and their light near nothing. `probes_test` then traced the camera's own ray to each
pixel's surface: of the 513,961 pixels where it meets our environment (what the camera sees is a surface's outside),
DXR's flag called none a front face, and every triangle's winding normal (cross(v1 - v0, v2 - v0) of the soup's
positions, turned by its instance) pointed away from the camera. No instance there mirrors (and DXR judges facing in
object space, so a mirroring transform would not change it). With TRIANGLE_FRONT_COUNTERCLOCKWISE on every instance of
ours (the environment's in `group_instances.hlsl`, the characters' and props' in `draw_geometry.hlsl`), the flag calls
100.0% of the environment's faces the camera sees fronts, and 97.0% of the characters' and props' (the rest thin parts
seen from behind). Nothing of ours culled by facing before, so only the probes' inside test changed.

## The scene depth's state at the light draws and at SampleGI (2026-11-22, Kalm's capture 8775)

Build 2's judgement of our scene's fit (src/geometry/scene_fit.cpp) is a compute pass reading the depth at the first of our
passes in a list. The scene depth (res2289, the base pass's depth target at 11450) is in DEPTH_READ |
NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE (its depth plane; the stencil plane in DEPTH_WRITE) at the first
local light 14287 and the sun's draw 14481, so compute may read it there; at SampleGI 14538 and the composite 14568
the depth target is in DEPTH_WRITE, and SampleGI reads its depth through its own input, which is what our pass there
judges with (the scratchpad's rdc_depth_states_at.py). The same read state holds at the shadows' projections before the
lights (capture 22745, events 12659 and 12667), where path tracing judges before it takes the first light from the game,
and the G-buffers are in ALL_SHADER_RESOURCE at every light draw there, so the body marks' compute pass may read them.

## The game's lights (2026-11-22, captures 8775, 7739 and 10115)

For the lamps (docs/plan.md, stage 5, "Lamps"). `tools/rdc_lights.py` reads each pipeline at its first event and
keeps those whose pixel shader declares `DeferredLightUniforms`, then every such draw's uniforms, and the passes that
read the view's light list (`ForwardLightData`); `captures/lights_f<frame>` (`lights.txt`, `lights.json`,
`pipelines.txt`, `forward.json`; the market's lights marked on its frame in `lights_marked.png`).
- Kalm (8775, day, the sun 70,000): 7 local lights, 5 point and 2 spot, 4-56 m from the camera, radius 6-10 m, colour
  0.7-8.7 million, source radius 10-25 cm, all unshadowed (a 1 x 1 attenuation texture). The view's light list
  (`ForwardLightData_NumLocalLights`, built at 5664 and 5671, read at 11214 before the volumetric fog's scattering
  history passes and by the translucent base pass) holds the same 7. Each light's volume is drawn into scene colour
  (`RadialVertexMain`: 1,296 indices a sphere, 2,376 a cone; 14287-14320), then the lights go into the translucency
  lighting volume's two cascades (13 four-index quads for the 7, a pixel shader with
  `DeferredLightUniforms_SourceTexture` in place of the attenuation texture). In daylight they are nothing beside the
  sun: 8.7 million over 200 cm squared is 218.
- The market (7739, sunset, the sun 9,842 3,592 1,030): 18 local lights, all inside the market 46-78 m from the camera
  behind its walls: 7 points (radius 1.55-2 m, source 7-12 cm), 9 small spots (radius 0.4-1.3 m), two large spots by
  The Hold's sign (radius 14 and 17 m), one of them shadowed: drawn after the sun (23776) with a full-size attenuation
  texture. 17 draws with one pixel shader, one (23528) with another permutation.
- The upper deck (10115, sunset): no local light (`NumLocalLights` 0), the sun alone.
- The uniforms, Square Enix's layout (112 bytes, b2 of the light's pixel shader): `DistanceFadeMAD`,
  `LightContextBitField` (int), `Position` (world, cm), `InvRadius`, `Color`, `Direction` (a spot's: toward the light,
  the shader takes dot(L, Direction)), `Tangent`, `SpotAngles` (x the outer cone's cosine, y 1 / (cos inner - cos
  outer); x = -2 a point light), `SourceRadius`, `SourceLength`, and reserved words; no falloff exponent (every light
  inverse square). Bit 0x20000 of the bit field: the draw multiplies by the attenuation texture (set on every radial
  draw in these frames, the 1 x 1 dummy bound when unshadowed; the view's list has the same words without it; not on
  every lamp of 9367: "The game's light shaders" below).
  They come from an 8 MB `D3D12_HEAP_TYPE_UPLOAD` ring in `GENERIC_READ` (8775's res108891; the View's ring res109877
  and the light list's res70466 likewise). Unreal writes a uniform buffer when it creates it, before any draw that
  binds it is recorded, so the CPU can read a light at its draw.
- The view's light list (`ForwardLightData_ForwardLocalLightBuffer`, the same lights): 12 float4 a light (192 bytes):
  position and inverse radius; colour and 0; direction and the bit field; spot angles; tangent; source radius and
  length; 0 0 0 1; NaN 0 0 0; then an identity matrix.
- What a light gives a surface (the radial light's pixel shader decompiled: 8775's shader 3996, the market's 3990).
  With d the distance to the light in cm: window = saturate(1 - (d^2 / r^2)^2)^2, and 0 inside the source sphere
  (d < `SourceRadius`); spot = saturate((dot(L, Direction) - x) y)^2 (1 for a point light); falloff = 1 / max(1, d^2);
  N.L wrapped over the source sphere's horizon (sin^2 a = `SourceRadius`^2 / d^2; where sin a > N.L, (max(N.L, -sin a)
  + sin a)^2 / (4 sin a)). The diffuse is the diffuse colour x (1 - the specular's mean energy) x N.L / pi x falloff,
  the whole BRDF then x window x spot x `Color`, x the attenuation texture's .x .z where bit 0x20000 is set, and an
  8-step screen-space contact shadow when enabled. So a lamp's irradiance is `Color` x window x spot x N.L / max(1, d^2),
  in the units of the sun's colour (absolute; scene colour is x `View_PreExposure`).
- What glows: the environment's base pass pixel shaders (98739763, bb732bbe and 9fd1c2df, in both captures) write
  zero to scene colour: no environment material glows. Before the market's lighting (scene colour after 23437,
  `captures/emissive_f7739`) 0.14% of the pixels hold light, at most 1.0 pre-exposed (`View_PreExposure` 0.00069:
  about 1,450 absolute, the radiance of a sunlit white wall): the string lights' bulbs, the truss's spotlight lens and a
  few lamps, all drawn by props. The probes' rays see the environment alone (`kStatic`), so nothing that glows can
  light anything through them yet.
- Session 38's look under the deck's roof (`captures/session38/look-chairs`, the game's light): the ceiling's grid
  panels glow and the deck round them is near black. What those panels are (props or not, how bright) and The Hold's
  lights (session 41: ours 0.193 PQ against the game's 0.226 there) need captures of those places.

## The game's light shaders (2026-12-07, captures 9367, 8760 and 8775)

- Transcribed from 9367's DXIL (5101 the lamps, 165072 the lamps with a light texture, 165067 the sun) into
  `tools/direct_light.py` (numpy) and `src/direct/direct_light.hlsli`; each gives the game's own light draws back. The game's
  light over ours at the median pixel (default lit): 9367's 127 lamps before the sun 0.9993 (0.9975 and 1.0000 at the
  25th and 75th percentiles), its 5 shadowed lamps through their own attenuation 0.9996, the bar's 255 lamps 0.9991,
  Kalm's 7 0.996 and Kalm's sun 0.9996; skin, hair and cloth within 0.5% wherever they have pixels. The HLSL is the
  numpy's within 0.009% at the 99th percentile pixel.
- Unreal 4.26's deferred light as Square Enix changed it. The shading model is G-buffer B's alpha & 15: 1 default lit
  and 5 subsurface profile (the same code, 5's diffuse white), 3 skin (two GGX lobes of roughness 0.577 and 1 x G-buffer
  B's blue mixed 0.85, F0 0.0465), 9 eye (a cornea of F0 0.0387 over a refracted iris with a caustic, G-buffer E's
  normal, an 8-step contact shadow through the closest HZB), 7 hair (an anisotropic GGX lobe, a transmission and a
  scattering lobe), 8 cloth (a sheen lobe, roughness at least 0.5). Every other id takes no light from these shaders.
- Default lit beyond stock: F90 = min(1, 50 x mean F0); a thin-film table (by V.H and G-buffer D's red); a
  multiple-scattering factor on the specular from a fit of GGX's albedo taken at N.L, the diffuse x (1 - the specular's
  mean albedo); G-buffer D's blue a part of the diffuse lit from every direction (/ 4 pi, no N.L). SphereMaxNoH has no
  Newton step; the falloff is 1 / max(1, d^2).
- The AO's micro-shadows: the screen-space AO and G-buffer C's alpha combined, then min()'d with the shadow, one term
  for the specular and one for the diffuse. Without them (the first pass, stock Unreal 4.26) 9367's median was 0.85.
- Only bit 0x20000 of LightContextBitField is read: the shadow is the attenuation's .x x .z, the light skipped where it
  is 0. On 9367 13 of the 127 lamps before the sun set it and bind the white 1 x 1 dummy, the 5 after the sun set it
  with their shadow maps. The sun: its direction, no falloff on its light, its shadow lerp(.x x .z, 1, fade^2) by
  distance; G-buffer B's bit 5 picks View_LightModifierDirectionalLight and the fog contexts scale it ("The
  sun's dimmers"). 165072's light texture is a lat-long image in the light's (Direction, Tangent) frame (64 x 64 BC6H, 0-1,
  varying with latitude only) that multiplies the colour. SpotAngles.zw, SourceLength and the reserved words are never
  read; the wetness (G-buffer E's alpha) is off in every capture.
- Two traps for offline checks. state.txt prints constants to 6 digits (9367's PreViewTranslation 1946.71 for
  1946.7146, Kalm's to 0.05 cm), which moved a 75 cm lamp's light by 0.4% at grazing pixels: direct_light.py reads them
  from the dumped buffers at the shader's packoffset. And the GPU's sRGB decode of G-buffer C is not the formula's, up
  to 0.5% apart at some bytes (0.3% at 55); the game reads through it, so `local_shadow_test --direct` measures it and
  the numpy takes it for the HLSL check.

## NVIDIA's Ray Reconstruction guide against our inputs (2026-11-27)

The user asked whether Ray Reconstruction is not built to take the noise and the history itself, and to make sure we
use it as intended. NVIDIA's "DLSS-RR Integration Guide" (SDK 310.9.1, August 2026; a copy in FF7RebirthMods'
`third_party/dlss/doc`, git-ignored, NVIDIA's licence) read whole. What it asks, in our words, and where we stand:
- **RR is the denoiser.** It calls itself a one-pass denoiser that most of the time lets the other denoising passes be
  turned off, and its input colour "the noisy ray traced input". Ours is not: the reflections keep 48-96 frames of
  history a pixel and a spatial filter, the screen probes a temporal filter, so RR is given a signal already averaged.
- **Independent samples (its section 3.5).** RR assumes each pixel's samples independent of its neighbours' and of
  its own last frames', and lists what breaks that: checkerboard rendering, correlated hashes, screen-space dithering,
  one sampling pattern shared across the screen; blue noise only with a long period. Ours break it three ways: the
  reflections trace at a rate by roughness in a checkerboard and 2 x 2 and 2 x 4 turns (checkerboard is named), their
  histories carry one sample for tens of frames (a firefly lives that long and reads as picture), and the screen
  probes light every pixel of a 16 x 16 tile from one probe's rays (neighbours correlated: the slow blotches). The AO's
  rays follow the R2 sequence over frames (correlated by design; to check). Our hash (lowbias32) is of the kind it
  recommends.
- **Better samples, not filters.** It recommends lowering the input's noise with ReSTIR DI and GI, especially in hard
  lighting (our rooms), with the temporal reuse randomized and permutation sampling so that RR still sees independent
  samples.
- **Reflections need the specular hit distance** (or specular motion vectors): the world distance from the primary
  surface to the reflection ray's hit, FP16, 65504 at the sky, with the world-to-view and view-to-clip matrices, world
  normals and depth. NPC Motion gives RR neither (it has the matrices, normals and depth).
- **Guides noise-free and as specified.** NPC Motion's already are (docs/ray-reconstruction.md there): diffuse albedo =
  base colour x (1 - metallic), specular albedo by the guide's appendix function (EnvBRDFApprox2), world normals with
  the linear roughness packed in .w, the sky's defaults, at least 32 jitter phases (`JitterPhases=32`), preset F.
- **Its debug overlay** (the development DLL: Ctrl+Alt+F12 cycles the inputs, hit distance among them) is how an
  integration checks its guides; the SDK's dev DLL is not in our copies (only the release one), and NPC Motion has its
  own guide views.
So the inputs, not RR, are where the noise indoors stays: what RR is given must be every pixel's own fresh sample each
frame (better ones where light is hard: ReSTIR), with the hit distance for reflections, and no history or filter of
ours in front of it. docs/plan.md, stage 6, "Ray Reconstruction, fed as it is built to be", takes this up.
Both guides at the SDK we build against (310.9.16: the RR guide byte for byte the 310.9.1 copy above, and the DLSS
Programming Guide it refers to, March 2026) are fetched with the SDK by FF7RebirthMods' `tools/fetch_dlss_sdk.ps1`
into `third_party/dlss/doc`. The programming guide's sections the RR guide sends to (motion vectors, jitter, depth,
the mip bias, scene transitions, biasing the current frame) are the game's own DLSS integration, which NPC Motion
passes on (its InReset, jitter, motion vector scales); its current-frame bias mask is marked not for the latest
models. Nothing there changes the above.

## A frame with no world in it: a Queen's Blood match (2026-12-08)

The user's note: "Our lighting flickers in and out during Queen's blood." What a match's frames are, and what went
wrong in each way:
- **No environment for minutes, the lighting goes on.** The game stops drawing the world but keeps its light draws.
  Our scenes placed the environment by the address of the base pass's `$Globals` (`MassiveEnvironmentOrigin`, its
  first row): single-frame memory, written over once the world is not drawn, so the scenery landed anywhere, in some
  frames in front of the camera, and the whole frame flickered between our lighting and the game's. Now the origin is
  read on the CPU at the base pass (`AtBaseDispatch`), and a scene holds the environment only while the game draws it
  (`kEnvironmentPresents`).
- **One command list a frame.** The game records a pass of fewer than 64 draws in the list it is in; a match's
  characters, props and lighting are one list, so its draws were not yet kept when its light draw built the scene.
  `KeepDraws(at_light)` stages the list's own draws of that view at the light draw.
- **Mesh pass surveys replayed too late (a GPU fault).** The game fills a view's work lists, counts and offsets with
  compute dispatches, a frame's shadow batches all into the same buffers (8775: twelve fills of one work list).
  Replayed at the list's close, an earlier batch's tables were read with the last batch's work list and the GPU
  faulted on what its entries named (lists of 8 and 18 shadow batches). `ReplayKept` now runs before any compute
  dispatch of the game's in a list with kept mesh dispatches; `gpu_crash`'s markers name the step.
- **The exit "crash".** Every exit of a session that had written a check image was recorded as the game crashing in
  our add-on (0xc0000409 in abort, 2026-12-04 to 2026-12-09): at the process's end Windows has ended our thread, the
  `std::thread` reached its destructor attached. `Abandon` detaches it (`../common/background.hpp` likewise).

## A camera ray as the game shows along it (2026-12-09)

The user's note: "It happens while just being in the world too." The fit judgement (`scene_fit.hlsl`: a 64 x 36 grid
of camera rays against the scene depth) leaves a frame to the game's lighting when our scene has too much nearer than
the game shows (15% of the points); our histories begin again afterwards, so one such frame is a flash and a moment of
sparkle. Nearer than the scene depth our scene may rightly hold what the game does not show, and each of these was
judged a fault of ours until this session (`scene_rays.hlsli`, `TraceSceneAsSeen`; its users: the fit, the depth
check's "as seen" count, `TraceCameraTo`):
- **The game's near plane, 10 cm in play** (`Unproject(0, 1)`: reverse Z, device depth 1). Its rasterizer clips what
  is nearer; our rays started at 1 cm. On a run through the ship's hall the camera brushes a palm's fronds (group
  `28946a0a3d846081`'s instance 60): for one frame 1,722 of 2,238 points met a frond 4-10 cm from the camera where
  the game shows 3.6-7.8 m, twice within 80 ms, in every run of the route. The ray now starts at the near plane.
- **Cut-out surfaces.** Our cut-outs are a 1-bit mask of at most 512 x 512 over the decoded mesh, not the game's to
  the texel: in the frames before those drops (the palm 0.3-2 m away) 187-271 of ~2,240 points were nearer, every one
  on a cut-out surface, none on an opaque front. Nearer than the scene depth a cut-out surface is passed from either
  side, however many.
- **Faces the rasterizer culls** (one-sided back faces, up to `kCulledFaces` = 8) and **characters and props** (the
  game fades or hides what stands around its camera: on the ship's deck the camera swung into a parasol's canopy,
  which the game stops showing while it goes on drawing it; our rays met it on 93% of the view and the frame stayed
  with the game's light for as long as the camera stood there).
What stays in the way is an opaque front face of the environment beyond the near plane: scenery of another place.
In game after the change: the route's two runs judged to fit 2,698 and 2,710 times, not to 0 (before: one or two
drops a run). At a drop the manager now writes one note ("The view of frame N stopped fitting ... R rows name
instance I (group G's K, drawn where ours fit / never drawn ...), met X cm from the camera where the game shows Y
cm"): read it first; this cause took three test builds to find without it. Test: `fit_seen`.

## The subsurface pass and Ray Reconstruction (2026-12-09, capture 8760)

The user's note: "Noisy on people's skin, more so on camera cuts but even just normally too."
- **The pass** (8760: the setup 36221 and two blurs 36238, 36246 at half resolution, compute; the recombine draw
  36259) reads the scene colour as the lights left it, where subsurface pixels (shading models 3, 5 and 9 in G-buffer
  B's alpha) hold their diffuse light without the base colour and its luminance in alpha, and writes
  `(D + w tint (blurred - D)) base + S`, D = f rgb the diffuse light, S = (1 - f) rgb the specular, f = alpha /
  luminance(rgb); every other pixel is copied. Checked on 8760's draw: within 0.2% on nine pixels in ten (the rest:
  the blur's fade by depth).
- **Why skin was noisy.** The pass comes before Ray Reconstruction. Our traced light is one sample's noise a pixel,
  which RR takes out; blurred at half resolution it reaches RR as soft blotches a few pixels wide, which it cannot
  tell from the picture without many frames of history, and a cut's first frames have none. Filmed at a cut made on
  demand (the blotch on Cloud's skin: the RMS of a 9 x 9 mean's difference from the settled picture, PQ x 1000, in
  the cut's frame and the three after): 2.41, 1.59, 0.66, 0.39 with the build the user played, the game's own
  lighting 0.44, 0.29, 0.24, 0.19; for the skin's brightness (ours is the brighter there) 36-39 thousandths of its
  level at the cut against the game's 8.7.
- **What we do.** (1) RR's subsurface guide (NVIDIA's guide, 3.4.12): luminance(colour after the pass - before),
  made right after the recombine draw on the draw's own descriptors (`src/sss_guide.*`) and handed to NPC Motion
  (`../common/links.hpp`; its `RayReconstructionSubsurfaceGuide`). (2) Subsurface pixels take twice the rays from
  quality 1 (8 for 4; 0.06 ms here), eight times in a cut's first frame and four in its second
  (`probes::SubsurfaceRaysShift`). (3) A pixel's rays, and every aligned 2 x 2, 4 x 4, ... block's together, are
  one net (`surface_rays.hlsli`; Ahmed and Wonka 2020): the blur averages neighbours that do not draw alike.
  After, all three: 0.66, 0.44, 0.27, 0.20; for its brightness 10.4, 7.1, 4.3, 3.2 thousandths against the game's
  8.7, 6.4, 5.6, 5.6; settled 0.11-0.15 against 0.11-0.16. Each part at the cut's frame: the guide alone 2.41 ->
  1.53, with the net 1.17, eight rays 1.04, 32 in the cut's first frame 0.66 (RR's answer to a first frame's noise
  is not linear in it; offline skin's noise a pixel falls as 1/N with the net: sd/mean 0.20, 0.11, 0.058, 0.032 at
  4, 8, 16, 32 rays on 8760).
- **Tools:** `tools/cut_noise.py` and `tools/still_noise.py` (films; a cut on demand is the capture toggle
  `cut=N`), the `sss_guide` test, `probes_test --rr-frames`' `--pt-since-cut` and `--rr-cut-at`
  (`docs/rr-offline.md`).

## What the game blurs before the upscaler (2026-12-29)

Traced in `ff7r_frame20426.rdc` (Chapter 12's cabin) and seen in the running game (Chapter 10's cockpit: a motion blur
in 5275 of 5601 frames, a depth of field in 330). In this order, at the render size, before DLSS's input:

- **Depth of field** (a cutscene's): a compute pass on the RGBA16F scene colour (dispatch 8124).
- **Motion blur**, Unreal's: the velocities flattened (dispatch 8206: VelocityFlat, RGBA16F, a render pixel: x the
  motion's length, y its angle, z the depth) and gathered in tiles of 16 pixels (8213: VelocityTile, RGBA16F: xy the
  shortest motion, zw the longest), then two draws (8225, 8232) into an R11G11B10_FLOAT, the upscaler's input. Their
  `$Globals` is 368 bytes: the extents and corners of the colour, the flat and the tile texture at 0, 112 and 224, the
  colour's places to the velocity's at 336, and `MotionBlurContext` at 352 = (half the render width, the same, 0, the
  pass). x turns a velocity into render pixels, y times 0.036 is the longest length the weights know. Four samples a
  side in each pass, at random places of their steps; the first pass's steps are 0.0125 of the motion, the second's
  0.1125. A motion under half a pixel changes nothing; where the tile's longest is under 1.4 times its shortest the
  samples are a plain mean; else depth and speed weigh them.
- **Hair Fix's soft edges** are in the RGBA16F colour before both.

*What it did to our light.* One sample's noise, blurred, is streaks (along the motion) and soft spots (depth of field)
which Ray Reconstruction keeps as picture. Unreal itself blurs after its upscaler. *What we do:* the motion blur after
Ray Reconstruction (`src/motion_blur.*`), the depth of field before it with RR's guide (`src/blur_guide.*`);
`../../NpcMotion/docs/ray-reconstruction.md`, "The blur guide" and "The motion blur after it". Ours is held to the
game's own two shaders on made-up scenes (`motion_blur_test --game`): 8 to 13% of the blur's change apart, their
samples' grain; from the true mean along an even motion 0.2%, the game's 3.1%. 0.8 to 0.95 ms at 4K with everything
moving, 0.3 ms with nothing.

*Where it is not the game's.* The game weighs a pixel's samples by its motion over the longest one near it and gives the
rest to the pixel itself: what moves at a third of that stays two thirds sharp, and its short pass, cut to a third too,
does not reach from one sample of the long one to the next. Under the game's grain nobody sees it; without the grain it
was fine lines, 4 pixels apart, in Cloud's hair as he turned (seen 2026-12-29 at full size, after I had called it
invisible), and the game's choice of a tile by dice was a hatching. Ours blurs each surface over its own motion, in two
layers (what passes over the pixel, and its own surface with what that uncovers), and turns evenly from tile to tile.
Against things drawn at 128 moments of the frame (`motion_blur_test`, `AgainstTruth`): hair at two speeds 3.8% from the
true mean (the game's weights 7.9%), a slow surface beside a fast one 2.2% (9.3%), a turning disc 1.2% (5.8%); from one
pixel to the next 0.6 to 1.1% (1.7 to 3.6%). In the plane again (40 pictures of both
modes scored, the fastest moments looked at in full size): his turn, Yuffie's arm and hair and the sword passing the
camera have neither lines nor hatching. Left: a surface is blurred along the longest motion's direction near it, not its
own (VelocityFlat's y has that).

## Camera cuts (2026-12-09)

`View_CameraCut` (a float at 2812 of the View; `view_layout.h`) is not 0 in the first frame after a cut, read on the
CPU at SampleGI's dispatch. It does not tell of every cut: none at the load into the world. So a cut's first frame is
also one whose camera jumped (`CameraJumped`: more than 250 cm, more than 45 degrees, more than 100 cm with 15
degrees, or the projection's scale by more than 12%); a fast flick of the mouse can pass for one, at no harm. The
game's reset of its DLSS, which is RR's, is known only after the frame (NPC Motion's `FF7NM_InCameraCut`): a frame
that follows one unseen counts as a cut's second. `FramesSinceCut` gives the count to the subsurface rays, the lamps
(`KeptList::NewView`) and the reflections' hold (`fresh`); the log counts each kind ("Camera cuts' first frames").

## Characters' glossy parts while they move: the hold (2026-12-09)

The user's note: "Some sparkly noise on Cloud's sword."
- **Cause.** Path tracing traces the characters' glossy and metal parts all the way (`path_indirect.hlsl`,
  PathIndirectSpec) at SampleGI's dispatch, where the game's motion vectors are not bound yet. That is build 56's
  form: rare bright rays, which RR averages over its history on a part that holds still and cannot on one whose
  reflection turns every frame (session 89's crumpled foil). Builds 57-59 cured it in the RR form (HeldMotion); the
  path-traced form had lost that. The light is long-tailed (the ship's hall, the log's "Glossy light" line): 37% of
  it in rays over 4 times their mean, 20% over 16 times, 7% over 64 times.
- **The hold** (`reflections.hlsl`, ReflectHold; at the composite's dispatch before the resolve, where the motion
  vectors are bound): where PathIndirectSpec marked a character's glossy pixel, the part's own motion blends the
  pixel's sample into a mean kept for its surface, over the neighbours on that surface (9 x 9, then every other one
  of 17 x 17) and over 16 frames, carried where the surface goes; from a hold of 0.5 the hit distance is 0, so RR
  follows the part's own motion vectors. Not the cascades' light as in the RR form: a cosine-wide average is not the
  lobe's, and at the bar it made Cloud's metal 2.4 times as bright as traced the moment he ran.
- **Two things a mean needs here.** (1) A bound on the rare rays: a frame's three brightest count up to 8 times the
  mean kept times the square root of the rays in it; in the hall that costs 2.4% of the light (3.7% at half the
  bound). A first bound at 4 times the neighbours' mean took a window's light off the blade (held squares dark
  beside traced ones). (2) A step with the light's level: 16 frames trail a light that changes within them (a blade
  turned to a window was grey beside white traced squares for eight frames), so where the neighbours' mean without
  the three brightest leaves the one kept by more than a quarter and three times its noise, the mean kept steps by
  the difference, the same share up and down in light (a step by the ratio overshot on the way up and lost 3% of
  the light running).
- **How it was measured.** The paired squares film (`pt_debug` 4096 / 8192: the hold shown on every other 128 pixel
  square, so every frame holds both forms on the same part in the same light; `tools/film.py --squares`), and the
  light ledger (`GlossyMotionLog=1`: the means kept against the light traced; `tools/glossy_light.py`), both on
  the first route after a game start. A film says nothing about light lost, a ledger nothing about lag: both.
- **Results.** Offline (8760, RR's history reset every 2 frames, the stand-in for a part in motion): the metal's
  grain 0.010 against 0.038 traced, blotches 0.008 against 0.029, specks 0.016% of pixels against 0.23%, the mean
  0.0280 against 0.0283. In game (the hall, four runs and turns of 65 degrees a second, 1,536 frames, 25,600 marked
  pixels a frame): the means hold 0.990 of the traced light, 0.91-1.10 in each second (64 frames), standing 1.018;
  over the film's whole box specks over 0.05 PQ 1.137 a frame per 10,000 pixels held against 1.251 traced
  (+0.114 +- 0.028), the grain +0.00029 +- 0.00003 PQ less; no grey squares beside white ones in a turn's first
  0.75 s. The resolve pass 0.21 ms without the hold, 0.27 ms with it (offline).
- **Left.** Through a fast turn the reflection on the blade trails by the mean's quarter second: 0.9-1.8 s into
  the turn the film's held squares are smooth at a level between their traced neighbours' (one frame: 8.3-11.1
  nits held, 2.5-12.7 traced along the blade) while the second's ledger line reads 0.92. In play there are no
  squares to show it, only a softer, later reflection. The lever is a shorter mean where the light changes fast
  (kHeldShare), at the price of the patches that 16 frames average away (0.028 of the light in patches with the
  neighbours alone, 0.006 with the frames too).
- **Session 112: the share by the light's trend** (`HeldShare`): the neighbours' departure from the mean of them kept,
  over about the last four frames and in units of their noise, raises a frame's share from 1/16 to as much as 1/4.
  The hall's route (three runs an arm, the hold on either colour of squares): the held squares' light over the traced
  ones' 0.980-1.013 a step against 0.936-1.075 with the share fixed, specks and grain alike. The ledger's slow part
  through a turn barely moved (0.092 against 0.099): most of it is the rare bright rays the mean bounds, which the
  ledger's traced light holds and the mean is meant to leave out.

## Lamps that come into view (2026-12-09)

The user's note: "Lighting noticeably pops in as I run around." A lamp new to our list came in over `fade_seconds`
(build 47, against a pop where the game's draw distance switches one on). But most new lamps are not switched on:
the view turned to them, and what they light should come into the picture lit. The first look down the ship's hall
brought 214 lamps, and the hall's light with them, in over a second. The game draws a lamp while its own bound of it
meets the view (for a spot the engine's stock sphere half-way down the cone); ours shrunk by half (`sure_share`) lies
within that whatever the cone, so a lamp "surely in view" is one the game draws if it is on. Two rules by it
(`lamps.hpp`): a new lamp that was not surely in the last update's view is there at once; a kept lamp the game does
not draw has gone only if it is surely in view (before, a lamp at the picture's edge that the game had culled was
dropped and came in anew at the next look). A new view (a cut) brings every lamp at once. Judged in films by each
tile's luminance against the settled picture (`tools/tile_ratio.py`, with the game's own lighting as the control: its
exposure adapts over the same second): tiles under 0.8 of their final light 0.1 s into the look, 13.3% before, 7.5%
after. Test: `lamps`.

## Frame-time spikes while running (2026-12-09)

The user's note: "Frame time spikes when running around." The log's "Frame spikes" line (`frame_spikes.hpp`) counts
the presents later than 1.6 times the median of the 31 before them and 3 ms more, each with our work in that frame;
`tools/spike_lines.py` prints a run's lines as a table. Time them with an unfilmed run on the user's own ini: a film
slows the game and writes to the disk, and the log's timestamps do not show a blocked write. Two causes were ours:
- **Log lines and settings writes from render callbacks.** ReShade writes each line through to the disk before
  `reshade::log::message` returns: 0.1 ms on an idle disk, 5-15 ms while the game streams (two "A lamp" lines 21 ms
  in one SampleGI callback; the `LastSky` settings write 6 ms). Now posted to a background thread
  (`../common/background.hpp`, `../docs/one-addon.md` step 4; `../tools/check_contracts.py` forbids direct writes).
- **A new pipeline's shaders.** Each question to dxcompiler's reflection parses the container (0.7 ms on average, up
  to 2 ms), two or three a new character's pipeline in our callback (2.3 ms each; NPC Motion's three on top), and
  the game makes them in bursts as people come into view: 28 in ten seconds, 14 of them in one frame (33.4 ms of a
  48.4 ms present). An answer depends on the container's bytes alone, and the game makes many pipelines of one shader:
  answers and name searches are now remembered by the container's own digest, and a callback's questions about a new
  shader share one parse (`../common/dxc.hpp`). The same route after: 66 pipelines 11 ms in all (16 parses), against
  98 ms. Left as it is: the first sight of a shader, one parse and a search a name (0.03 ms each, eight passes over
  the container). The line's "most in one present" shows what that still comes to: 8 pipelines of shaders not seen
  before in one present, 7.8 ms in our callback (7.3 ms of it parses), and that present was not late. If it ever
  is: the answers kept on disk by digest between sessions, or the draw pipelines' layouts read on another thread.
What remained on the route then was two or three late presents of 2,700 (27-62 ms) "with nothing of ours in them".
They were not the game's own to live with, and not all of them without us. A sampling of the game's threads' stacks
in those frames (`../tools/native/cpu_sampler.cpp --watch`, `../tools/cpu_tools/cpu_hitches.py --waits`) named two causes, and the
Streaming Fix part ends both (`../StreamingFix/docs/recon.md` has the evidence and the engine's code):
- **Running into a new area:** the engine keeps 5 of its 4 MB upload pages and creates the rest again at every burst
  of streaming, about 90 a route, each a wait of 2-4 ms under a lock the RHI thread needs (`UploadPagesKept=64`).
- **A turn of the camera:** another add-on's log line is written through to the disk inside a root signature's
  creation, under the engine's root-signature lock, 13-32 ms while the game streams; our own lines, written by the
  background thread, go to the same file and made that wait longer (5-15 ms without our add-on). `CachedLog=1`
  sends ReShade's log through Windows' file cache while the part is loaded.
The route (`../tools/route_ab.py`, three runs each by turns, median frame 18.5 ms): slowest frame 54.2, 40.1, 28.4 ms
as the game and ReShade are, 27.9, 29.4, 29.9 ms with both; time in frames 10 ms or more over the median 162, 81,
10 ms against 0, 21, 12 ms. Left: a frame of 29-31 ms at the end of the route's first turn in most runs (new root
signatures and pipelines created, not read further), and our 210 "A lamp" lines a route, which cost nothing while
the log is cached and would lengthen another add-on's write where it is not (since session 112 only with `LampLog=1`).
Session 112, the ship's hall, three runs an arm by turns with and without the glow lights, the CPU sampler on and each
window's slowest present logged with our work in it: the frames 10 ms or more over the median after the route's first
seconds came at the same places in both arms (12.5, 17.0 and 23.7 s in; four with the glow lights, eight without:
the three of six with them and none without before were chance). They are CPU-bound (CPU busy 30-33 ms, the GPU 17-18
ms) and the game's: its game thread runs 20-25 ms of its frame against 9.6-9.9 in an ordinary one, waiting on its
task graph and running the game's own tasks meanwhile, four of which run only in these frames (in `ff7rebirth_.exe`
at 0xb38974 and 0xdb5f76 4-11 ms a slow frame, 0xf8ed6e 4-9, 0xbd6648 3-4, none in an ordinary frame:
`../tools/cpu_tools/cpu_hitches.py --game "thread #0"` on the three runs with such frames), while the render and RHI threads
wait for it; our callbacks in them are at their window's mean or 1.2 ms over it.
Our callbacks at the game's new pipelines (session 112) run where the game makes them, on its task-graph threads
(`TaskGraphThreadNP 0-9` in the sampler's stacks, never the render or RHI thread), and their time was dxcompiler's:
a game start's windows held about 155 parses (155 ms) and 1,750 name searches (28 ms), one present at the loading's end 124
ms of them (76 pipelines made, 56 ms parsing), and the route 15 parses and about 205 searches, 10-20 ms in all and up
to 16 ms in one present at the first turn (8-13 pipelines). The first turn's 37-53 ms frame is not theirs: its threads
wait on the driver building the game's pipelines (its shader cache's lock: `nvwgf2umx` sleeping in a function of its
disk cache on the game thread), dxcompiler 0.06 ms of it. The answers depend on a shader's bytes alone, so they are now
kept from one start to the next (`../common/dxc.hpp`, `KeepAnswers`: `FF7RebirthMods\cache\shader-answers.bin`,
2,171 answers and 81 KB after the hall's route, read in 0.4 ms): four runs an arm by turns (`../tools/route_ab.py
--arm kept --arm fresh:noanswers`), every run the same 60-61 pipelines in the route, the kept runs parsed nothing and
searched 0-5 names, at most 0.07-0.09 ms of our callbacks in a present against 7.6-16.4 ms. Frame times alike within
the runs' spread (median 19.45 ms both; stalls of 10 ms or more 0-23 ms a run kept, 18-65 fresh, three runs against
five: not told apart).
What the game's four functions are (session 112: `ff7rebirth_.exe` read with capstone, the sampler's stacks with
`../tools/cpu_tools/cpu_hitches.py --under RVA`). They are one chain on the game thread: a tick of the game's (`b38904`) hands the
frame's time to managers of its field; one (`b38bf8`, returning at 0xb38974, to `db5cac`) takes one to three items a
tick from a pending set (three, one where a flag at +0xa62 of a game object is set), looks up
`EndNavSwitchingVolume`, `EndFieldActionNavLinkActor` and `EndEnvironmentStaticMeshActor` ("/Script/EndGame"), and
for a nav switching volume runs `f8ecc0` (returning at 0xdb5f76): for each of the volume's categories (a byte array)
seven queries through a virtual call (returning at 0xf8ed6e) into an array, each result handled. Below the query, the
time is a loop-heavy chain without strings (`f8fac8`, `f8fe94`, `f8ff74`, `f9024c`, then `bd61dc` at 0xbd6648 with
`bd7b3c` and `bda51c`, the last with 18 loops and two callbacks): geometry of the game's own, not Detour's navmesh
tiles (no 'DNAV'). No engine setting governs it: the game counts items a tick, not time. Three runs of the hall's route
on the build of 2026-12-11 (`../tools/route_ab.py --watch cpu`): frames 12 ms or more over the median 1, 3 and 0 a
run (8 ms or more: 4, 5, 2); the nav work in one run, three frames of 17-21 ms of the game's own work on its game
thread (4.6 ms in an ordinary frame); the first turn's pipelines in one, a frame of 33 ms (the game's pipelines through
ReShade to the driver 6.9 ms, the game thread asleep in the driver's disk cache). The engine's pipeline cache is on and
starts paused (`r.ShaderPipelineCache.StartupMode=0`: the game resumes it), and SCSKiller warms the driver's cache from
its recording: nothing of ours or of the engine's settings to change. Left as the game's.

## The bake's extra light indoors (2026-12-09, capture 9367)

Indoors the bake (B, SampleGI's u1) is about three times the reference, 1.2x where the reference is brightest and
6x where it is darkest: our light plus a near-constant floor (in the market, 7739, it about matches ours; November's
work is in `archive/plan-stages-0-6.md` from "THE LAMPS OFF SCREEN"). The game draws most lamps without a shadow
(in 9367 all but 5 of those drawn; 1,484 of the 1,776 lights in the ship's light level cast none), so the
developers' bake might have let them light through what stands in their way. Not to any weight: with no shadow ray
to a lamp (an `#if` round `LampsOverPi`'s ray in a `kGiPaths` variant, not kept), `tools/run_f9367.sh --day-lamps
captures/lights_f9367_all --sky 944 556 473 --bake` (448 lamps: those drawn and those within 40 m not) gives the
bake over the reference per 64 px tile 1.72x, 3.40x and 6.25x at the 10th, 50th and 90th percentiles and 2.94x in
the sums, against 1.77x, 3.59x, 6.73x and 3.07x with the shadows (November's 1.75x, 3.59x, 6.71x and 3.06x). The
lamps unshadowed add 4-6% to the reference: most reach a metre or two (1,232 of the 1,686 radii the ship's light
levels give are 150 cm or less), so little stands between a lamp and what it lights. Left, none tested: what glows
(the bulbs, the lanterns' glass, the bar's strip: on screen 5.7x every lamp's light) baked as light, which the
tests' reference leaves out and our path tracing takes at a hit (`PathEmissiveCap`, build 37's sections); more
bounce in the developers' bake (brighter surfaces or more bounces: indoors nearly all the light has bounced,
outdoors the sky's dominates); outside light carried in by the bake's coarse probes; an ambient level a room (art
direction).
The glow, tested the same day: `--glow --emissive captures/lampunits_f9367/target_21783_before.bin` gives the
reference the characters' and props' emitted radiance as build 37 learns it from the pre-lamp SceneColor where a
path's ray meets one (`path_trace.hlsli`, PATH_GLOW; the path goes on as if the prop were not there). The bake over
the reference falls to 1.42x, 2.21x and 5.27x, 2.20x in the sums: the glow is a fifth of the bake's excess. It sits
round the fixtures: over the tiles its light spreads 5.0 stops from the 10th to the 90th percentile, the excess 1.4.
In the left third of the view, away from them, it covers 5% of the excess (the bake 2.34x the reference at the
median tile, 2.25x with the glow), in the rest 25% (4.01x, 2.12x). Only the fixtures drawn in the frame glow (those
off screen are not in the capture), none above the learning's 2,000-nit clamp (their pixels 324 nits at the median,
1,164 the brightest). So the glow is a real part where the fixtures are; the even level is not it. Ours keeps at
most 8 nits of a glowing surface a diffuse ray meets (`diff_em_cap`, 61e84aa, against fireflies), so most of the
light that reaches a surface straight from a fixture is not in ours.

## Glowing props as lights (2026-12-10, captures 9367 and 8760)

What stage 7 item 6's find meets (`src/glow.hlsl`; `probes_test --glow --glow-census`, `tests/probes_glow_test.cpp`):
- 9367, the hold's deck: 45 props glow, cut into 133 pieces. Two 4 m discs 8 cm under the deck (a strip of one shows
  at the frame's edge) are 86% of the glow found. The deck closes them off: nearly every light picked on them for a
  point of the deck met the deck on the way, until their sides' openness (`GlowOpen`) weighed them in the light tree.
- 8760, the bar: 88 props in 224 pieces. Four pieces are a twin's: a prop drawn twice in one place (two instances of
  one mesh at one transform), which the kept list takes as one (`lamps::SameLight`). Its long thin props, 8.5 m
  across, are needles (a triangle's shortest side under half a cell): a grid of 4^k parts cut one into 256, strips
  across its longest side into 63, and the find's time follows the parts (`GlowPieces` 0.233 ms a lane a triangle).
- None of them moves, and none glows over the learning's 2,000-nit clamp.

The floor and the glow lights in one cell (9367, the wall over a lantern by the deck's door): through Ray
Reconstruction the band above the lantern is 0.60-0.66 of the control's light with the glow lights (tiles 22-24 by
0-4; Ray Reconstruction's input, the mean of 32 frames, the same: 0.0981 against 0.1449), while the reference has
the band as ours with them (the floor off: 0.999 of it, the control 0.945). The floor gives each 2 m cell its mean
shortfall against the bake on its open pixels (`src/floor.hlsli`): the glow lights light the wall round the lantern,
so the cell's shortfall falls and the band above gets less of it. The shape is the reference's and the cell's level
the bake's, as the rule is; the view's level held (0.885 of the game's own before, 0.879 after). The band is short
without the glow lights too, 0.55 of the game's own picture there (the lantern's surroundings 0.92): why is not known.
A lamp in the lantern shadowed by the lantern's own roof is the first guess, untested.

In game, the ship's hall at the save's place (the glow lights on one colour of squares, `pt_debug` 32 and 32768,
filmed in turn): one turn brings the hall's props into the kept list, 336 of them (1,218 pieces in one find at most),
past the 1,024 lights a frame gives. The nearest props' pieces up to that cap left the farthest props' light out
mid-prop and at once as the camera moved; the given lights are now whole props by their importance at the camera,
faded at the room's edge (`glow::Lights::given`). At the first rest the picture with them is 1.6% brighter than
without, the boards round the lamps set in them up to 20%; specks and grain do not change, and the turns settle as
they do without them.

Their cost there (unfilmed, three runs a build by turns, `../tools/route_ab.py`): with a find each frame and the tree
built at each upload, our GPU work went from 6.91 to 8.01 ms a present (`PathIndirect` +0.88 ms, the find with the
probes' rays +0.16, the bounce cache's update +0.08) and the lamps' step on the render thread from 0.11 to 0.40 ms; the
frame from 18.57 to 19.86 ms. In game the find meets 185 glowing props at once and 896 lights are given (9367's capture:
45 and 133), and the render rect is larger than the tests' 1080p (`PathIndirect` without them 3.5 ms in game, 2.65 ms
offline). A find every 4th frame with the tree built at its update (`glow::kFindFrames`, `glow::Lights::tree`): the find
with the probes' rays +0.04 ms (from +0.17), the lamps' step +0.10 ms (from +0.30), the frame 19.63 ms against 19.90
before and 18.51 without them; the pixel pass stays +0.91 ms, the light's own ray at each pixel and the walk to it.
Russian roulette of a light reached, by its traced light against a quarter of the game's irradiance at the pixel, saved
nothing on 9367 (+0.543 ms, then +0.550): what a light gives where its ray meets it is about the whole unshadowed glow
at the point (the walk picks each light by its share of that), a quarter of the bake's level or more nearly everywhere
in the hall, while most of the rays meet a housing, a frame or a wall first. Fewer rays need the lights' visibility
before the ray: ReSTIR's reuse, or one ray shared with the lamps' (RTXDI's emissive triangles).

The sample in a pass of its own (`PathGlow`, R4, session 111; 9367 offline, kept executables by turns): +0.397 ms over
none, in parts the loads and the base pass's starts +0.081 (the bounce cache's glow 0.031 of it), the walk 0.111, the
direction, roulette and fit 0.035, the trace 0.157. The trace's cost follows neither how many rays nor how they fill
the waves: 37% fewer rays (the roulette at k = 1) saved 0.03 ms; the kept rays packed into full waves saved nothing
(8x8 groups +0.461-0.465 against +0.461 unpacked, 16x16 +0.512); the ray's code in the pass but never traced cost
+0.240 against +0.229 without it. The ray (`GlowMeets`) asks the nearest hit from the pixel to the far side of the
light's box, cut-outs tested by their texture: 51% meet the light, 38% something before the box, 8% pass through the
box without meeting its surface, 3% another glowing section in it.

Where the pass's time goes (session 112, the same deck, R4's kept executable by turns with each variant, two rounds;
R4 +0.391-0.393 ms). The trace is its stretch before the light's box: traced only inside the box, +0.254-0.255. The
stretch as a shadow ray (the first hit ends it) and the nearest hit asked only inside the box: +0.416-0.427, no
cheaper. Every surface taken as opaque (no cut-out tested): +0.393-0.394, so the cut-out tests cost nothing. What
costs is incoherence: each 8x8 group walking with one random sequence (its lanes mostly reach one light; each pixel's
direction and roulette its own) cost +0.275-0.278, and never traced +0.164-0.165 against R4's +0.239-0.240. So the
walk's node loads, each lane at a node of its own, cost 0.075 ms, and rays to lights at random 0.04 ms more than rays
to one light from neighbours (0.153 against 0.112). Of the samples 40% are traced (the learning's counts: 22,681 of
56,306), and 60% of the walks skipped at random saved 0.052 ms never traced: the most a roulette before the walk could
save. A random sequence shared by neighbours correlates their noise in blocks, which Ray Reconstruction would take
for detail. Order instead (R5, `docs/plan.md`: a 16x16 group's walks sorted in groupshared by the path's first steps)
bought back 0.04-0.07 ms, and its groups, copies and barriers cost 0.10. The walk is bound by its chain of loads, each
step's waiting on the step before, not by their number: two more scattered 16-byte loads a step cost 0.011 ms.

Thin pieces (session 112, the ship's hall, films in turns with the glow lights on one colour of squares,
`docs/plan.md`'s "Before the launch"). A direction in the cone of a light's sphere (from inside the sphere, the
cosine hemisphere round the normal) meets a thin piece (a strip, the ring at a stool's foot) with few of its
directions, each then worth many times the light: on Cloud's sprint past the stools his part of the picture had 63%
more small specks and 61% more big ones with the glow lights than without (four runs), about two thirds of the small
ones' excess and half of the big ones' his own (the characters' glow lights off on one colour of squares). A sample
of two ways, half toward a point at random in the light's box (padded to 1 cm a side) and half as before, weighted by the mean of their densities (`GlowSample`:
the weight at most twice the cone's), brought that to 20% and 31% (three runs), the level unchanged on the deck, for
0.05 ms. A sample for each of the characters' diffuse rays had cut their part of it (28% fewer big specks with the
cone alone); with the two ways it cut 7 +- 7%, and was taken out.

9367's camera stands at -1947 1531 848 (world cm, minus `View_PreViewTranslation`): 25 m from the save's place in the
ship's hall (-1433 4009 376, from the lamps the add-on logs and their distances to the camera, 1.1 m RMS) and 4.7 m
above it; its two discs (-1095 and -699, 1728, 592) are 23-24 m from the save's place, 2.2 m above its camera.

## Our light where Ray Reconstruction has no history (2026-12-11)

Measured in game through a camera cut on demand (capture toggle `cut`: Ray Reconstruction's history anew, our world
caches kept) and offline (the bar's capture 8760 through `rr_frames.exe` from an empty history; each 80 px tile's
median against the same run's frames 241-256), the share of tiles more than 10% off their settled light:
- **Its settle follows our noise.** Steady rays a pixel through the cut in game (three runs an arm): one ray 21.2% at
  0.1 s, 10.0% at 1 s, 6.1% at 2 s; four rays 11.2, 3.4, 0.0 (batch N: one 21.0, 9.2, 4.5; two 15.2, 6.6, 2.0;
  three 13.9, 4.4, 0.3; four 12.3, 2.9, 0.0). Four rays a pixel since 2026-12-11 (`docs/plan.md`, "Steady noise"):
  our GPU time in game 10.78 ms a present against 7.86, the passes at the bar offline 7.66 ms against 4.18.
- **A look's settle does not.** Through the look route's repeat look the still tiles off at 1 s went from 15.3% with
  one ray to 11.1% with four (nine runs), where the game's own ambient light leaves 2.7%: what of ours changes as the
  view comes back, or RR's own after a turn (`docs/plan.md`, "Light that comes back with the view").
- **So does its settled level.** It takes the rare bright rays of a noisy input partly for noise, so a noisier input
  settles darker: four rays over one +2.0 to +2.3% at the median tile in game, +1.0% offline, where its input's mean
  is the same (the +7.8% measured first was the floor's fit taking the rays' mean). A change of the input's noise over a pixel's
  life is a change of level, reached over the same settle: two or four rays for a pixel's first 32 frames and one
  after left 8.3% and 9.3% of the tiles off 1 s after the cut against one ray's 8.6%. Rays a pixel must stay steady.
- **Every ray counts in the mean.** A ray left out of a pixel's mean by what its hit holds biases it: further rays
  dropped where their hit's cell had no light yet (to spare their hop on a view's first frame) kept the rays that
  escape and dropped those that met places first seen, and a cold cut offline came out 75% of the tiles more than 10%
  off at its first frame against 16% with one ray, too bright, for some 60 frames. Every ray lighting its own such hit,
  four rays settle a cold cut sooner than one (8.8% at the first frame); its frame costs the pass 16-18 ms at the
  bar offline against 6.1 (warm 7.4 and 4.0), where the hall's turns in game cost 0.3 ms more over their median.
- **It keeps a cut's first frames.** With our light wrong in them (offline, the bounce cache emptied at the cut), it
  carried that for tens of frames: 28.3% of the tiles off at the cut's first frame and 10.1% at its 16th, against
  15.1 and 5.0 with the cache kept; started 2 or 8 frames late, 19.7 and 16.0 (7.6 and 6.4 at the 16th).
What that asks of our light: right from the first frame a surface is seen, with the same noise all its life.

The bounce cache's cold start (`src/indirect/bounce_cache.hlsli`; the pixel rays claim cells at their hits, the update lights
each listed cell once a frame):
- **A new cell's light came two frames late.** Claimed in a frame's pixel pass, listed the next frame, its first
  update written to its next light and taken as its light the frame after: every pixel ray missed in a cut's first two
  frames. Since 2026-12-11 the first update is the cell's light at once: 0.7% miss in the second frame (100% in the
  first, 0.01% once the cache has the view).
- **A miss took the cascades' light, which is no cell's.** Over the bar's 110,000 converged cells, a cell's light over
  the cascades' at its point: median 0.52 (log -0.65), spread a factor 3 (log sd 1.15); the cells with no direct light
  (92%) 0.50, the cascades too bright where a wall or a corner hides what a probe sees; those lit directly 3.3, the
  cascades leave the direct light out. No one factor fits (one learned each frame went to its clamp at 0.5 and left
  the dark tiles under). Since 2026-12-11 a miss is lit as the update lights a cell: the sun, the lamps and the glow
  lights at it, its bounce by one cosine ray whose hit gives its cell's light (read, never claimed; the cascades' where
  there is none). The cold cut then settles near a warm one: 16.5-16.7, 11.0-11.5, 5.9-6.5, 3.2-3.3% at frames 1, 4,
  16, 32 over two runs (a cold start varies from run to run) against the warm cut's 15.1, 9.4, 4.9, 2.2 (28.3, 18.0,
  10.1, 4.2 before; without the update's own hop 17.1, 11.1, 6.1, 3.0). In game a look and the cut settled as before
  (the cut's still tiles 9.2% off at 1 s against 9.1): there our caches are warm, and the settle is RR's own (above).
- **A cell out of view for 64 frames was freed**, so a look back met it cold. Since 2026-12-11 such a cell stays,
  unlisted, up to 4096 frames, a full bucket giving its slot to a new cell (the cell unasked longest).
- **What it costs.** In the lean pixel gather (`GatherRaySharcFast`: one trace site), the miss's light as a call of the
  update's whole gather doubled the passes' code (77 KB and 22 trace sites against 40 and 11) and cost 0.48 ms a frame
  with the cache warm, where that code never runs; as one more hop of the gather's own loop (its own trace) nothing
  measurable (3.74 ms against 3.76). A loop over rays a pixel cost 0.2 ms at one ray. A key picked by a variable index
  out of a `uint4` put every lookup's keys in local memory. A cut to a place never seen costs about 1.4 ms in its first
  frame, when every pixel ray misses. With the update's hop and the health readout, the bar at rest 4.05 ms against
  4.00 before; the hall's route in game 0.18 ms more a frame at the median (19.63 against 19.45, three runs an arm),
  its spikes as before: the rest comes with motion, where cells are new.

## The picture gone white: a section's running mean past its cap (2026-12-11)

On the ship's hall route 3 runs of 20 went white from one frame to the next for 4.6 to 17 s (a film's median 990
nits, the HDR tone map's peak, with 75-83% of the picture past 500). The bounce cache's health in the log named the term
(`tools/health_lines.py`: our light at the fit pixels against the bake, the floor's and the glow pass's parts, the
cells' updates, the emission taken in; a line a frame from 60 frames before a jump of our light against the bake).
In the run caught first the glow pass's light at a fit pixel rose before anything else (0.2, 5, 57, 198, then 560, a
pixel's part counted at most 4096) in steps four frames apart, the glow lights' updates; its brightest sample went from 2.5·10^5 to
10^19, ten times every 3-4 frames; the cells' updates' direct light rose with it to 5·10^20, the cells at their clamp
(60000) from the eighth frame, and the rest of our light followed through them (12 to 2400 a pixel). The floor, the
emission taken in and the cache's own loop were as before until then; no fit pixel held our own light.

A glow light's light is its section's learned glow (`src/geometry/section_albedo.hlsl`, `Finalize`): a running mean of its
pixels' emission, a frame of n samples blended at n / weight with the weight capped at 4096 (the albedo's at 16384).
A frame with more samples than the cap stepped past its own mean, and with more than twice the cap overshot it by
more than the gap: the error times n / cap - 1 each frame, its sign turning. The emission grid takes a pixel in 16 a
frame, so a glowing prop near the camera over some 4-6% of the view was enough; at three times the cap the glow
doubles a frame. Fixed: the step goes at most the whole way to the frame's mean, and no glow light is made brighter
than a sample can be (2000 nits). `tests/albedo_test.cpp` gives a slot a frame of 40,000 albedo and 20,000 emission
samples past their caps: the fix takes their means at once, the blend before gave -0.110 and 588 nits, then 0.769 and
-1308. With the fix none of 8 hall runs went white (a film's brightest median 10.9-16.7 nits) and no glow light given
was brighter than 274 nits.

## Light that comes back with the view (2026-12-12)

After a look away and back our light took some 3 s to settle (the hall's look route; `docs/plan.md`, "Light that comes
back with the view"). Counted by `tools/tile_ratio.py`'s pattern-held column (the still tiles whose pattern held: a
person still at the end may have walked there 1 s in), the share more than 10% off 1 s in, three runs an arm by turns:
- **The floor followed the view.** A cell's floor blended 2% a frame toward the fit of its pixels in view, so a 2 m
  cell seen from another side took that side's floor, and a look back met it learning its own again (our input alone,
  Ray Reconstruction's history anew every present: the early drift halved with the floor held). A cell's floor is
  now the mean of its newest 600 frames' fits: the view looked at again 9.2% -> 1.0% (the game's own lighting 0.7%).
- **A place first seen stood a second in grey.** A material not captured yet is a neutral 0.35, brighter than most of
  the game's; its capture starts once a survey finds its group, every 60 frames until now, and the groups only the
  shadow passes draw (off screen, casting into the view) waited for the same survey. Every pass surveyed every 5
  frames: the first look's too-bright tiles 17.4% -> 6.3% (all of its tiles off 23.7% -> 10.7%); the main view's
  passes alone every 5 frames left 14.7%, the materials' alone 12.1%, so the shadow passes' groups count. Our
  callbacks take 0.2-0.3 ms more a present.
- **What is left of a look back is Ray Reconstruction's.** Our input alone (its history anew every present) holds
  through the repeat look: 1.4% of the still tiles off 1 s in, against its own 0.9% in the still view after and the
  game's own lighting's 0.3% through the same, where through Ray Reconstruction's history 5.7% stay off at 1 s
  (against 9.1%), mostly darker, as a cut with the camera still leaves them on four rays. The first look's input still
  starts too bright: 7.4% at 0.1 s, 3.7% at 1 s, 2.0% at 2 s (the game's own 0.2, 0.1, 0.1).

## One pass for all lamps, by lists of those seen (2026-12-28)

After Epic's MegaLights (the user's idea) and the comparison with Unreal 5.9 and NVIDIA's branch. Until then ray tracing
drew the game's lamps one by one and gave each a shadow; path tracing asked all of them in one pass, by a reservoir a
pixel (ReSTIR). Now both use that pass, for the sun too, and it goes by lists. The shadows alone (no traced bounced
light) still have the game's lamps one by one.

**What the others do.** MegaLights: one ray a pixel, a list per 8x8 tile of the lamps seen a moment ago, the others for
at most a fifth of the draw, no ReSTIR, for its hanging samples hurt the denoiser. NVIDIA's RTXPT: lists per tile fed by
the last frame (NEE-AT); ReSTIR DI and GI "only as a fallback" without Ray Reconstruction. Its settings for Ray
Reconstruction exist for ReSTIR PT alone. Epic recommends virtual shadow maps beside MegaLights for the simplified far
scene; we read the game's own level shadow map there (`src/direct/sun_map.hlsli`).

**What ours does** (`src/direct/direct_guide.hlsli`): each pixel notes up to four lamps it saw; `DirectLightGuide` makes each
tile's list of 16 from the 16x16 pixels round it, by how recently and by how many they were seen, and an entry stays
eight frames. In a cell of over 24 lamps a pixel weighs the listed ones and eight by lot, and gives the two strongest a
ray each; the rest share one, those off the list for at most a quarter of the light. A lamp off the list counts in full,
by a rarer ray. Skin, eyes and hair go through every lamp, four with a ray each. No light is kept from frame to frame,
only which lamps were seen and how far each pixel was. By that distance a pixel newly in view has four rays to the sun
(`NewlySeen`), as in a cut's first frame and on what moves over the picture; every other has one, a body's two.

| Offline, 1080p (`--player-profile`, `--player-noise`, `--direct-only`) | Reservoirs | Lists |
|---|---|---|
| The scenes' own lamps, ms: ship, Kalm, street, face | 0.72, 0.72, 1.25, 2.34 | 0.59, 0.65, 1.02, 2.32 |
| 300 lamps put about, ms: ship, Kalm, street, face | 2.43, 2.98, 2.38, 4.63 | 2.07, 2.76, 1.74, 2.71 |
| 300 lamps, how far a pixel of scenery strays: ship, Kalm, street, face | 1.23, 3.05, 0.41, 2.06 | 0.52, 0.50, 0.30, 0.84 |
| 300 lamps, 32x32 tiles over the reference, 10% to 90%, the ship | 0.988 to 1.013 | 0.995 to 1.005 |

- Which lamps stay when more than 16 were seen decides the grain: by the table's order the street strayed 1.08, by how
  many pixels saw them 0.30.
- An eye and skin of model 3 mirror far more than the target's one lobe says. A lamp found by lot came out tens of times
  too bright: their target is the lamp's whole light (`DiRadianceSplit`), and the mean over an eye, up to 14% off seven frames after a change, came to about 1%.
- With only a few lamps in a cell each has its ray, and no list is read. On the ship and in Kalm the pass is then as fine
  as a ray to every lamp (a pixel's stray at the 90th of 100: 0.768 both, 0.286 and 0.281): what is left is the soft edge
  of the lamps' own shadows. `tests/direct_light_test.cpp` judges by that baseline.
- **What is grainy now is the bounced light**, before Ray Reconstruction (a pixel's stray in nits, scenery, Performance and
  direct): the ship 8.3 and 0.06, Kalm 509 and 0.003, the street 3078 and 306, a face's scene 4337 and 30.

**In the game**, GPU ms a frame at 4K, DLSS Performance (one by one, lamps in one pass, sun too, path tracing): the ship's
hall 17.1, 17.5, 17.45, 18.8; the mine 19.3, 19.0, 18.85, 19.85; Chapter 11's opening in the forest, the costliest shot of
the thirteen chapters, 34.5, 31.6, 31.5, 32.7, and the shot after it 19.0, 18.55, 18.2, 18.6. In the forest lists and
reservoirs cost the same (31.5 and 31.6; path tracing 32.7 and 32.8), for a pixel there has few lamps. The light is the
same: views 0.999 to 1.011 of one another, where the same light twice gives 1.002 to 1.005. So the one pass stayed for the
lamps and the sun, and the reservoirs went (2026-12-28), with what they needed: the hidden points, the last frame's lamps
(`DiTargetThen`), the preset's glossy samples, the toggles `ray_direct` and `direct_guided`.

## Reused samples of the bounced light (2026-12-29)

Tried on the saved scenes and dropped: ReSTIR PT with NVIDIA's settings for Ray Reconstruction (RTXDI: history 20, a
pixel's own sample shown where it has kept one long, fireflies replaced). It is `docs/shelved/raytracing-restir-bounced-light.patch`.
Our path ends at its first hit, lit by the bounce cache, so a sample is a point with its light, joined to another pixel by
a straight line. All figures are path tracing, Performance, 4K, 48 frames through the game's own Ray Reconstruction.
- **The fair test decided it.** With Ray Reconstruction forgetting every 8 frames, the stand-in for a place newly seen,
  the scenery flickers from frame to frame by (median, Kalm / ship / street; skin and hair go the same way or worse):

  | | Kalm | ship | street |
  |---|---|---|---|
  | plain rays | 7.4% | 3.8% | 3.1% |
  | the pixel's own past, which forgets nothing | 2.7% | 3.9% | 1.5% |
  | the same, forgetting on the same frames | 9.0% | 5.0% | 4.1% |
  | the past and two neighbours, forgetting | 12.6% | 5.4% | 4.1% |
  | three neighbours of the same frame | 10.4% | 4.1% | 3.0% |
  | NVIDIA's whole set, forgetting | 7.4% | 4.1% | 3.3% |
  | Quality's rays (2.5 to 6 ms more) | 5.8% | 3.5% | 2.4% |

  Shared samples are alike, and the denoiser takes what is alike for the picture. **A test in which ours remembers and
  the denoiser does not proves nothing**: it showed 35-50% less flicker.
- **With the camera still there is nothing to win:** plain rays flicker by 0.2% there, reused ones by 0.1-0.3%.
- **What it cost:** 0.8 to 0.9 ms for the past alone, 2.6 ms on a face; a neighbour 0.6 to 1.8 ms more.
- Found on the way, for whoever tries again. A cap on a sample's age (RTXDI's 30 frames) makes the light too bright where
  it comes from few places (Kalm 2%): pixels whose rays found nothing start again, the lucky go on. A visibility ray for
  the pixel's own past multiplies by up to 21 whenever it differs by chance (a strand, a graze): specks 45 times the
  brightest. The first hit's normal costs a face 1.8 ms. Most of the ship's scenery light (89%) is not bounced.
- The one thing left that lowers the bounced light's noise at a place newly seen is more rays, and four times as many buy
  a tenth to a quarter.

## Bruises after a cut (2026-12-24)

The user's report: dark patches on skin "that almost look like bruising, mostly after camera cuts". Measured in the
cabin of Chapter 12 (`tools/cut_film.py`: every present of the first 0.3 s of thirteen shots, 4K, luminance x1000
of small boxes on skin, the game's own lighting as the control). Two causes, one a mode:

**Path tracing: a reservoir's memory, blurred.** The direct light kept a history on skin too. At a cut a pixel
went on reading the last shot's samples wherever depth and normal agreed, and gave this shot's lamps the weight of
newcomers: Cid's cheek 37, 42, 47 at 0, 12 and 40 ms where the game has 192, 196, 216, all of it back after half a
second. Now 188, 208, 221. The game blurs the light on skin before Ray Reconstruction sees it, so a reservoir's noise
and lag become patches as wide as the blur. What held then (`src/direct/direct_light.hlsl`, `tests/direct_history.hpp`; since
2026-12-28 no pixel keeps any light, "One pass for all lamps" above):
- Skin, eyes and hair keep no history. Each of their four strongest lamps has a ray of its own every frame, and a
  fifth stands for the rest (+0.2 ms in a close-up).
- Elsewhere a cut ends the history (`kFlagCut`); a lamp switched on, turned or moved is weighed by what it was the
  frame before (`DiTargetThen`), so it no longer comes in a twentieth a frame; and a pixel remembers one point of a
  lamp that something moving hid (the hidden point): once it is open again the history that could not find it goes.

**The shadows and AO profile: our ambient occlusion alone.** Ray Reconstruction averages in a log-like space, so a
noisy input comes out darker than its mean, and most of all where occlusion is about one half: creases. At one ray a
pixel the side of Cloud's nose was 143 against the game's 166, 20 ms after the cut, and still 218 against 244 at 290
ms; with the occlusion off 167 and 243, with the lamps' shadows off 142 and 217.
- The subsurface pass's setup (a compute pass at half resolution, 16-pixel groups; capture 20426) averages all four
  pixels of each 2x2 block, weighted by the model, then blurs twice. So every pixel's rays count, and rays taken from
  one net over the pixels (`NetPoint`) cancel within the blur: the error left in 8x8 pixels is 0.036 with white noise,
  0.013 with the net, 0.0073 at twice the rays and 0.0028 at four times.
- More rays for the occlusion on skin and eyes (20 ms after the cut, side of the nose / inner corner of the eye; the
  game 166 / 179): one 143 / 155, two 146 / 158, four 156 / 170, eight 161 / 173. Four in every frame and eight in a
  cut's first (`SubsurfaceAoRaysShift`) cost 0.5-0.7 ms over the cabin's close-ups; nothing where no skin is near.
- The sun and the lamps start from less noise (white 0.015 and 0.019; the net 0.009 and 0.011). They kept the quality's
  own count at first, but for a cut's first two frames; the shine on skin asked for four a pixel (next section, "A
  lamp's wide disc").

## Bruises where skin meets skin (2026-12-25)

A dark patch with a hard edge on the neck, under the chin and along a collar, that did not pass with time, and light
where none can come: an armpit, the inside of a collar.

**Cause.** A character's rays for the light round it started where the environment's do, 2 cm and 0.2% of the distance
off the surface (3 cm at 5 m). Walls need that, for our copy of them is not the mesh the game draws. A chin or a collar is
nearer to the neck than that. The rays began inside the one, where all is black, or past the other, in the light outside.

**Now** they start as a lamp's do, 1 mm and 0.5 mm a metre off it (`CloseLift`: 0.35 cm at 5 m). They may: our scene
holds a character just as the game draws it, in the same frame's pose (`FromCloseBy`, `src/lighting/surface_rays.hlsli`). The rays
that a hit on a character sends on start as near (`HitLift`): from 3 cm off the inner side of a collar they began inside
the neck, and had the light behind it.

The seven party members' close-ups are clean in both modes and in the shadows and AO profile. The level hardly moved. Ours
over the game's on the saved frames, path tracing, before and after (with the next section's rule for cloth): Kalm skin
1.19 and 1.12, cloth 1.03 and 1.01, hair 0.86 both times; Costa del Sol's street skin 0.76 and 0.73, hair 0.93 and 0.92.

## The last shot's light after a cut (2026-12-25)

In Chapter 2's opening the varnished wall behind Cloud's bed glowed right after the cut to it, for more than a second,
in path tracing and with traced global illumination.

**Cause.** The game's cutscenes light each shot by lamps of its own. The shot before the bed has a studio spot of
10,000 nits at a metre with a reach of 7 m, some twenty times any other lamp there. The kept list let it go in the
cut's first frame. The two caches of bounced light did not: a cell of the bounce cache is a mean over 32 frames (one
that no ray asks for keeps its light for up to 4,096), and a probe keeps 97% a turn. Ray Reconstruction then held the
glow longer still. The wall was at 6.6 in the first picture, 6.1 a quarter of a second later and at its own 4.1 only
after three seconds (luminance x1000 of a box on it). Every cut whose shots have lamps of their own had some of this.

**Now** a cut that changes the lamps begins the light again where it can have changed, in the cut's first frame, for
Ray Reconstruction begins its history with that picture. The wall is at 3.8 in the first picture and stays there.
- The kept list says what a cut changed (`KeptList::NewView(shot)`): the lamps that came, went or give another light
  (`OtherLight`: more than half of it new or gone), each marked with the count of the shots, and the box round twice
  the reach of them all.
- The cache's cells in that box begin again, those listed with four rays at once.
- The probes in it are updated at once (`RecordUpdateAtOnce`), an eighth after another. A texel whose rays met the
  reach of such a lamp begins its mean again. Until its turn a probe of the box gives no other probe's ray its light:
  else a sixth of the old light came back by the second bounce.
- Probes new to their cells are updated with them, also where a cut only moved the camera to another place.
- Outside the box, and at a cut that changes no lamp, everything is kept.

Spreading the probes' update over their usual turns (`BounceTest=256`) left a fainter glow of most of a second.

**Cost.** In Chapter 2's opening a cut's first frame takes the GPU 4 ms longer than before (39 against 35 ms, the mean
of eight cuts, path tracing in 4K). Every probe with eight rays a cell cost 7 ms, and often in two frames running; two
rays a cell save 0.4 ms, eight cost 1.3 more. Grain and patches in the second after a cut are as before (the mean of
six cuts: within 1%, and 3% less some four pictures in). That is the mean of whole pictures: people and doors were
worse off, see the next section.

A cut changes its lamps in its first frame, 18 to 76 of them in this opening. In the second frame only flames flicker
(0.5 to 0.4 nits at a metre), but for one spot that fell from 472 to 12. Before `OtherLight` a flicker there had
everything begin again a second time. `lamps_replay.exe --cuts FOLDER` lists this from a session with `LampLog=3`; the
test is `shot_lights`.

### Lamps on a moving vehicle (2026-12-29)

Chapter 14's helicopter carries a spotlight whose cone clips the view. The game's draw reaches the camera,
but the smaller sphere used by `KeptList` to decide when a lamp must be visible misses it. Each step of the
vehicle created a new light and left the last one shining. A stationary lamp on the edge of the screen still
needs to stay lit when the game culls it.

First pair the lights that were clearly in view. At the edge, require an unchanged shape, emission pattern
and shadow setting, plus a separate pair in view travelling in the same direction (within six degrees) at
half to twice the speed. Edge pairs cannot vouch for other pairs. The first frame of a new shot starts over.
Two consecutive cut flags start only one shot. `lighting_profile_test` follows a synthetic pair for 120 frames
and checks that a pan, a cut or different motion does not merge two lights.

`lamps_replay.exe --motion` on the Chapter 14 `heli_rt` lamp log, in the shot approaching the window, gave
544 arrivals and 2,873 moves before, 9 and 3,408 after. At the peak, 165 undrawn lights were still emitting
(including lights fading out). Now the peak is three. Across the full buggy recording the peak fell from
193 to 48, in the rain recording from 1,509 to 343. Counts in the inn, mine, battle and Chapter 12 flight
recordings stayed the same. These counts diagnose tracking. They say nothing about noise in the picture.

### Grain through the helicopter window (2026-12-29)

In Chapter 14, about three seconds before the cut to Rufus, the camera looks through a window at the cabin
ceiling. A separate path tracing run reproduced the moving speckles. With lamp tracking fixed they grew worse
in both modes. In a diagnostic build, adjacent tiles of the same frame showed the direct light, the diffuse
bounce, reflections and the complete picture. The patches came from the diffuse bounce on moving surfaces.
Tracing fresh paths in place of reading the moving cells left them visible. So did tracing just one bounce
and looking at the picture before depth of field. Tagging the hits by the intensity of the selected lamp
pointed to the broad exterior spotlight, whose source radius is five metres.

`LampsOverPiStochastic` had traced toward the centre even when only a sliver of the lamp could be seen.
For a moving hit the shadow ray now samples the projected disc of the source, with squared distance from
the centre uniform between zero and radius squared. Its length ends on the existing clearance sphere.
The angular emission, cone and total power stay the same. Static probes keep their centre rays.
`fit_seen_test --part lamp_draws --gbv` puts a sheet across the middle of a source. The old shader saw
100% of it. The new one saw 50.6% over 8,192 draws. Fully open and fully blocked points check both ends.

That fixed the ceiling. Over the rear window the moving grain still measured 2.65 luma levels at the
95th percentile. A few directions account for most of the reflected light there. `PathIndirectChar`
now uses at least four directions for moving surfaces other than skin, eyes and strands in affected
cells. `BuildGrid` marks the cells while a drawn light is changing (`FF7RT_LAMP_TELLS`) if its source
radius is at least one metre and a tenth of its reach, and it would give at least one lux at that
distance before falloff. These thresholds control work only. The renderer still uses the game's focus
and DLSS Ray Reconstruction. The shader has no chapter, vehicle or camera coordinates.

## Helicopter with frame generation (2026-12-30)

Six separate 38-second Chapter 14 recordings, 4K, gain 3. The first
four used PT Performance on ea68399d7d5c0fb0. Use the analysis Python with
`tools/compare_film.py record FOLDER pt 14 --seconds 38 --gain 3 --addon BUILD --ini LampLog=3`.
For the controls set FrameLimit/DynamicFG=0 and FrameLimit/Limit=0
or 62. For FG off add `--device-profile FILE` with a backed-up
`ff7rebirthdevice.sav` for the same display settings. Check mode=0 in
slDLSSGSetOptions. The session saves and restores the current file.

Loading time varied. Identify the close-up cut in the film, then run
`tools/measurements/moving_grain.py FOLDER --helicopter --start 20 --end 27.5 --cut-near SECOND`
and repeat with --rufus and --end 28. The anchor still requires one cut
within a second, with the same panel positions, sample counts and gap limits.
The last column follows the rail for 55 screen ticks after the cut.

| Local take in heli-1230 | FG during approach | Cut (s) | Ceiling p95 | Wall p95 | Rail luma |
| --- | --- | ---: | ---: | ---: | ---: |
| pt-base | Adaptive 6× | 25.77 | 3.21 | 2.08 | 42.23 → 27.68 |
| pt-fixed | 2× | 24.23 | .53 | .55 | 42.36 → 27.08 |
| pt-native | Off | 24.03 | .52 | .54 | 42.22 → 26.66 |
| pt-62 | 2× capped at 62 shown | 25.45 | .60 | .62 | 42.34 → 28.55 |
| pt-repeat | Adaptive 6× | 25.77 | 2.80 | 1.18 | 42.22 → 28.09 |
| rt-repeat (RT Performance) | Adaptive 6× | 25.83 | 3.03 | 2.25 | 41.84 → 27.19 |

**Adaptive failed** the 1.0 limit on both panels. Ripples change shape
across successive pictures on the ceiling and over the window. The driver
accepted five generated frames and Frame Limit counted six shown per render
before the panel entered the box. The capped 2× control still passed at
about the same render rate (31 FPS). A slower render rate alone does not
explain the difference. The screen film samples only 60 times a second.
Inspect consecutive rendered and generated pictures before changing the
lamp sampler or frame generation policy. The later rail dimming persists
even with frame generation off.

### Consecutive presents

Run the same opening separately for each control. With LampLog=3, wait
6.2 seconds from the shot with three drawn, three kept and three released
lamps. Capture `window:520:1:x0=1500,y0=600,x1=1930,y1=880` without a
freeze. Check that the next shot has the two spots, around 9.74 seconds
after the three. Run the analysis Python with `tools/measurements/helicopter_fg.py FOLDER`.

At this load the presentation callbacks arrive in bursts separated by
more than 12 ms. Check against Frame Limit's multiplier log. The timing
locates positions within a burst, **not** which frame the game rendered.
The development pickup phase stamp was absent from the captured crop.
The test uses the same two boxes as the screen test, with shorter time
windows to keep away from the edges. For each picture take the mean
absolute difference from an 11×11 local average in log2(nits + .05).
This is spatial detail in stops. Keep the moving-grain test as the gate.

| PT Performance, ceiling | Complete bursts | Median detail in presentation order |
| --- | ---: | --- |
| Adaptive, 5× portion | 12 | .071 .115 .077 .052 .056 |
| Adaptive, 5× portion, UI recomposition off | 14 | .065 .108 .076 .052 .050 |
| Diagnostic 6× | 14 | .045 .056 .092 .071 .047 .042 |
| Diagnostic 4× | 16 | .015 .009 .007 .007 |
| Diagnostic 2× | 18 | .008 .013 |

In each five-picture burst the second picture has the most detail.
Switching off UI recomposition alone left the effect. At six the third
picture peaks in all 14 ceiling bursts and all seven rear wall bursts.
With four the ceiling has much less detail but the wall still peaks
in the first picture of all nine bursts (.049 .040 .037 .036).
The diagnostic runs hold Adaptive's requested multiplier constant through
the normal driver call. They include the development pickup trial.
These are different builds and workloads from the screen films. Check
the render input and actual presented images before attributing the
change to any one lighting pass or picking a multiplier limit.

### Where the ripples enter the picture

The second PT film and a separate RT run reproduced the failure on
f4fd33f5b1c2ed34. In three further PT runs a private diagnostic build
(57a6e20fe6228c0c) copied the same crop from Streamline's HUDLessColor
input before frame generation. This build held the requested multiplier
constant without the pickup trial. Capture 120 consecutive input frames
at the same trigger as the 520 presents. Restore the original texture
state after the copy and wait for the readback fence before exporting.

With `source.bin` beside the capture, `tools/measurements/helicopter_fg.py` matches
the entire 430×280 RGB crop, ignoring the two alpha bits. The six-picture
case matched exactly. At four, a handful of pixels differed by a single
HDR10 code. Require at least 99.99% identical pixels, no larger error in
any channel and one unambiguous consecutive input per burst. The private
readback layout is two little-endian 32-bit words (complete=2, count=120),
120 64-bit QPC timestamps, then packed HDR10 rows padded to 1792 bytes.

| Input | Source position in burst | Ceiling detail | Wall detail |
| --- | --- | ---: | ---: |
| pt-source4 | First of four, all 25 bursts | .0152 | .0354 |
| pt-src124 (4×, cap 124) | First of four, all 20 bursts | .0197 | .0366 |
| pt-source6 | Third of six, all 22 bursts | .0972 | .0294 |

With the 124 cap the median interval between input copies was 32.27 ms,
slightly longer than the 30.79 ms at 6×. Slower rendering alone did
not reproduce the high ceiling detail.

At 6× the ceiling ripple is already visible **before interpolation**.
The source has the strongest detail in all 14 ceiling bursts. Generated
pictures soften it to varying degrees. A fix confined to generated pictures
would leave the original noisy. Inspect render timing, motion and input to
Ray Reconstruction. The wall has a different response, so check it separately.

### Soft edge history at 6×

The [soft edge blend](../../VegetationAndHairFix/docs/layered-hair.md#keeping-light-with-frame-generation-2026-12-30)
used to forget the previous render after four presents. At 6× it lost
almost every frame of history. Repeat the separate whole films at gain 3
with the same Adaptive settings on 5fd46233904addee. For the negative
control only, set `VegetationAndHairFix/SoftEdgesTune=1,0.001,32,0.78,0`
to disable history. This also skips history allocation, whereas a rejected
frame still writes the next history.

| Take | Mode | Cut (s) | Ceiling p95 | Wall p95 | Tracked rail |
| --- | --- | ---: | ---: | ---: | ---: |
| pt-hist | PT | 25.95 | .65 | .82 | 43.18 → 27.30 |
| rt-hist | RT Performance | 25.80 | .58 | .67 | 43.01 → 26.32 |
| pt-zero | PT without history | 25.92 | 2.61 | 1.41 | 42.25 → 29.73 |
| pt-nosoft | PT with SoftEdges=0 | 25.77 | .53 | .48 | 42.04 → 30.55 |

Why does a hair change affect a ceiling? In `pt-alpha`, a separate PT
film with `VegetationAndHairFix/SoftEdgesView=1`, the opacity view shows
the **whole cabin interior** through the windows in the soft edge layers.
That includes both measured panels. The passengers' faces and suits cut
black silhouettes out of the bright region. The background behind Rufus
also goes through this pass. The view shows coverage after scaling and
clamping. It cannot tell us whether the raw opacity was exactly one.

At full size, nine crops 50 ms apart starting 2.90 s before the close-up
show the ceiling settle with history restored, but grain still moves on
the narrow beam above the lamp. Without soft edges the beam is cleaner.
The rail still darkens even then. Keep that as a separate investigation.

Run `tools/measurements/moving_grain.py FOLDER --beam --start 20 --end 27 --cut-near SECOND`
for the extra check. It follows the same cut, using a 100×46 box at
(1650,760) from 178 to 154 ticks before it. Use the same 1.0 limit and
keep the original ceiling and wall checks unchanged.

| Beam p95 | PT | RT Performance |
| --- | ---: | ---: |
| Adaptive before (pt-repeat) | 4.48 | |
| Adaptive with history (pt-hist, rt-hist) | 1.56 | 1.61 |
| Adaptive without history (pt-zero) | 3.89 | |
| Adaptive without soft edges (pt-nosoft) | .64 | |
| Earlier fixed 2× (pt-fixed) | .98 | |
| Earlier FG off (pt-native) | 1.24 | |

### Opaque cabin surfaces

In `pt-rawalpha` a private diagnostic Resolve marked first-layer opacity
exactly 1 with a visible draw separately from lower opacity and from
hidden surfaces. The cabin panels and the background behind Rufus were
in the first group. His strands were in the lower opacity group.

On the noisy input to Ray Reconstruction, leave the scene alone inside
fully opaque patches. The soft edge light filter was spreading individual
ray samples into moving spots. The ordinary blend still handles edges and
partly transparent strands. See [layered hair](../../VegetationAndHairFix/docs/layered-hair.md#opaque-surfaces).

Separate 4K films on f6de3d8d7d45cbeb, same tests, gain 3. All three
panels came under 1.0. The rail dimming after the cut remains.

| Take | Mode | Cut (s) | Ceiling p95 | Wall p95 | Beam p95 | Tracked rail |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| pt-opaque | PT Adaptive 6× | 25.75 | .46 | .48 | .63 | 42.27 → 28.38 |
| rt-opaque | RT Performance Adaptive 6× | 25.82 | .51 | .51 | .77 | 42.61 → 30.38 |
| pt-opaque2 | PT fixed 2× | 24.38 | .36 | .49 | .62 | 41.56 → 28.11 |
| pt-opaqueoff | PT FG off | 24.05 | .44 | .50 | .67 | 42.47 → 27.51 |

The FG-off run used the same backed-up device profile as pt-native.
Streamline reported mode 0. In the next session Adaptive returned to
six shown per render. For a check on the strands in the close-up,
compare the box (2440,360,430,280) from 0.18 to 0.98 seconds after
the cut. Motion-compensated detail change at p95 went from 1.29 to
1.32 in PT and 1.51 to 1.43 in RT Performance. PT with soft edges
off measured 1.81. The cabin's 1.0 limit does not apply to moving hair.

## Rufus close-up (2026-12-30)

On the same separate 4K, gain 3 films in `captures/rooms/real/heli_video`,
run the analysis Python with `tools/measurements/moving_grain.py FOLDER --rufus --start 23 --end 26`.
This measures the first second of the close-up. Keep the cut picture for
brightness and exclude its cross-shot difference from the detail score.
The original `--helicopter --start 20 --end 25` test still passes for
`pt_final` and `rt_final` at .51 on the ceiling and .52 and .55 on the
wall respectively (p95 video luma change). Those measurements precede the cut.

The dark vertical seam behind the shoulder moves about 85 pixels right
in a third of a second. It moves through the right edge box, where mean
luma falls from 27 to 17. Follow the rail horizontally, 140 to 460 pixels
left of that seam at y=835–934, to check whether the rail itself darkens.
Times are ticks at 60 Hz after the cut, interpolated between distinct presents.
The last two columns measure detail change in the fixed boxes.

| Film | 0 | 10 | 20 | 40 | 55 | Rail p95 | Right edge p95 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| pt | 57.12 | 55.03 | 49.95 | 43.31 | 40.31 | .26 | .24 |
| rt | 58.25 | 55.19 | 48.53 | 42.38 | 40.53 | .26 | .23 |
| pt_final | 42.28 | 37.97 | 32.56 | 26.61 | 26.08 | .22 | .15 |
| rt_final | 42.89 | 36.08 | 31.89 | 27.24 | 25.79 | .25 | .15 |

The game control has almost no signal here (fixed rail 16.79 to 16.13,
black at 16). It cannot supply a seam track. In both traced modes the
rail visibly dims even after allowing for horizontal movement. This also
occurred before the grain fix. The two shadowed spots retain their RGB
values through the first second in both final lamp recordings, while
the camera travels about 20 metres. Their positions relative to the camera
change by only a few centimetres. This rules out a fade in the supplied
spot colours. It leaves visibility, other light contributions, exposure
and temporal reconstruction open. Compare direct, bounce and reflection
output before reconstruction on the same rail. The shot moves and changes
focus, so these video levels alone cannot establish a settling error.

## People's light after a cut (2026-12-26)

With the last shot's light gone, one panel of a door in Chapter 2's opening turned bright some seven pictures after the
cut and stayed so for a second.

**Cause.** What the game moves (people, their hair and swords, doors) takes its light from afar off a few probes, and a
probe begun again has the light of 64 rays an update. In a room most of the light comes through a window or off a few
bright spots, which few of those rays meet: whole panels were too bright or too dark by luck, until enough updates had
come. Walls read the bounce cache pixel by pixel, and their grain hides in Ray Reconstruction's history.

**Now**
- **The day's light stays.** A texel of a probe keeps two means, the day's light and the rest, each with its count. A cut
  that changes lamps begins only the rest again. (36 bytes a texel, 28 before: 14 MB more.)
- **The probes that people in the picture ask are listed** (`Asked` in `src/indirect/probes.hlsl`: 150 to 320 of them) and get four
  updates of 256 rays in the cut's first frame and one in each of the 15 after it (`RecordUpdateAsked`), beside the turn
  that every probe has.
- **An update of more rays counts for more**, in the mean, in its counts and in the test for a change alike. Where only
  the mean knew, a new light was found late (`probe_memory` failed).
- **A texel's spread is carried along as light**, not as a share of it. On its way up from next to nothing it kept a
  spread many times its light, and found no change in it: a dark room opened on the day had 0.25 of that light after 90
  updates, and has 0.83.

Tiles of 32 pixels on people and doors, the share of them more than 1.25x off their settled light either way, and how
much they move from frame to frame (Kalm's inn, `--player-cuts`; "without": the listed probes have no updates of their
own):

| | frame 0 | 1 to 3 | 4 to 11 | 12 to 27 | 28 to 59 |
|---|---|---|---|---|---|
| to another place, without | 79% | 85%, 28% | 62%, 19% | 53%, 13% | 14%, 7% |
| to another place | 18 to 30% | 8 to 13%, 14% | 2 to 4%, 8% | 1 to 4%, 3% | 1 to 4%, 2% |
| other lamps by night, without | 58% | 42%, 15% | 20%, 11% | 10%, 6% | 5%, 4% |
| other lamps by night | 1 to 3% | 1%, 7% | 0, 4% | 0, 2% | 0, 2% |
| other lamps by day | 0 | 0, 3% | 0, 1% | 0, 1% | 0, 1% |

Without a cut they moved by 1.4%. In the first trials about one cut in twenty to another place left a door up to
half again too bright for a second. Capping such rays took half to three quarters of a room's light (measured
2026-11-27). The next experiment kept all of them.

**Cost.** 0.5 ms in the cut's first frame and 0.16 ms in the 15 after it in the inn; Costa del Sol's promenade 1.1 and
0.31 ms, the Chapter 12 cabin 0.45 and 0.22. `BounceTest=512` leaves the listed probes' own updates out. Tests:
`--player-cuts` (the replays' `kalm.cuts`), `shot_lights` (the day's light over a cut), `probe_memory` ("the day let
in").

### Reducing the variation between cuts (2026-12-26)

A 64-ray pass used to displace nearly three times its share of the mean after the 19 passes of 256 rays.
That extra weight helps a new probe learn later bounces. After the burst, it lets one rare hit change the
light from then on. Count actual passes in this cell separately from their worth in 64-ray updates. When
the latter is larger, switch to the ordinary weighted mean after the initial light. Keep the same limit
on how slowly a texel can follow a change. The 64-ray schedule alone works as before.

The 19 sets also share one random rotation per cut. Advance the Fibonacci lattice by 173/1024 of a turn
inside that basis for each new set. The lights are still sampled separately. `tools/cut_angles.py` chooses
the step by how well the sets cover a circular opening in a random direction, giving the first frame and
the complete burst extra weight. Neither change adds a ray or caps bright hits.

**Kalm replay before reconstruction.** Two sets of 64 cuts to another place, frame offsets 0 and 1000003.
The [paired comparison](lighting-tests.md#replaying-the-december-23-captures) holds 251 steady tiles fixed.
The same build twice at offset 0 differed by 0.042% RMS in the last window. One door tile (34, 12)
settled at 19.65 and 24.31 nits in the two controls, so judge variation across cuts separately from the
distance to any one settled frame.

| Frames | Spread before → after | Frame step before → after | Total light after / before |
|---|---|---|---|
| 0 | 21.30% → 17.84% | — | 1.012 |
| 1–3 | 16.01% → 14.25% | 13.92% → 6.43% | 1.009 |
| 4–11 | 9.99% → 9.29% | 7.99% → 3.17% | 1.016 |
| 12–27 | 8.98% → 6.53% | 2.75% → 1.47% | 1.012 |
| 28–59 | 8.75% → 6.29% | 1.55% → 1.20% | 1.010 |

Late spread fell at both offsets, to 0.72 of the original combined (95% interval 0.66–0.78).
On the 63 steady tiles in the door area it fell from 10.99% to 7.68%. The share of those tile
averages outside 0.8–1.25 of the common control fell from 7.20% to 0.86%. At least one such tile appeared
in 46 of 128 cuts before and 12 after. This measures the input to RR on one static view. Overall uncut light
was 0.992 of the original. Early results vary. At offset 0 alone, frames 4–11 had 5% more spread.
At the same offset turning the rays alone left 8.02% late spread, changing the weights only on
the 256-ray passes with that turn left 7.75%, and including the ordinary passes gave 6.83%.

**On screen.** Four fresh starts of Chapter 2 in PT Performance, installed build and trial by turns.
Recorded six cuts each, the first 32 presents at 4K HDR. In shot 5 track the door groove along rows
680–759. Take the median luminance 18–31 pixels to its right, away from the title. All 1,200 depth
samples in the door strip matched within 1%. The largest step from frame 4 on was 2.1% and 2.8%
before, 3.6% and 4.1% after. Mean panel brightness in frames 28–31 was 0.603 and 0.698 nits before,
0.567 and 0.539 after. Neither pair reproduced the big jump. This is a check for visible regressions,
too few trials to infer how often a door changes through RR.

**Follow up separately.** The sixth cut showed brighter hair briefly in one run of each build. In
the 4K box (2560,930)–(2780,1050), median brightness in those runs went from 11.31 to 7.02 nits
and 9.60 to 6.13 in seven frames. In the other pair it went from 5.63 to 6.41 and 7.14 to 6.26.

### A bright patch on hair at the sixth cut (2026-12-26)

On the first 4K present take a wider patch across the hair, x 2400–2769 and y 943–1143. Decode HDR before
taking the pixel median. Green's share below uses the three channel medians divided by their sum. The
two brighter PT samples both look pink across the hair and neck. The camera is moving by frame four.

| Chapter 2, two runs per row | Median luminance (nits) | Green's share |
|---|---|---|
| Game lighting | 11.00 / 11.04 | 33.28% / 33.34% |
| PT before the sampling change | 6.65 / 11.81 | 33.14% / 28.97% |
| PT with the sampling change | 8.21 / 10.40 | 32.97% / 28.29% |
| PT keeping the game's direct lighting | 8.04 / 10.98 | 33.14% / 34.62% |

A temporary shader split the character's indirect light in each block of four 64-pixel squares.
Five starts, eight pixels left out around each edge. Everything on gave 8.15–9.45 nits, distant light
alone 8.27–9.62, nearby light alone 1.92–1.98 and neither 1.86–1.88. The direct pass stayed on.
The distant probes account for most of the light in this patch. **None of the five reproduced the
pink flash**, so this test cannot assign its cause. On three of the runs the game drew 24 lamps on
the first frame and we retained 11 more. All 11 were out of reach of the camera by at least 5 m.
Two of the eight diagnostic sessions had [a failed close](../../docs/one-addon.md#the-game-that-does-not-close-2026-12-24)
after the last frame. We included their measurements and counted both sessions as failed.

The [offline test](lighting-tests.md#replaying-the-december-23-captures) now records the three channels
as well as luminance. A uniform rise in light leaves the channel shares unchanged. Keeping both
measurements matters. With the sixth shot's 24 drawn lamps on the static Kalm view, daylight off,
one tile's red share rose 4.51 percentage points while its brightness was 0.953 of its settled value.
The brightest tile across those cuts was at 1.53 times its settled value in a different cut.

On the same view with its usual 39 lamps, 64 cuts each at seed 0, the largest **first-frame** change
of a channel's share on a steady tile was 1.92 points for a lamp reset with daylight, 4.49 with the
lamps alone and 5.17 after moving the probes away and back with daylight. With the sixth shot's lamps
the first two numbers were 1.95 and 4.51. These are measurements before RR, in a view about 1.6 m
from that cut's camera. The replay marks all the lamps as changed and holds the light sources fixed.
The real shot changes both the view and the sources.

**First trial.** A lamp reset can leave a long-lived probe with many rounds but very few samples of the new
light. While the lamp history was shorter than the daylight history, a trial gave each extra
256-ray pass its share by ray count once the lamp history exceeded four 64-ray updates. In the lamps-only
replay with the sixth shot's inputs, the number of cuts with any steady tile outside 0.8–1.25 of settled
light on frame zero fell from 31 to 7 of 64. Variation across cuts fell from 7.53% to 4.91%. Variation
in frames 4–11 rose from 2.51% to 2.75% while steps between those frames fell from 3.78% to 1.98%.
With the usual 39 lamps, outlier cuts fell from 28 to 11 on the first frame with the same tradeoff
later. Both comparisons use the same seed and geometry. The largest first-frame shift in channel share
fell from 4.51 to 3.62 points with 24 lamps and from 4.49 to 3.80 with 39. This test could not tell
how quickly the old light would go away when the actual lamps changed.

### Weighing the first lamp samples after a cut (2026-12-26)

A probe remembers how many passes have lit its cell. A lamp cut can leave that count and
the daylight intact while starting the lamp mean over. The next four passes trace 256 rays
each. The old count made the lamp mean treat those rays like a succession of early bounces
and favor the last set. On those extra passes, if the lamp history is younger than the daylight,
use the ray count after the first four updates' worth. The usual minimum response to changing
light still applies. The 64-ray passes, number of rays and daylight weights stay the same.

The [switch replay](lighting-tests.md#replaying-the-december-23-captures) runs the player's
lamp list and extra updates on Kalm. `shot_lights` switches lamps but omits the extra updates.
We alternated two lights with no shared color channels on all 39 fixtures. A preliminary
control still held blue from the daylight used to check the scene. Clearing the probes and
bounce cache **before each reference only** removed it. The largest trace of the old light
over all steady tiles and frames was 0.180% of its settled level before the change in weights
and 0.205% after. No subtraction of background light.

Each direction has 24 cuts at each of seeds 0 and 1000003. `cut_light.py --pairs` uses the
intersection of the old build's steady tiles across seeds and a common uncut scale for each
direction. The first column counts cuts with a tile outside 0.8–1.25 of its settled light on
frame zero. The other columns are RMS relative to that same reference, before RR. Each entry
gives the old weights followed by the new.

| Target, tiles | Cuts outside | Step 0 to 1 | Error 0–15 | Error 16–59 | Steps 0–59 |
|---|---:|---:|---:|---:|---:|
| Warm, 257 | 20 → 4 | 8.63% → 4.50% | 5.02% → 4.28% | 3.92% → 3.85% | 2.70% → 1.81% |
| Blue, 256 | 28 → 7 | 7.60% → 3.74% | 6.17% → 5.54% | 5.12% → 5.02% | 2.51% → 1.76% |

The **average** of frames 4–11 varied more across cuts, 2.44% → 2.89% for warm and
3.13% → 3.49% for blue. Individual frames moved less. The RMS error of those frames relative
to the controls fell from 4.52% to 4.10% and from 5.77% to 5.51%. The 95% bootstrap intervals
for the new to old ratio of RMS error across all 60 frames were 0.913–0.959 and 0.930–0.976.
Resample whole paired cuts within each seed. This tests the repeated view with artificial
spectra. It cannot predict the frequency of a flash during play.

Holding the **sixth shot's 24 lamps** fixed and marking them changed, 64 cuts per seed,
the first-frame count fell from 57 to 15 of 128. The largest first-frame change in a channel's
share against the pooled control fell from 4.33 to 3.31 percentage points. The step to the next
frame fell from 8.68% to 4.30% and the steps across all frames from 2.58% to 1.68%.
There is a cost. After the extra updates ended, RMS error rose from 4.37% to 4.53% in
frames 16–59 (ratio 1.037, interval 1.004–1.071). The mean light was about 0.6% lower then.
The error for frames 0–15 fell from 5.38% to 4.94%. Across all 60 frames it was a tie,
4.66% and 4.64% (ratio 0.996, interval 0.970–1.023).

For a screen check we recorded the opening of Chapter 2 with PT Performance and
`LampLog=3`. Each successful recording has 32 consecutive presents per shot at 4K HDR.
One additional control stopped at the recorder's 500 ms write limit before it reached
shot six. We discarded it and recorded a smaller area at native resolution in both builds
(x 1800–3839, full height). Lamp counts matched in all five completed runs, 24 drawn,
35 kept and 68 changes including departures. The view frame is the game's frame at
the cut, now in the log at `LampLog=2` and above. The capture's own counter is different.

| Weights, game view frame | First present on the hair, nits | Green's share |
|---|---:|---:|
| Old, 8016 | 9.66 | 34.29% |
| Old, 8103 | 7.92 | 34.15% |
| New, 8196 | 10.30 | 33.03% |
| New, 8209 | 7.88 | 32.97% |
| New, 8103 | 8.52 | 33.98% |

The two shots at frame 8103 share a rotation seed. The previous shot started at frames
7981 and 7979, so their lighting histories can still differ. The pink flash did not recur
in either build. Keep the weights for the smaller first-frame errors and smaller changes
between frames in replay. The cause of the rare color change remains open.

## The first frame in the inn (2026-12-26)

Chapter 2, the wide shot of the fireplace, desk and bed. The dots show for one present, including on the wall by
the door. This is separate from the rare second-long change on a door above. The controls used Combined `ea89d84`, RR Auto requesting
F on 310.9.16, 1920 x 1080 to 4K HDR. From the repository root with the analysis Python, use a new folder each time.

```
python tools/chapter_tour.py opening captures/inn 2 pt
python tools/chapter_tour.py cuts captures/inn build/inn.png --first 4 --count 1 --gain 2
python tools/chapter_tour.py specks captures/inn --cut 5 --box 24,1360,1360,1950 --squares 128
```

Check the shot first. Count a spot as in `film.py`, looking **forward** one frame. Every pixel in it must be more
than 0.05 PQ brighter than anything within 12 pixels on the next present. A connected patch over 80 pixels only
counts toward the area. Check both area and peak, since a filter can turn dots into much bigger flashes. The
right-hand sample is `3150,64,3550,895` and includes part of the chapter caption. The depth checks in the wide
view agreed within 1% at all 12,358 floor points, and at 98% or more of the 5,200 on the right.

| Lighting | Floor spots | Floor pixels | Peak difference, PQ x 1000 | Spots on the right |
|---|---:|---:|---:|---:|
| Game, twice | 0 | 0 | 9–10 | 0 |
| Default | 0 | 0 | 16 | 0 |
| Full RT | 194 | 4,364 | 255 | 87 |
| PT, twice | 237 / 224 | 5,350 / 4,797 | 203 / 198 | 91 / 95 |
| PT with eight diffuse rays | 170 | 3,730 | 218 | 3 |

The first PT run requested eight cuts. It timed out after seven, with all six consecutive frames of this shot
in the raw file. The second completed. On the next pair of frames they had zero and two spots on the floor.
For the game control, start the recorder with RR running and turn off the lighting for the capture step.
With lighting off from launch the recorder's key is inactive.

With `--set capture_test=18` the even squares kept the game's reflections and the odd squares
ours. Leaving out six output pixels at each edge, there were 0 and 82 spots on the floor, 41 and 36 on the right.
With `--set path_rays=8` the extra diffuse rays helped mainly on the right. A rough surface's reflection still
used just the first ray.

A first-frame mean of 25 rough reflection samples with symmetric depth, normal and material
checks kept the synthetic wall's reflected light within 0.04%, its sky weights unchanged. On screen RR showed a
bright square for a bright ray. The spot count fell to 105 but 34,904 floor pixels flashed, the peak rose to
0.419 PQ and the floor was 65% brighter than on the next present. Spacing the samples apart by three pixels
left broader patches. With the test squares reversed, both times the treated squares had more flashing pixels
(5,162 vs 1,659 and 12,171 vs 2,356). Neither filter goes in the build.

**Use all the rays already traced.** On rough nonmetals, `RoughRay` samples the diffuse and specular lobes
together. We kept only the first ray's specular contribution. Now each sample counts in both means. Sky misses
keep their share of the game's reflection. Only hits count toward the distance, weighted by their specular weight.
No extra rays or neighbours. This applies to PT Quality (four rays) and RT with reflections and GI Quality
together (two). Performance with one sample on the floor still has the issue.

In `fit_seen_test --part player`, a rough wall facing open sky, 9,360 pixels, the mean weight of the reflected sky
went from 1.0090 to 1.0181 and its variance from 1.1893 to 0.2996. The diffuse image matched bit for bit there.

In the inn, use `--set capture_test=8` for the old first-ray calculation, 24 for it on even squares alone or 40
on odd squares alone. Leave it unset for the new calculation. First compare within the same frame in PT with
`--set path_rays=4`, swapping sides on a repeat. Then use `--quality` with no ray override, across the full frame
in PT and with 24 in RT. Each pair below goes from the first ray alone to all rays. Leave out six pixels at
each square's edge in the split tests.

| First frame, floor | Pixels over 0.05 PQ | Pixels over 0.10 PQ | Peak difference, PQ x 1000 |
|---|---:|---:|---:|
| PT four, old even | 1,990 → 689 | 665 → 4 | 188 → 106 |
| PT four, old odd | 2,298 → 724 | 766 → 24 | 215 → 124 |
| PT Quality, separate runs | 3,999 → 1,267 | 1,289 → 13 | 185 → 111 |
| Full RT Quality, old even | 1,936 → 1,893 | 614 → 167 | 196 → 143 |

The very bright flashes shrink. There are still faint dots. In PT Quality the count of distinct spots went
from 179 to 152, in the RT squares from 87 to 125. In separate PT runs even the fourth frame differed by
19% in mean floor luminance. In the two split PT runs the first-frame means agreed within 3% between sides
and the fourth within 1%. Judge the size and peak of the flashes by the split tests. These recordings say
nothing about frame rate.

## The lamps' shadows in a cut's first frame (2026-12-25)

With traced global illumination the floor lamp by Cloud's bed shone through the post beside it in the first game frame
after the cut, as it does in the game without us. Path tracing was right at once, and the default (shadows and AO
alone) leaves these lamps to the game.

**Cause.** The lamps that the game gives no shadow get ours, the nearest first, as many as a budget of 32 lamps and
eight screens of their boxes allows (`lamps::NearestPick`). How near that is comes from the frame before. A cut's first
frame has none, and took the lamps in the order the game draws them: here 15, some of them in other houses up to 90 m
away, and the budget was spent before the floor lamp's turn. In Chapter 2's opening this left out up to seven lamps at
4 of 9 cuts, at two of them a lamp with the camera within its reach.

**Now** lamps within 20 m may take four times the count and the budget in such a frame, and only those. None is left
out at the nine cuts. The post's shadow is as dark in the first picture as in the fifth (7 against 47 on the lit wall
beside it, luminance x1000; it was 56). In the second frame the nearest are known and the budget holds again. The lamps
that lose our shadow with it are 13 m away and more in the inn, and the pictures do not show it. It costs the GPU about
1 ms, once a cut.

**Found by** reading SceneColor back before and after each lamp's draw in a cut's first two frames: the lamp's was the
one draw that ours had not replaced. A test pattern drawn by our own pass had shown nothing there, for the pass did not
run.

## Hair under our lights (2026-12-24)

**What the G-buffer holds.** Hair's G-buffer A is the normal across the strand that faces the view, normalize(V - T
(T.V)); stock Unreal 4 keeps the strand T itself there. The light shader finds T again as normalize(A (A.V) - V): in the
cabin that lies along the strands on screen (|cos| 0.96-0.98 at the median pixel, by the picture's structure tensor).
D is which way is out of the head: light from behind it falls off as (1 - (D.L)^2)^24, and light along the hair's edge
scatters by exp2(-12 (D.L)^2). The game samples its ambient light (SampleGI) about A at roughness 0.48, with nothing of
the head in the way. Its composite gives hair 0.67 x base colour of that, and of its reflection 0.12 x base colour and
0.785 x a specular term of F0 0.0465: about half of dark hair's ambient light is the reflection, a fifth of blond hair's.
So hair's rays for the indirect light and the occlusion leave about A too. Its reflection is off the same light
(`src/lighting/far_light.hlsli`), or it would keep the bake's level in a dark place.

**The light round it** (2026-12-25). In Kalm's inn Cloud's hair had a dark rim: 25 nits where the game has 67, and 53
for 121 in the middle of the head (path tracing; ray tracing's the same, by our indirect light alone). Hair's ambient
light by what was wrong with it, ours over the game's, on Cloud's head in the saved Kalm frame
(`tools/rdc/ambient_look.py`):

| | all | darkest painted quarter | strands facing away | sideways | to the eye |
|---|---|---|---|---|---|
| before | 0.59 | 0.31 | 0.30 | 0.66 | 0.62 |
| the painted shade with the game's bounce | 0.72 | 0.43 | 0.39 | 0.80 | 0.75 |
| and no ray into the head | 0.83 | 0.74 | 0.87 | 0.94 | 0.75 |
| and none stopped by hair nearer than 20 cm | 0.87 | 0.86 | 0.98 | 0.97 | 0.77 |
| (rays about D in A's place, own hair passed) | 0.72 | 0.62 | 0.62 | 0.75 | 0.70 |

- The composite multiplies the ambient light by a shade of the painted occlusion with the light that bounces about in a
  crease put back, by the surface's colour (`max(1, (AO x A + B) x AO + C)`). For our light we had left the second part
  out: `src/gpu/composite_patch.cpp` now repeats the game's own lines on the painted occlusion alone. Skin and cloth gain
  2 to 4% by it where they are painted dark, hair 20%.
- At a head's edge A lies along the head, and half of the rays about it ended in the hair behind the strand, nearly
  black. `CharacterRays` takes D for the geometric normal, so those are mirrored out of the head. Rays about D itself were
  flatter: they lose what the strands' lie shows.
- A strand's own hair took its light twice. The game's colour for hair is that of the whole head of it, with all the
  light that goes about in there, and how deep a strand lies in it is painted on it. Cards farther than 20 cm (another's
  hair, a tail over a shoulder) take their share as before.

On the street the head went from 0.91 to 0.93 of the game's (strands facing away 0.68 to 0.84), on the ship, where our
light is a quarter of the game's all round, from 0.26 to 0.27.

**Its shade.** The game's hair has dark strands between lit ones, from the shadow maps' cut-out cards. Our shadow rays
started 8 cm out (`HairBias`) to miss the cards round them, and with them went all of that: Cloud's fringe 11-32% over
the game's in the first frame, and flat. Rays now start 0.3 cm out, and each cut-out card of a character on the way takes
a share of the light instead of all of it (`HairLayerLight` is what one lets past, `src/lighting/hair_light.hlsli`). A cheap
stand-in for light that scatters through a lock: the shade deepens with the hair above. Four boxes on Cloud's hair,
the cut's first frame (the game 226 307 658 363):

| A card lets past | shaded fringe | lit fringe | side lock | behind the ear |
|---|---|---|---|---|
| all of it for 8 cm, then none (before) | 274 | 351 | 706 | 402 |
| 85% | 263 | 342 | 728 | 413 |
| 60% | 233 | 303 | 717 | 406 |
| 35% | 219 | 288 | 707 | 400 |
| 60%, from 0.3 cm (the default) | 229 | 289 | 700 | 382 |

The first three rows with a card start 1 cm out. At 35% the fringe reads as one dark mass, at 85% it is flat again. From
0.3 cm the two bright locks lose half of what they had over the game (the cards right in front of them now count), with
no more grain.

**Skin and eyes behind it.** A ray from a cheek or an eye to a light went through the character's own fringe as if each
card were a wall, so a face under loose hair had hard dark shapes on it. The same rule holds for them now
(`TraceThroughHair`, all four light shaders): each card takes its share, and solid things (a head, a hand, a collar)
stop the light whole. The bounced light's rays from skin, eyes, hair and brows pass a card by the same chance. An
occlusion ray counts only the cards before the nearest solid thing. A ray query meets things in no order, so where it
counted a card beyond that thing it goes again as far as the thing alone (`OpenThroughHair`).

**Sunlight through hair onto skin and eyes** (2026-12-29). The rule above gave one thin strand and the middle
of a dense lock the same 60% transmission. Below half opacity the whole texel passed the sun. Changing 60% to
another constant leaves those holes and still gives all the other texels the same shade.

A check on the 23 December face capture used the skinned character meshes marked as casters, with the captured
red channel of each model 7 hair mask sampled bilinearly. For each of six hypothetical light directions the
test traced 20 cm from skin and eye pixels facing the light, excluding rays blocked by solid character geometry.
Of 349,882 such rays, 8,233 lost over 2% of the light to hair. Of those, 1,405 passed every old mask. The product
of the uncovered fractions at the hits gives a reference for retaining the artist's opacity. Across those 8,233
rays, the old rule passed 40.4% on average, a fixed 35% per layer passed 27.3%, and the textures gave 16.35%.
Four bits per texel with bilinear filtering gave 16.24% and cut the mean absolute error from 24.0 to 0.6
percentage points, including the existing stop below 1/32.

`CopyMask` keeps the usual binary mask and packs those four bits into the next four 32 KiB slots of the same
pool in the same dispatch. Only a skinned section identified as hair in the base pass gets those slots. If a
shadow draw came first, its ordinary mask still works until the base pass and space are available. A sun ray
from skin (3, 5) or an eye (9) in both the separate shadow pass and path tracing multiplies the light by one
minus the filtered opacity at each such hit. An uncovered spot passes everything. Lamps, the hair's own light,
bounced light, AO, cloth, brows as casters and the separate strand atlas keep their previous rules.
`fit_seen_test --part lighting` exercises the copy, wrapping, interpolation, one and three layers, empty and
solid texels, a solid blocker beyond the hair, a short pool, lamps and the hair's own shade on the GPU.

Six separate 52 s runs from Chapter 7's opening, 4K with RR, frame generation off. In one second of Yuffie's
close-up, track the eye and headband and take the median of a patch's mean video luma over distinct frames.
The values below are 8-bit video levels after the recorder's tone mapping at gain 0.75.

| Lighting | Frames | Temple under hair | Under fringe at brow | Exposed cheek | Hair |
|---|---:|---:|---:|---:|---:|
| Path tracing, old | 30 | 126.9 | 130.3 | 189.4 | 82.5 |
| Path tracing, old again | 29 | 128.1 | 130.4 | 189.4 | 82.9 |
| Path tracing, new | 30 | 99.0 | 105.6 | 189.3 | 82.6 |
| Shadows and AO, old | 43 | 69.4 | 89.1 | 155.2 | 33.0 |
| Shadows and AO, new | 42 | 67.1 | 87.9 | 155.2 | 32.7 |

A sixth run marked where the two rules differed by over 0.04 of the scaled sun on the **same** path-tracing
rays. It picked out the locks across the eye and nose and left the exposed cheek clear. The changed builds
peaked at 1,309 mask slots in path tracing and 1,601 in shadows and AO, of 2,048. No sections were logged
as left opaque for lack of space. Shadows and AO used a 150 cm radius.

`tools/measurements/moving_grain.py` measured changes in fine detail after accounting for motion, at full resolution on
the five unmarked films. The largest changes away from cuts were on moving cloth. In the second around the
matched picture, the mean change in the tiles across the brow was 2.39 and 2.38 video levels in the two
old path-traced runs and 2.20 with the change. Shadows and AO went from 1.37 to 1.35. The local recordings,
probe and frame numbers are in `captures/hair/suncheck/`. These runs measure the look in this scene only.

**Cut-out cloth is no hair** (2026-12-25). In Chapter 14's helicopter a hooded man's lining shone, 15 to 22 nits where
the game has 1.5: the hood's edge is frayed, so its section is drawn cut out by a mask, and every such card of a
character let 60% of a light past. What a section is the game says in its base pass: the shading model its pixel shader
writes (`DrawLayout::model`, read from the shader's text once: 7 hair and fur, 8 cloth, 1 brows, lashes, stubble and
some jackets). A character's cut-out section that is not hair has bit 31 set in its mesh record (`kAlphaClothes`,
`src/lighting/alpha.hlsli`).

That is not cloth yet: fur is model 8 as well. The mask tells them apart. Strands are a few texels wide with nothing
between them, cloth is there all over. Of what the masks of the cabin's frame keep, whole words (32 texels beside one
another) are:

| Sections of capture 20426 | whole words |
|---|---|
| cloth and jackets (eight) | 87 to 100% |
| fur (Red XIII, Cait Sith; both of its textures) | 0% |
| stubble, brows, lashes | 0% |
| three more | 58 to 71% |
| hair (model 7, told by the model) | 0 to 24%, the caps of passers-by 28 to 74% |

So such a section stops the light whole where the whole word is there, however near, and is strands elsewhere: a hood
with a frayed hem is solid but for the hem. The other half of that lining's light is another section's ("How far short of
a lamp a shadow ray stops"). Both together, in nits: the lining 0.52 to 0.61 in path tracing and 0.40 to 0.54 in ray
tracing where the game has 0.71 (before 15 to 22), the cheek beside it 2.1 to 3.9 and 3.2 to 3.3 (the game 4.4 to 8.6).

**Fur is cut out twice** (2026-12-25). Red XIII had black patches and Cait Sith's moogle was black in the folds: their
cards were walls to every ray. That shader multiplies its opacity from two textures:
`Material_Texture2D_5.r(first UVs) * lerp(1, Material_Texture2D_20 or _21 (third UVs), Material_Texture2D_8(first UVs))`.
The first leaves a card nearly whole, the second is an atlas of strands, and the third says where they are (white in every
case seen). What is left of the cards' surface, by the game's own textures (60,000 points a section, capture 20426):

| Section | the first alone | the atlas | both |
|---|---|---|---|
| Red XIII's coat (24,854 triangles) | 1.00 | 0.44 | 0.43 |
| his head (9,264) | 1.00 | 0.41 | 0.41 |
| the moogle (1,016) | 1.00 | 0.37 | 0.37 |
| Vincent's cloak (20,968, an atlas all white) | 0.92 | 1.00 | 0.92 |

- A cut-out shader binds the second and third exactly when it has this formula: seven pipelines in the cabin's frame,
  none in Costa del Sol's. The base pass keeps a pixel where the opacity is over noise x 0.998 + 1/512, the shadow pass
  from one half on.
- The third UVs are `ATTRIBUTE7`, `R16G16_FLOAT`, 8 bytes behind the first in the same stream.
- Our scene holds three masks for such a section, one after another in the pool (the mask, where the strands are, the
  atlas), and two UV slots a triangle (`kAlphaStrands`; `tests/strands_test.cpp`, `tools/rdc/export_strands.sh`).

**Brows, lashes and stubble.** To the game they are ordinary surfaces: shading model 1, no metal, roughness 0.5-0.67,
normals some 45 degrees off the skin's, and nothing in the G-buffer that says whose they are. Our path traced direct
light therefore lit them as scenery: one lamp picked a pixel, and a hair card in the way blocked it whole. The strands
of a brow face one lamp or another by turns. In raw lighting, with a character before one of the cabin's two lamps, every
pixel that had drawn that lamp was black, and Ray Reconstruction made a blotch of the brow. Our scene gives them away:
the camera's own ray, from 3 cm before the drawn depth to a millimetre past it, meets a character's cut-out section that
is no hair to the game, at a place where its mask is torn (`src/geometry/body_marks.hlsl`; the toggle `blockers=3` shows the marks).
That finds fur as well, and the skin seen between the strands. (The first rule, skin or an eye among twelve pixels round
it, could not: fur has neither near.) Marked pixels are lit as hair and skin are (`BodyPixel`). Brows and lashes cast
nothing in the game, so they are in our scene for this alone, in every mode. Once a view, a bit a pixel, behind the scene
fit's verdict, a buffer every light pass has at hand: 0.09 to 0.18 ms.

**A lamp's wide disc.** A game lamp is a sphere of 60 to 120 cm, a few metres from the face. Something before a tenth of
it hides it from every tenth pixel, when each has one ray to a random point of the disc. Three kinds of pixel show it:
- Hair and brows, which nothing blurs: Ray Reconstruction makes blotches of single black pixels. They take two rays to a
  lamp, to opposite points of the disc: where a straight edge hides less than half of it one of the two sees the lamp,
  and no pixel goes black.
- An eye's highlight, a few pixels that show the lamp itself, which one lash switches on and off: eight rays.
- Skin's shine. The subsurface pass blurs the light on skin and leaves its shine alone. Along the edge of a lamp's light
  on Cid's nose single bright pixels got through Ray Reconstruction, and the motion blur drew them out into lines, in
  every mode. With the lamps' shadows off they are gone, and at four rays a pixel too, so skin takes four in every frame
  (`SubsurfaceLampRaysShift`; with path tracing to its two strongest lamps, `BodyRaysLog2`). The sun's edge there was
  clean at one ray: its disc is small. Four to the sun as well cost 0.3 ms in a close shot and showed nothing.

The toggles are `hair_pairs` and `skin_rays`. What did not help the brow, each filmed on Cloud's: less noise in the
bounced light, a start farther out along the hair or toward the viewer, aiming at the lamp's middle in the RT modes
alone.

**The eye's own shadow.** The game darkens the eyeball under its lids with a short march through the closest depth
(eight steps over 2 cm toward the light) inside its light shader, and our path traced direct light had left it out:
Barret's eye glowed white in the dark of the cabin, and Cloud's had a second highlight on the lid's side.
`EyeContactShadow` (`src/direct/direct_light.hlsl`) is that march. Rays do not replace it: the lids are thinner than the
offset a ray needs to leave the eyeball.

## Light from real sources alone (2026-12-28)

The user's goal since 2026-12-27: a game that looks as if it had been designed around path tracing. [The look](look.md)
has its rules, the user's rulings and its checks. This is how they are built and what was found on the way. It is in the
lighting's own build alone.

**What was wrong.** The artists lit their rooms by a bake, which comes from everywhere at once, and gave the lamps in
them what a real-time renderer can afford. In Kalm's inn, where the picture's white is 128 nits, a wall lamp has 47 cd
and ends after 1.5 m. A third of the bake lay under our light at first, then what a room lacked of half of it (`fb5aecf`
and before). Both made up light that nothing in the place gives. The user on the inside of Chapter 9's buggy, which that
light had filled: "not to make a part of a buggy that should be black be not black". Then on what was left of the bake,
as a bound and as a sign of what is indoors: "Get that out of your damn head." It is out of the code: nothing reads it.

**What gives light now**, the same in path tracing and in ray tracing:

1. *A lamp is as strong as the camera makes it look* (`src/lamps/lamp_lift.hpp`). It has a second light of its own colour
   beside the game's. Both together have up to 32 times the game's strength, but no more than 1,600 cd and 12 cd for
   each nit of the picture's white. The second light reaches as far as it would give a white surface 1.5% of white, 8 m
   at the most, and comes from a source of 45 cm, so that the wall right behind the lamp does not burn out. It comes
   with the bounced light (`src/indirect/path_indirect.hlsl`, `AddedHere`: four lamps weighed a pixel, a ray to one). The direct
   light and the highlights in it stay the game's.
   *It gleams* (`src/lamps/lamps.hlsli`, `AddedSeen`): what of it shines in wet stone, boards and metal comes with the
   reflections, by the same ray, from a source as large. Without it the floor of the mine lay matt before its lantern.
   *Which lamps:* point lights from warm to white and no larger than a fixture (25 cm), all of it where their own light
   ends within 3 m, none from 5 m on. In the game's levels the lights that hang on a fixture's mesh reach 2.5 m at the
   most, those placed by hand to light a room 2.4 to 7.5 m. Lamps of one kind within 2.5 m of each other share the
   strength, or a chandelier's bulbs would each get all of it.
   *A fire gets four times what a lamp gets*, all three bounds, from a source of 90 cm (`Fire`). The artists gave the
   inn's hearth 39 cd, less than its wall lamps, and burning wood is as bright as many bulbs. Nothing in a light says
   what it is. So a fire is told by a colour with no blue in it, by a reach over 60 cm, where a candle's light ends, and
   by a source of 3 cm or more, for bulbs and lit plates are given as points. Of the small point lights in the game's
   lighting levels (193, read with `tools/ue_export`) that finds 202. 173 of them are called fire or torch, out of 189
   of that colour and reach. What burns at 2,200 K stays a lamp (181 flames of the Temple of the Ancients), for the
   lamps of the ship's deck are at 2,300. A few oil lamps count as fires. Of the 453 small point lights drawn in the
   saved frames those are three of Kalm's, one of them on the inn's piano, and five of the ship's lower deck.
   *For people both are weaker* (`src/indirect/path_indirect.hlsl`, `kPeopleMost`; `src/lamps/lamps.hlsli`, `HeldTo`). A room needs a
   fire as strong as it looks, and that burns out whoever stands beside it. So in the pass that lights people a lamp's
   second light brings a surface that faces it at the most 0.8 of white by its strongest colour: half of that as it
   comes, of the rest ever less. Measured on Cloud's skin in the saved inn, which shows his arms from behind, with a
   fire like its hearth at half of today's strength set beside him (`ambient_look.py --option=--more-lamps=FILE`), in %
   of the skin that is over white in its strongest colour (in the game's picture, without that fire, none):

   | The fire's distance | 0.5 m | 1 m | 1.5 m | 2 m | 3 m |
   |---|---|---|---|---|---|
   | without the limit | 70 | 65 | 65 | 59 | 30 |
   | with it | 0.1 | 0 | 0 | 0 | 0 |

   The limit is on the lamp, before the angle. Put on the light that arrives it gave every part of the arm that saw the
   fire at all the same light, and the arm was a flat orange shape. With 1.0 of white 3% of the skin is over white at
   1 m, with 1.2 18%. People in the four saved scenes have the light they had (their skin within 1%), and it costs
   nothing that shows over three rounds by turns.
2. *What shines in the picture is a lamp, also where the game has none for it* (`src/lamps/lamp_scan.hlsl`,
   `src/lamps/found_lamps.hpp`). The ship's hall has twelve chandeliers, the brightest things in it, and no lamp of the game's
   in them: their light is in the bake alone.
   *Finding them.* After the base pass and before the first lamp the game's picture holds what glows by itself and
   nothing else. So each frame a pass goes over a quarter of its pixels and adds the light of all that is over half of
   white, 5 nits at the least, to its cell of the world (50 cm). A few frames later the CPU has the cells. Those within
   a metre of each other are one lamp. It counts once it has stood still for eight scans, two after a cut: what glows in
   a hand or on a cart is no lamp of the room. It is forgotten when the camera has seen its place dark twelve times in a
   row, not when somebody walks before it (`Look` asks 16 points of it what stands in the way).
   *As strong as it looks.* A lamp's glass is a few times as bright in the picture as white is, a real one hundreds of
   times. So it has 24 times what it shows, if it is as small as a shade (350 cm2 or less). A larger one has more, but
   by its width alone, up to a chandelier's 0.6 m2, and from there on ever less: at 4 m2, a window's size, what it
   shows. It reaches as far as its light is seen, 16 m at the most, for a hall is lit by a few chandeliers high up. The
   source of a strong one is as large as keeps what is right beside it to 60 lux for each nit of white.
   *What the game's own lamps in its place give* comes off, all its lights within 120 cm, spots too. In the Mythril Mine
   a lantern's lamp hangs 49 cm beside its glass, others of its kind up to 66 cm.
   *The others of its kind.* A place hangs up one lamp many times, and the one over Cloud's head is in no picture. So
   the GPU names what most of a lamp's bright pixels lie on, and every other piece of that mesh is a lamp as strong,
   though nobody has seen it lit. For a piece of the environment those are the scene's instances of one mesh. The
   chandeliers are props, and our scene has a prop only while the game draws it. But the game's own table of its props
   has them all (`View_PrimitiveSceneData`; rows 0 to 3 of an entry's 28 are its place, the xyz of 23 and 24 the box of
   its mesh). A copy of what is needed of it is taken twice a second (`src/geometry/draw_geometry.hlsl`, `ScenePlaces`), and
   props of one box are of one mesh.
   *Wrong ones.* Where our scene lacks the lamp itself, something close behind it was taken for it: in the mine a
   lantern 29 m away gave its name to a piece of the wall, and 18 bricks were lamps for a while. So what a lamp is named
   by has to have at least half of its bright pixels at their very depth, 1.5 cm and 0.05% of the way. And the first
   copy that the camera sees dark takes all those with it that nobody has seen lit. Before this, warm glowing props lit
   the room with up to 8 times the glow we had learned of them (glow lights, out of the code since). That missed what
   the game does not draw and what our scene lacks. In the game the hall stayed dark with it.

3. *The sky is as bright as one under that sun is* (`src/atmosphere/sky.hpp`). How bright follows from the sun's height (the
   Illuminating Engineering Society's formulas of 1984, a clear sky with a few clouds), and from how strong the game's sun is
   beside a real one of that height. Against the skies that the game draws in eleven chapters it is within a factor of
   1.5 in the mean. *Without a sun*, by night and in the rain, it is what the picture shows (`src/atmosphere/shown_sky.cpp`): 64 x
   40 points of the finished picture just before Ray Reconstruction, those with nothing before the sky, the mean of
   their logarithms. *With clouds before the sun* that is the sky too (since 2026-12-29): the sun of Chapter 1's
   outskirts has an eighth to a fifth of its strength and the sky almost all of its own, so ours had less than half its
   light. What tells clouds from a clear evening is where one looks. By the sun a clear sky is up to five times its mean,
   away from it half of it, so each point is weighed by what the CIE's clear sky has there (`src/atmosphere/sky_shape.h`). By that
   the game's clear skies come to 0.5 to 1.7 times what their sun gives (eight chapters), its clouded ones to 2.4 on
   Chapter 5's ship and 8 in the outskirts, seen away from the sun. Clouds count from 1.74 times on and wholly from 2.4,
   by the most that any view of the place has shown. What the picture showed is forgotten at a load, at a cut to another
   place and under another sun, and as long as none has been seen it is dark. A light from below the ground is no sun. NPC Motion hands us the picture (`ff7r::links::SceneShown`). Its list and that list's device
   are ReShade's own, not the game's: a heap made by the game's device ended the game at its title.
4. *Daylight indoors is shown as an eye used to the place sees it* (`src/indirect/probes.hlsl`, `Eye` and `EyeSettle`;
   `src/lighting/day_light.hlsli`). A room by day has a hundredth of the light outside, and to someone in it it looks lit. A
   picture has one exposure and cannot do that. So the day's light that has come in by the sky or by a wall is shown up
   to 8 times as strong, by one number for the whole view:
   - *What it goes by.* Rays from the camera all round, each with our own light where it ends. So a turn of the camera
     changes nothing. The number is the least that brings the mean of their stops to 0.18 of white in the open by day,
     and in a dimmer place to as much less as eyes and photographers leave it dimmer (Krawczyk and others 2005: a mean
     of 1 nit to a third or so of that).
   - *What it leaves alone.* The sun's own light, the sky itself, lamps, fires and what they light. What already lies bright in the day is
     hardly raised (`EyeRaiseOf`: the raise goes out toward a quarter of white), so the ground outside a cave's gate
     does not burn out. A mirror shows what it shows raised as that place is. No light on its way is raised, so nothing
     feeds on itself. For that the probes and the cells keep apart how much of their light is the day's.
   - *In time* it follows within a second, and after a cut it is there at once.
   - *It closes too*, to an eighth. Right after a load the mine's gate was a washed-out picture: the game held its white
     at 6 nits there and the daylight that our rays brought in lay above that. Open country lies 2 to 3 stops round
     white by the game's own exposure, a room or a cave with daylight 5 to 12 above it: from 3 stops of the sky over
     white it may close, from 6 as far as it goes.
   - *The lamps' bounced light too* (`EyeLamps`, 2026-12-29). Only the day's was raised, for a room by day was the case
     at hand. Deep in the Mythril Mine, with a lamp at every turn, people stood black before black walls, the eye wide
     open (8 times) to a day that was not there. With all that comes off a wall raised it opens 1.2 to 3 times there.
     What lies under 0.25 nits goes from 16 to 11% of the picture, 11 to 5% and 17 to 10% in three views, the brightest
     hundredth stays (125 and 126 nits). The ship's hall goes from 6.1 to 8.9 nits at the median (5 to 7 times), Kalm's
     inn from 3.7 to 4.8 at its darkest, and Costa del Sol by day stays as it was to 0.1%. Both modes agree (19.0 and
     19.1 nits in the hall, 15.1 and 15.1 before), and the dark is as steady as it was: 0.2% from frame to frame. An eye
     that closes closes to the day alone.
   - *In a closed ride* whose walls move with it the probes have the day outside. How much of the day comes past what
     moves tells that (`EyeEnclosed`).
5. *Light passes the back of what the game draws from its front alone.* The portholes of Chapter 12's aircraft are holes
   in the lining of its cabin. The hull's skin is whole 10 to 15 cm behind them, and the game leaves out faces seen from
   behind. Our rays stopped there, so no daylight got in at all: without the artists' fill lights nine tenths of the
   picture was black. A draw's record says now whether its pipeline culls (`DrawRecord::one_sided`), its instance is met
   from both sides unless it does (`kBothSides`), and light's rays pass backs (`kAsDrawn` in `scene_rays.hlsli`). A
   set's one-sided sections get an instance of their own. People stay closed, or light leaks into their eyes and mouths,
   and the level does, where a back means that the ray began inside something. The hardware does it at no cost.
   - *A crack is no window.* Under the cabin's ceiling a pipe then lay in full sun (561 nits; the game's picture has
     none) by the gap between lining and hull, and claws and boot soles shone where they touch the floor, for just under
     that nothing shut the daylight out. So from where a ray crosses the hull four rays go back beside it, 18 cm to each
     side (`ThroughCrack`). Where they come upon the lining's or a floor's outside there is no opening, and shut on two
     opposite sides it was a crack, which brings no light. These rays meet one-sided things alone (an instance mask bit,
     `kOneSided`). A plain distance did not do: a back nearer than 40 cm shut out most of a porthole's light as well
     (the cabin's median 1.3 nits in place of 24 to 58), and at the cabin's rear the hull is farther off than that.
   - *In a cut's first frames* no cell of the cabin has its light yet, and the wall that a ray's wall sees had none: the
     cabin was 12% too dark for two frames. Up to four walls in a row pay for themselves then (`kMovingFirst`): 4%.
6. *The artists' lights and dimmers for a shot are not followed.* Beside the cast of a cutscene stand broad spots that
   no lamp in the room gives and that cast no shadow (`lamps::Lamp::FromNowhere`): our light leaves them out. They also
   take the sun off their cast for a shot ("The sun's dimmers"): in ours it shines on whom it reaches. In ray tracing
   the game draws the sun itself and dims it by a number in its View, so that draw is recorded with a copy of the View
   in which the number is 1 (`DrawWholeSun`), where our scene fits the view.
7. *Hair's highlight is a strand's* (`HairGleam` in `src/direct/direct_light.hlsli`; the masks of ray tracing:
   `src/lighting/hair_gleam.hlsli`).
   **Black hair in the sun** is grey in play and near blond at sunset, once the sun is whole on the cast in cutscenes
   too (Chapters 4 and 7). The game has it so in play: Yuffie's and Tifa's hair is grey in Costa del Sol's sun. Part of
   that is its highlight, a lacquered card's. Beside a physical fibre (Chiang et al. 2016, its energy checked at 0.986),
   light and eye on one side, base colour 0.019, in % of what a white card gives back that faces the light:

   | Roughness | The game's mean, brightest 1% | Fibre | With the highlight levelled off at 12% |
   | --- | --- | --- | --- |
   | 0.42 | 2.9, 29.5 | 2.4, 9.6 | 2.1, 10.7 |
   | 0.50 | 2.9, 18.6 | 2.4, 9.6 | 2.3, 9.3 |
   | 0.55 | 2.8, 14.2 | 2.4, 9.6 | 2.3, 8.3 |
   | 0.80 | 2.3, 5.3 | 2.4, 9.6 | 2.1, 4.7 |

   So the highlight h becomes h / (1 + h / 12%). Blond hair is mostly its scattered light and stays nearly as it was. A
   fibre with the light behind it is far brighter than the game's hair, which gets nothing from there; that is left
   alone. Ray tracing's sun and shadowed lamps are drawn by the game, so its masks take the share that is left. In the
   game this darkens the band of the highlight by about a third and nothing else. The rest of the pale look is the
   hair's own colour, a middle brown that dim light hides, and stays. Nor is the shot exposed too high: sunlit skin has
   140 to 217 nits there, and 277 in the game's own picture in play.
8. *Reflections show our own sky* where a ray meets nothing. It was the game's reflection captures, which are baked too.
   Rough surfaces have a quarter of the noise they had with those (a variance of 3.6 for 13.3).

**The level at once.** Our scene used to have only what the game had drawn. Right after a load in the Mythril Mine that
was 13 of 25 groups, and the day outside came in where a wall was missing: the picture's mean was 355 nits, far over the
game's. With the bake no longer there to hold it back, the copy itself had to be whole. The game keeps every group of
the loaded level in the batches that its culling pass goes through, drawn or not
(`CullMassiveEnvironmentControlPointsCS`). How many a batch holds is in that pass's `$Globals`, in one of five rows from
byte 432 on, by the variant of the shader (`ff7rt::kHeldFrom`, `HeldGroups`). So the survey (`src/capture/game_survey.hlsl`) now
takes all groups of a batch, not those that the culling left. The mine has 44 to 58 nits right after the load.

**In the game** (2026-12-28, 4K, DLSS Performance; mean and median in nits, then the share under 0.25 nits):

| Place | Game | Path tracing | Ray tracing |
| --- | --- | --- | --- |
| Kalm's inn, the cutscene | 12.2, 5.47, 2.5% | 14.1, 2.76, 7.3% | 14.9, 3.03, 7.0% |
| The mine's gate, the cutscene | 13.4, 5.25, 3.8% | 39.4, 8.85, 2.3% | 40.0, 8.75, 2.2% |
| The buggy's cabin | 20.0, 4.27, 7.6% | 24.2, 4.94, 18.5% | 24.0, 4.88, 18.5% |
| The buggy from outside | 56.6, 27.7, 1.2% | 64.1, 36.2, 1.7% | 63.6, 35.3, 1.7% |
| The aircraft's cabin | 4.6, 1.50, 1.7% | 7.0, 0.80, 18.6% | |
| The ship's hall, Cloud from behind | 12.4, 4.72 | 16.3, 6.28 | 16.3, 6.29 |

The openings of Chapters 2 to 14 ran through without a crash, eight moments each in each mode. A chapter's mean light
is 0.95 to 1.46 times the game's but for Chapter 2 (1.27 and 0.78: the two modes caught other moments), 13 (0.96, 0.87)
and 3 (2.45, 2.12: the mine, where the day through the gate gets as far as rock that the game leaves black).

**What still leaks:** a line of sun along a pipe under the rear of the aircraft's roof. The canvas there ends as far
from the wall as a small porthole is wide, so a rule that shut it would shut portholes too.

**What it costs** (the saved frames by turns, against `b97381d`, ms): the inn 0.5 to 0.6 in path tracing and 0.4 to 0.5
in ray tracing, the ship's hall 0.6 to 0.7 and 0.4 to 0.8. Path tracing's direct light in the hall cost 0.3 to 0.4 more
until the lamps got a second grid round the camera (`BuildGrid`: 20 cells of 1.5 m a side, looked in first; the wide
one's cells are 5.3 m there and list 75 lamps with a light beside their own, the near one's 44). Both take 0.1 to 0.3 ms
of the processor. A trial of the near grid alone looked twice as good, for it left out every lamp past 15 m. In play the
hall comes to 923 known lamps, not the saved frame's 529, and the near grid's lists ran over: it takes 16 cells a side
then, or fewer, and is not left out.

**What a ray meets of a body is lit as it faces.** A hit on a character or a prop used to count as facing the ray. The
hall's carpet is a prop, and a ray from the wall lit it as if it stood upright. It has its triangle's facing now
(`src/indirect/gi_light.hlsli`, `HitNormal`), strands of hair excepted, whose cards lie any way. A test measures what it does to
people and props that their own first rays meet them too: in Kalm's street their light went from 0.985 to 1.008 of the
light without, and 4.1% of their pixels are over 1.25 times as bright, 0.8% before. Against rays of each hit's own that
light is 0.995 to 1.000, so the new facing is right, and the test's limits were set anew
(`tests/probes_pixel_test.cpp`).

**The colour of a lamp.** 4,073 of the 8,209 small point lights in the levels have neither a temperature nor a colour of
their own written there, those of the ship's deck among them, so what they are can be read from a drawn frame alone. The
game's colours for a temperature, green and blue over the red, as its lamps are drawn: 1,800 K 0.25 and 0, 3,000 K 0.58
and 0.22, 3,200 K 0.63 and 0.29, 3,500 K 0.70 and 0.39, 4,000 K 0.81 and 0.58. That is about 1.2 times Unreal's formula.
The temperature counts even where the export does not list `bUseTemperature`.

**Tried and dropped:**

- *The bake as a net*: what a room's own light lacks of half of the artists', from their bake (`fb5aecf`). It lights
  what no light reaches. The inn's floor under its beds was as bright as the bed.
- *The bake as a bound on the day* (2026-12-24 to 28). It held back daylight that came in by holes in our copy of the
  level. The holes were ours to close ("The level at once").
- *A fire as strong as a lamp.* On the saved frame, at half of today's strengths, the floor 1.5 and 2 m before the inn's
  hearth has 22 and 24% of white then, the redrawn one 37 and 44.
- *A fire by its colour alone, up to 2,200 K.* By the levels nine in ten of those are flames (1,758 of 1,949, most of
  them candles). But 151 of the 307 small point lights drawn in the ship's hall are nearly as orange. They are lamps,
  and the levels do not give their colour.
- *Raising the day on its way from wall to wall*, as the rule of 2026-12-24 did. Light raises itself.
- *The day raised by one fixed factor*, 3 to 24 times. Six looked most like a room by day in the inn, and it is far too
  much in the open.
- *The lamps' second light in the direct light.* Ray tracing leaves that to the game, so the two modes would differ, and
  it would have highlights that the artists never gave it.

## What the cast is lit by (2026-12-24)

The user's ruling of that day: not a raw mode beside a matched one, but one look, and both modes have it. What lay under
our light then, a third of the game's, is gone ("Light from real sources alone").

- **By how much.** `BouncedLight` (0.5 to 4) multiplies what is shown and what a mirror shows of it. The sun, the lamps and
  what glows keep their level.
- **The game's second ambient light** (`AmbiguousLightA` and `B`, added in the composite) stays as the game has it. It is
  a 1x1 dummy in most frames. In two of ours it is a picture: a soft orange light on Red XIII, from his tail's flame, so
  it has a source.

## The sun's dimmers (2026-12-24)

The game's light shader dims its sun twice (`src/direct/sun_scale.hlsli`). Path tracing, which draws the sun in its place,
follows the second:

- **On marked surfaces** (32 in G-buffer B's alpha byte) by `View_LightModifierDirectionalLight` (View +3012): the
  artists take the sun off the cast in a shot, shot by shot. Chapter 4's opening has 0.50, 1.00, 0.00, 0.65, 0.80, 0.60
  and 0.10 within a minute.
- **By fog region** (`View_FogContextLightContext`, +3856): 0 in the Mythril Mine. With one region it is the whole
  view's. Of several, spheres round the camera, the game draws one a pixel by its blue noise, each as likely as
  `min(|b - root|, |b + root|)`. Ours is the mean of that draw.

The first is an artist's hand on the light and no thing in the place, so since 2026-12-28 neither mode follows it ("Light
from real sources alone", point 6). A face in Chapter 4 has 2.5 times the game's light then (738 against 294 with it,
x1000). The second says where the camera is, inside a mountain.

The bounced light takes neither. The region says nothing about the place the ray meets. With its 0 everywhere, the
ground outside the mine's gate lay in the light of a blue sky alone, and so the hall behind it was lit blue.
`sun_scaled=0` in a capture sequence leaves all of this out. The add-on's log names the values as they change.

## The game's bake (2026-12-24)

`SampleGI` (`RenderQuantizedPrecomputedLightCS`) lights every pixel from a bake of light probes: up to 256 grids of
blocks of eight probes, each a colour and how bright a surface there is that faces +x, +y, +z, -x, -y and -z. Our light
takes its place in the picture and reads nothing of it. How it is stored, and our reader of it that was right to 0.05%
of the game's, are in the history (`git show fb5aecf:RayTracing/docs/recon.md`, `fb5aecf:RayTracing/src/bake_grid.hlsl`).

## The probes' memory (2026-12-24)

The party glowed in the Mythril Mine for up to two minutes after a load. The light that had come in while half of the
mountain was missing was gone in seconds, and the probes still had it.

- **The old rule** (`kAdaptive`, session 41) slowed a texel down by the spread of its updates about a second, quick mean.
  A change of the light is a spread too. So the more the light changed, the longer the texel kept the old one.
- **The rule now** (`src/indirect/probes_common.hlsli`, at `kNoiseTarget`; `Blend` in `src/indirect/probes.hlsl`). A texel keeps w, how far
  the mean of its last 33 updates or so is from it, and u, the spread about that mean. The share kept is 1 - 2t^2/u. Once
  w is beyond five times its own noise and a tenth, the light has changed: the texel goes to what the window saw and
  learns again as from 16 updates.
- **While it learns** its n-th update counts 3/(n + 3), not 1/(n + 1). Each update holds one more bounce than the last,
  so the later ones are worth more. A room is at 90% of a new light after 10 updates, not 40.
- **w goes with the texel.** Its first version was a mean of old differences. After a load into the sun, a texel that
  had been near black met updates hundreds of times brighter, came up to them, and was then multiplied by what was left
  of that mean: 20 times too bright some 30 updates (2 to 4 s) after the load, and gone after 300. Found by the test of
  a new sun, which now fails on anything 5% over the settled light.
- **What it is told.** Another place, another rule for the daylight or another sun (`LightChanged`): every
  texel starts again from four updates. The sun on its way, a lamp that comes or goes, new parts
  of the scene (`SceneGrew`): for a while a window of 10 updates and the base rate.

Light left over after 30, 60, 120 and 240 updates, in a room lit by rare bright rays (`tests/probe_memory.hpp`), with
nothing said to it:

| | 30 | 60 | 120 | 240 |
|---|---|---|---|---|
| the light went, session 41's rule | 0.90 | 0.82 | 0.72 | 0.60 |
| the light went | 0.69 | 0.48 | 0.28 | 0.11 |
| more light came | 0.58 | 0.42 | 0.32 | 0.23 |

Told that it is another light, 0.03 are left after 24. In a steady light a texel drifts by 0.3 to 1.1% over 120 updates.
Light that is gone asks for more proof than light that came: where one update in ten holds the window, thirty without it
are no news.

**Probes behind a wall.** A room is a shell one face thick, and the probes behind it stand in the open. At the shell's
corners some of their light comes through: 0.5% of the sky in a room without a window (`tests/fit_seen_test.cpp`).

## The light round a character (2026-12-24)

Faces, fur and leather came out flat, as if of chalk. Red XIII in the mine was one smooth shape.

**Cause.** A character's few diffuse rays end after a metre, and there they took the probes' light: the light on a surface,
a mean over the half sphere before it. Averaged over the pixel's own rays it is blurred a second time. A light from one
side loses a third of its strength that way and the finer modelling three quarters. What has no reflection rays of its
own (skin, cloth, hair, rough leather) mirrored that same light, so no window left a highlight.

**Now** (`src/lighting/far_light.hlsli`, `src/lighting/light_shape.hlsli`) the rays only tell which ways are open. The probes are asked once,
in the middle of those, for two things:
- the light on a surface that faces as the pixel does. Past a wall or an arm it counts as much of that as the open rays
  stand for, each by the light that comes its way;
- the light's shape: how much is even, how much comes from which side and how narrow it is. The cosine passes the mean,
  first and second order on in known shares (1, 2/3, 1/4), so they are read back off a probe's 36 texels and kept in 40
  bytes. What a rough surface's lobe or a hair's strand mirrors of them has a closed form: a sheen without a ray, and
  without noise that Ray Reconstruction would turn into patches.

Against brute force (`tests/light_shape.hpp`; stops off at the mean and in the brightest tenth, in brackets the light over
the half sphere as before):

| | Mean | Brightest tenth |
|---|---|---|
| a spot, a rough surface | 0.26 (0.75) | -0.02 (-0.66) |
| a spot, a strand of hair | 0.24 (1.39) | -0.09 (-2.03) |
| the sky, a rough surface | 0.24 (0.50) | -0.11 (-0.47) |
| the sky, a strand | 0.28 (0.74) | -0.18 (-1.05) |

In the mine Red XIII has his fur, dark belly and mane back at the same brightness (60 before and after, x1000), and Tifa's
skirt, boots and stockings have a sheen, her hair its band of light.

**A normal that leans away from the camera** (`SeenNormal`, `src/gpu/view_point.hlsli`). At an outline, and in grass with the
ground's normals, a shading normal can face away: 2.1 to 3.3% of the pixels outdoors, 0.2 to 0.4% indoors, 0.3% of skin
and cloth, hair never. It used to be turned round, so such a pixel took the light of the other side: thin bright threads
down Red XIII's dark legs, specks in grass. Now it is bent back until it is square to the view.

## Ambient occlusion beside our bounced light (2026-12-25)

With global illumination and reflections both ours, every pixel's rays find what stands close by themselves. Where they
wrote, the game's composite takes the painted occlusion alone. What still reads the occlusion's texture then are the
game's light draws, for the creases within a lamp's or the sun's light. Path tracing always had the game's own there. Ray
tracing traced ours, 3.6 to 6.3 ms a frame in a close-up, for the same picture:

| Ray tracing, our occlusion on and off | on | off |
|---|---|---|
| Cloud's face, mean x1000 | 240.2 | 241.5 |
| Barret's | 166.6 | 167.5 |
| Tifa's | 231.4 | 232.7 |
| Aerith's | 200.3 | 199.3 |
| Red XIII's | 176.8 | 178.3 |
| Kalm's inn | 65.5 | 65.3 |

The median pixel is within 0.7% everywhere, and what differs on the faces is their breathing. So while both are on and ran
lately the game's own pass runs and ours does not (`AmbientTraced` and `AoOn`, `src/addon/addon_state.hpp`). With one of them
off, and in the shadows and AO profile, ours stays. The settings page greys the row while it has no effect.

**Eyes** still took that texture on our light. They have no painted occlusion, and the game's composite takes the screen's
squared in its place: 0.56 to 0.72 of the light round them and some 0.61 of a traced reflection were left. Over our light
it is 1 now (`Otherwise` in `src/gpu/composite_patch.cpp`), as our rays have found what stands close.

## Rays that the game's shading makes useless (2026-12-25)

Half the shadow rays of a close-up went toward lamps whose light the game's shading leaves out anyway. Counted on six
saved frames, a pair being a pixel and a lamp or the sun that reaches it:
- **Skin** is shading model 3 in this game, never 5, and G-buffer D's blue, which would let light round the edge, is 0 on
  all of it. Its light ends where the surface turns from the whole source: 49 to 53% of the pairs. (What shines through
  an ear comes from the subsurface pass afterwards.) `LitFromBehind` now leaves models 2, 6 and 9 alone.
- **Hair** lit from behind the head keeps (1 - (D.L)^2)^24 of a light: under 0.2% from D.L < -0.48 on, 25 to 30% of its
  pairs (`BehindHead`).

Tifa's close-up: the lamps' shadows in ray tracing 1.75 to 1.43 ms, path tracing's direct light 2.61 to 2.39. With the
occlusion above, all our passes at 4K with DLSS Performance (ms a frame, before and after):

| Close-up | path tracing | ray tracing | shadows and AO |
|---|---|---|---|
| Tifa | 9.0, 8.1 | 12.3, 8.0 | 7.0, 6.4 |
| Red XIII | 12.5, 12.5 | 16.4, 11.3 | 8.4, 8.4 |
| Cait Sith | 12.2, 11.4 | 16.9, 11.0 | 9.4, 8.9 |

The worst place met, Chapter 11's forest at night with its many lamps: ray tracing's passes 34.0 to 26.1 ms a frame at the
most (the lamps 12.5 to 9.4, the occlusion 5.4 to 0.3), path tracing's 20.3 to 20.5. The same chapter by day takes 10 to 12.

Two ideas did not pay. What is solid first and the strands after it, so that a blocked ray never reads a mask: 0.3 to 1.8
ms more, for most rays from hair then cross the head twice. No question at all to a pixel's own hair within 20 cm: no
difference. What hair costs is not the reading of its masks.

## Cut-out clothes are mostly whole (2026-12-25)

A ray that crosses a cut-out triangle comes back to the shader to have its texel looked up, whole or not. The walls and
seats of the Chapter 12 cabin, Barret's vest and Vincent's cloak are such sections though hardly a texel of theirs is
bare, and in the cabin nearly every pixel looks at one. Per path of the characters' light there (`face.player`):

| what is asked | before | now |
|---|---|---|
| cloth where the mask is whole all round | 2.46 | 0.07 |
| cloth near a hole or an edge | 0.37 | 0.36 |
| hair, brows, fur | 0.22 | 0.22 |

- **So a section of clothes is parted** (`draw_geometry.hlsl`, `kSplit`; `capture_internal.hpp`, `CutOutSection`): the
  triangles whose box of UVs touches only whole words of the mask (32 texels each) are a geometry of their own that no
  ray asks about; the others stay as they were. Of the cabin's 290,314 triangles of clothes 168,041 are whole: four
  sections all of theirs (they are plain solid now), six more than half, the rest a sixth or none. Hair never.
- **Whole words, not whole texels.** `StrandsAt` takes a kept texel for cloth only where its word is whole; by texels a
  tenth more triangles would be solid, and fur that lets light past (Red XIII's) would be 12% darker.
- A section is judged once its mask's copy has been in use for eight presents, and its character built anew once.
- The light is the same to the last digit, noise included.
- **The bounce at a moving hit** takes what is left as solid (`RAY_FLAG_FORCE_OPAQUE` in `GatherRaySharcFast`): the same
  light in the cabin, 0.3% less on faces and 0.1% less elsewhere under the promenade's trees.
- **Not worth it:** the same for the environment (its candidates are real leaves and holes: 0.02 of 0.69 a path are in
  whole words); sending that bounce by lot, by the hit's colour (half a millisecond for four times the noise on skin).

The cabin's bounced light offline, ms at 1080p: Performance 12.3 before, 9.8 now; Quality with ray tracing 24.2 and 18.9,
with path tracing 21.9 and 16.8.

## Few lamps: a ray each (2026-12-25)

Path tracing's direct light chooses one lamp of many for a pixel and shares what it finds with the frames and pixels
round it (ReSTIR). With the rays that look again at what was hidden and at what a neighbour could see, that is about five
rays a pixel, in a cabin with five lamps. Where a cell has at most eight (`kFewLamps` in `direct_light.hlsl`), each lamp
that counts now gets a ray of its own, as on a body, and those under a twentieth of the light share one by lot.

| the cabin's scenery | shared samples | a ray each |
|---|---|---|
| time, ms at 1080p | 7.0 | 4.8 |
| a pixel strays, frame to frame | 0.52 | 0.82 |
| the mean of 8 x 8 pixels does | 0.069 | 0.086 |
| the same over eight frames: a pixel, 8 x 8 | 0.219, 0.045 | 0.287, 0.032 |

Shared samples stay from frame to frame, and so does their noise: the grain is finer with them, the blotches that Ray
Reconstruction cannot tell from light are a third weaker without. The points on the lamps are spread over pixels and
frames (`NetSeed`). Nothing has to be found out about a shadow that moved on, either.

## White cloth: more rays (2026-12-25)

A player without a newer library has Ray Reconstruction 310.3.0, the game's own, whose newest model is preset D. Cid's
close-ups in the cabin (`captures/cabin/pd-*`, D asked of 310.9.16) have faces and eyes as clean as with F. His white
scarf keeps its grain for the whole shot with D where it gets bounced light alone; with F it is gone 0.2 s after the
cut. Eight rays a pixel (`pt_debug` 16) nearly cure it: it is our noise, and white cloth shows what a dark coat hides.

The pass that traces the light on characters runs before the composite and has no base colour. The view's marks are
made at the first light draw, which has it bound, so they keep a second bit a pixel (`body_marks.hlsl`, `Bright`).
Path tracing takes those draws away and marks at SampleGI, which has none either: there the marks take the descriptor
a light's draw of the same view and frame had (`NoteColour`; the first build without it marked nothing, and only the
log's "views marked with their base colour" would have said so: 4,707 of 4,715 since). What is marked bright: a
surface that is no skin, eye or hair and gives back over 0.35 of the light. On a character it gets four rays, in
Performance and in Quality, in the list of skin and eyes. Where that draw binds no base colour nothing is marked.

| the cabin, bright pixels (1.4% of the view) | one ray | four rays |
|---|---|---|
| a pixel strays, frame to frame | 0.207 | 0.096 |
| the mean of 8 x 8 pixels does | 0.026 | 0.012 |
| RT and PT Performance, ms at 1080p | 9.8, 9.7 | 10.3, 10.3 |

In the game the scarf's folds are smooth with D from 0.4 s after the cut on (`captures/cabin/scarf-D`, `scarf-F`).
Their light is the same (145.1 and 145.0 nits). The marks' own pass is not slower beyond its spread (0.31, 0.34 ms).

## The light on what moves (2026-12-26)

Ray tracing cost as much as path tracing because both spend most of their time on the same thing, the bounced light, and
half of that on hits that nothing was kept for. A ray that meets the environment reads the bounce cache. One that meets a
character, a prop or the set of a ride found no light there and paid for its own: a ray to the sun, one to a lamp, one to
a glow light, one on. In the flying cabin of Chapter 12 every ray of two million pixels meets such a thing.

`moving_cells.hlsli` keeps that light in cells that go with the thing, in its own space. The rays of a frame ask for them,
a pass after them lights those that were asked for (`MovingUpdate`), the next frame's rays read them. And the structures of
characters are built for their rays now (`accel.hpp`, `kCharacterBlas`: `PREFER_FAST_TRACE`), not for the build.

| the bounced light of RT Performance, ms at 1080p | the cabin | Kalm | the ship | the street |
|---|---|---|---|---|
| before | 10.5 | 3.2 | 4.0 | 4.9 |
| characters built for their rays | 9.6 | 3.1 | 3.9 | 4.9 |
| and the light on what moves in cells | 6.9 | 2.7 | 3.0 | 4.3 |

Refitting the people costs 0.06 to 0.13 ms more by it a frame, building all of them, as at a cut, 0.1 to 0.2. It also
takes 40 bytes of scratch a triangle, which dropped them from every second frame until "People missing from every second
frame" below.

What made the cells' light that of each hit's own rays (`probes_player_arms_test.cpp`: the same view both ways, 48 frames,
by what is lit and tile by tile):
- **Whose point a cell is lit at.** Of all the rays that ask for a cell in a frame one gives it its point. The first took
  a tenth of the cabin's light away, the last put 5% on: a wave's order is the picture's, from top to bottom. A lot
  among all of them has it right.
- **24 directions,** the octant and its longest axis. By the six sides of a box the light was twice as far off.
- **32 cm.** Cells of 8 cm were no nearer, of 64 cm not further off, nor did one or four rays a cell and frame in place
  of two matter.
- **A new cell begins with the light of one four times as wide**, asked for beside it. Else the first frame of all that
  comes into view pays for itself: one waiting ray keeps its wave's 32.
- The table has room for 262,144 (9.4 MB): the cabin asks for some 132,000 a frame, of which 65,536 at the most are lit,
  each in its turn.

The cabin's light is 0.3% below that of the hits' own rays, on strands and white cloth 2%, its noise the same (0.99),
its tiles 3% apart, folds and corners as deep. Kalm +0.5%, the street 0.0%.

What is left of the cabin's 6.9 ms, by leaving parts out: were every cut-out solid, 2.3 ms less (the street 1.2, Kalm 0.3,
the ship 0.2). **Not worth it:** rays on scenery cut short at 2, 5 or 10 m (nothing saved: they are as cheap as the card
makes them). A cheaper look-up at a cut-out's candidate, as a coverage a triangle and a lot: a candidate costs three
reads, one from the next (its mesh's record, its UVs, the mask). Kept by lot after one or two of them the cabin takes 0.7
ms less and the street 0.5, but by the same lot after all three it is 0.4 less already: that is the lot's own way of
keeping, not the reads. What is there to win is the way back to the shader itself, which only the card's opacity
micromaps save.

## Rays for faint lamps (2026-12-26)

A lamp's shadow pass sends a ray from every pixel in its reach, and the game's lamps reach far: at the edge their light is
a thousandth of the picture's. In ray tracing the lamps' shadows took 1.6 ms of the flight's mean frame and 2.8 of Chapter
3's opening, by day too.

Where a lamp brings a pixel less than `LocalShadowsSureLight` (0.05, pre-exposed: a twentieth of what the picture shows as
white) its ray goes out as often as the light is a part of that, one frame in eight at the least, by a lot of the pixel's
own in every frame (`local_shadow.hlsl`, `GoesOut`). A lamp whose light we add ourselves counts so much the more when it
does: the same light in the mean, and its noise at most half of 0.05. One that the game shadows keeps the game's shadow
for that frame. Skin, eyes, hair and strands always have their rays: the game blurs skin's light before Ray Reconstruction
sees it. (A first form, `1 + (share - 1) / odds`, kept every pixel lit between its rays and went below zero.)

## What a lamp costs in a close-up (2026-12-26)

Beside our bounced light the lamps that the game draws without a shadow have one of ours: 2.5 of them a frame in half of
the Chapter 12 flight, 0.4 ms each, where a lamp with a shadow of the game's costs 0.06. That is what the lamps' shadows
take more in full ray tracing than in the default (1.0 ms a frame against 0.4).

On the cabin's saved frame (`local_shadow_test --timing`, three such lamps, each over the whole view) hair is 6% of the
pixels and has 2.9 of the 3.5 ms, two rays a lamp through all of its layers. Skin's four rays take 0.5 ms, the rest of the
picture 0.4. Tried and left:
- a scene of the characters alone, for the lamps that only they shade: 3.43 ms for 3.46;
- a ray through hair that ends at a quarter of the light, not at a thirty-second: 2.8 ms, and that is with the light below
  it lost. Kept as it is by lot, it would save less and leave noise on hair.

## One pixel in four asks first (2026-12-26)

The view's marks ask every pixel two things in every frame: is this a strand of a character, and does our copy of the
surface stand before the drawn one. Nearly everywhere the answers are no. Now one pixel in four of a group asks, others
in every frame, and the rest where one of them says yes or where the view before had a yes near by
(`asks_first.hlsli`). A line a pixel wide has two askers in every group it crosses, whichever way it runs. The marks are
the same (`fit_seen`), 0.33 to 0.49 ms are 0.20 to 0.31.

## Two pixels, one ray (2026-12-26)

**Historical test.** The [Kalm comparison](lighting-tests.md#sampling-noise-in-kalm) retired
ray sharing and the INI switch. The paired shader remains available for capture comparisons.

With the light on what moves in cells, scenery is the dearest part of ray tracing's bounced light: a ray a pixel, 1.4 ms in
Kalm, 3.0 on the street. In Performance two pixels on one surface now share theirs (`path_indirect.hlsl`, `PAIRS`; the
INI's `SceneryPairs`). They stand some pixels apart, in a way that every block draws anew in every frame, and the
ray starts at one of them. It lights both, at each by how often a ray of that pixel's own had gone that way, so the light
stays what it was.

| the bounced light of RT Performance, ms at 1080p | the cabin | Kalm | the ship | the street |
|---|---|---|---|---|
| a ray a pixel | 6.8 | 2.7 | 3.0 | 4.4 |
| a ray for two | 6.9 | 2.3 | 2.5 | 3.3 |

In game the light at the pixels took 2.2 ms instead of 2.6 by the river of Chapter 12, 3.1 instead of 3.7 in the ship's
hall of Chapter 5.

- **Two apart, never side by side.** The first form lit two pixels that touch. At rest it could not be told from a ray
  each, nor by the river on the move. In the dark hall it could: on a walk with the camera turning, filmed with the
  pairs on every other square, those squares had 0.73 specks (over 0.05 PQ) to 10,000 pixels a frame, the rest 0.44. A
  ray that finds a lamp makes its pixel very bright. Alone, Ray Reconstruction takes it for noise. Two that touch it
  keeps. Two apart, the same walk has 0.45 against 0.44, for the same time.
- **Shared, not by turns.** NVIDIA's guide allows a pixel to go without its ray by lot where the others count double
  (4.4 ms became 3.0 on the street). Such a pixel strays 1.4 to 1.9 times as far from frame to frame, and by the river
  the picture came out 0.4% darker in each of three views: Ray Reconstruction holds the bright ones down. With the ray's
  light at both pixels each strays as before (1.01 times), and the picture is as bright.
- **On one surface only:** normals within 18 degrees, neither pixel out of the other's plane, and both dull or both
  shining. Two pixels at an edge, or on a leaf and the wall behind, have a ray each: 0.05 to 0.2 ms.
- Not on people, glossy things or metal, not in Quality, and not in path tracing, which stays the better picture. Not in
  the first two frames after a camera cut either: Ray Reconstruction has no frames before them.

- **The occlusion gained nothing.** Two neighbours with one ray of ambient occlusion saved 0.05 ms in the hall and 0.1
  by the river: most of its time are people's pixels, four rays each. It keeps a ray a pixel.

- **Six apart, not two (2026-12-29).** On Costa del Sol's promenade, the clock held, shaded stone that faces sunlit paving
  had points of 40 to 130 nits, each for one frame: some 200 in 60 frames, 1 with a ray a pixel, 1 in path tracing. Each
  half of a shared ray made them by itself, on dark joints, where a pixel shines more by what it mirrors than by its
  colour. Not the colour nor the weights were at fault: drawn for dark stone (0.05) the rays gave 208 for 257. The distance
  was. Ray Reconstruction lets a bright pixel pass when one like it is near:

  | the two pixels apart | 2 | 4 | 6 | 8 | a ray each |
  |---|---|---|---|---|---|
  | points in 40 frames | 165 to 257 | 17 | 5 | 5 | 0 |

  So a block is 12 x 12 pixels now, a 4 x 4 of every third (`kPairEvery`): the same view then had 1 point in 60 frames.
  On a walk through the ship's hall, pairs on every other square, those have 0.42 specks to 10,000 pixels a frame, the
  rest 0.44. `street.own_rays` fails where a pixel strays together with one within 4 of it. It costs 0.05 ms on the
  street and 0.1 in Kalm of the 0.9 and 0.4 saved. And the picture is no softer: through Ray Reconstruction its worst
  hundredth is 13% off that of a ray a pixel on the street (16% two apart), 22% in Kalm (28%).
- **Both pixels' chances, not one's (2026-12-29).** The ray counted at the other pixel by the density it was drawn by at
  the first: one that the first hardly ever draws and the other has great use for came to 10 times its light, where a cap
  held it. Each pixel of a pair is the first in half the frames, so both of its kinds of rays are now weighed by the mean
  of the two densities (`WeighPair`; Veach's balance heuristic). None counts for more than twice a ray of the pixel's own,
  no cap is needed, and the light is that of a ray a pixel (1.0000 of it on the street, 0.9996 before) with 0.4% less
  noise.

`street.own_rays` of the saved frames holds the light to that of a ray a pixel.

## The game's passes beneath ours (2026-12-26)

Our occlusion and our sun write over the game's, and from 0.2.0 the game drew its own beneath them all the same: a
quarter of a millisecond of every frame that nobody sees (its AO chain 0.14 ms, the sun's three projections 0.10, session
88). They are left out again as builds 60 to 0.1 had it (`SkipGamePasses=1`): recorded under the verdict on our scene, so
that they still run where it does not fit the picture. In the 300,000 frames of the logs we kept there is none in which
the game drew its sun or its occlusion and ours did not run.

Two stay. Its occlusion in ray tracing with bounced light: its lamps and its sun read it ("Ambient occlusion beside our
bounced light"). Its shadow maps: the haze and what is seen through are lit from them.

## Water at the first flight transition (2026-12-26)

The same Chapter 12 transition has two costs. The game alone has the
[Bonamik pre-roll](../../StreamingFix/docs/recon.md#pre-roll-experiment-2026-12-26).
The extra time came from our lighting component, even when the player chose the game's light.
On `72f7b0f` with the other five parts running, the first transition took 30.27, 61.89,
62.95 and 30.22 ms in four fresh flights. The middle two had the lighting component loaded and
switched off. The outer two left that component unloaded. The GPU was busy for 16–22 ms.

At 500 Hz in a separate 66.45 ms frame on `e309fe1`, two TaskGraph workers entered
`OnInitPipeline` → `MakeWaterClones`. Each had 20 samples there between 21.5 and 59.7 ms into
the frame. These times overlap. Each worker disassembled, parsed, patched and assembled its
own pixel shader twice, once per clone. A diagnostic build showed three distinct water shaders
in all, one during loading and two at the transition.

Each device now has a worker that builds both water pipelines from one disassembly and parse.
It takes a copy of the pipeline description using the same code as Vegetation and Hair Fix.
It keeps the source root signature alive. Both results become available together on a later
bind, only if the original pipeline and its request number still match. The worker disposes
of unused clones and drains before teardown, including on a device that never started lighting.
Unfamiliar pipeline descriptions still have the synchronous path. The offline beach shader test
produced byte-identical results for both variants against the separate patches.

### Timing the transition

Use `tools/time_arms.sh` with `SECONDS_=32` and `tools/measurements/flight_hitches.py --opening DIR`.
Measure one new game session per run with no film or CPU sampler. The table gives the slowest
frame between 8.8 and 11.2 seconds in each run, including either side of the fade. The rates use
seconds 3 to 30. 4K, DLSS Performance, frame generation off, RenoDX on. Each row alternates
`e309fe1` and the change three times. The lighting-off sequence starts on the old build.
PT starts on the new one. With lighting off, aligning to the separate GPU burst 16.33 seconds
later picks the same six frames.

| Mode | Before (ms) | After (ms) | Median (ms) | Median run FPS |
| --- | --- | --- | --- | --- |
| Game lighting | 65.00 / 63.50 / 62.93 | 31.49 / 30.08 / 32.57 | 63.50 → 31.49 | 156.4 → 156.3 |
| PT Performance | 78.04 / 74.61 / 75.59 | 46.52 / 44.81 / 55.73 | 75.59 → 46.52 | 54.3 → 54.1 |

The median rate over the slowest 1% rose from 79.8 to 87.4 FPS with lighting off and from
27.0 to 29.5 with PT. These are short opening measurements. The full flight table in
[state.md](state.md) covers a different interval. A separate CPU trace on the change found all 32 water patch
samples on one add-on worker. Its work continued to 85 ms after the start of the frame, while
the frame itself took 32 ms.

A draw can use the game's water reflections briefly while a new shader compiles. The log counts
pipeline binds during that time separately from the draws seen by the water pass. A separate
4K PT film with a diagnostic timestamp put the two new pairs at 9.641 and 9.672 seconds.
From 9.540 through 9.770 the screen was dark (mean luma below 0.2 of 255 and fewer than
0.1% of pixels above 5). That covers this transition. Other scenes can still show the
original reflections during compilation.
In each of three PT flights and one full RT flight on the change, three shader pairs were
ready by the last report with zero refusals. There were eight early binds per run including
loading. A bind need not produce a draw. The continuous-session check now requires all reported
water pipelines to be ready by the last RT or PT flight report.

## The game's mist (2026-12-27)

The wet stones of Chapter 3's gate lost their shine with our reflections, and what was left was brown. Fill and the hold on
the day had no part in it: the loss came from our reflected light alone. The doorway they mirror is a wood behind dense
white mist. The game's fog pass takes it from about 108 to 231 nits, and our rays saw the wood without it.

**What the game has** (frame 15016, `captures/gate-shine/`). A thin fog by formula, and a volume that follows the view:
120x68x128 points in textures of 128x80x128, 200 m deep.

- Its last compute pass adds the volume up along the view (`LightScatteringA`, `LightScatteringB` ->
  `RWIntegratedScatteringVolumeA`, `B`). A is the light a centimetre of mist sends on, times the exposure. B's alpha is
  what a centimetre scatters, its rgb what it swallows (natural log).
- A slice is `log2(depth * x + y) * z` (`View_VolumetricFogGridZParameter`, View +4416). It runs before SampleGI, and
  nothing writes the two volumes again in the frame.
- The volume knows no walls: it is filled behind them and under the floor, and it is smooth. So coarse cells do.

**What we do** (`src/atmosphere/mist.h`, `.hlsl`, `.hlsli`). The volume ends where the view does, and a mirror's ray leaves the view.
So two grids of the world round the camera, 64x64x32 cells of 2 m and of 8 m, take over what the volume has where the
camera looks and keep it when it looks away. They lie in the sky's buffer, behind the level's shadow map. A ray of a
mirror looks into them up to 8 times on its way. A mirror's sky already comes from the game's own picture of the place,
which has its mist. Diffuse rays leave the mist out: the light it throws into a room is still missing there.

- **Checked** (`tests/mist_test.cpp`). Rays between any two places in view get the volume's light within 0.9% at the median
  and 3.2% at the 90th percentile, also after the camera has turned round. One ray strays 10% from the mean.
- **Cost** at the gate, puddles over much of the picture: about 0.05 ms in RT, 0.2 ms in PT. The fill is 0.01 ms.
- **At the gate, from low down**, the puddles' box went from 15 to 20 (mean x1000; the game 27), white where it was brown.
- **In the cutscene's shot** ("Her what now?") the brown is gone, but the shine is not back: the floor behind Cloud has 203
  (194 to 202 before), the game 314. From up there the puddles mirror the dark wall over and beside the door. The game's
  shine on them is its blurred reflection capture, which spreads the doorway's glow over them. (Compare films by
  something steady, as the subtitles: those of 2026-12-25 were made with more `--gain`.)

`mist=0` in a film step does without it.

**Tried, off: a third of the game's reflection in a mirror too** (`capture_test=6`), as rough stones had it everywhere at the
time. At the gate it brought the wide sheen back over the puddles and kept the sharp doorway that our rays show in them
(`captures/gate-shine/share1`; a half showed more of the game's and less of the doorway). Since 2026-12-28 the share goes
by what a room lacks (`ReflectRrOut`), and the test gives mirrors as much.

## People missing from every second frame (2026-12-26)

The user saw "a ton of flickering ... during cutscenes" while the Chapter 12 flights ran. It was ours, in every build from
`060811f` (that morning) to `086e22d`, in the shadows and AO as much as in path tracing.

- **Cause.** `kCharacterBlas` went from `PREFER_FAST_BUILD` to `PREFER_FAST_TRACE` for the bounced light's rays. The
  driver's sizes (RTX 5070 Ti) for a structure of several geometries, as every character's is: a refit wanted no scratch
  before, and **40 bytes a triangle** since (4 for one geometry). The people of the flight are 1.9 M triangles: 76 MB a
  frame out of a pool of 128, held until the card is done with the frame. The next frame's batch found no room and was
  dropped whole. With nobody in our scene, `scene_fit.hlsl` rightly said that it did not fit, and that frame kept the
  game's light.
- **What it looked like.** Frames that went one way in brightness, as a whole, and straight back (over 0.4 of 255, the
  film at 60 a second): 10 in the game alone, 7 in our default of `7e192f0`, **511 in `086e22d`**, 5 with the
  fix. In 70 s of path tracing: 0 in Performance on `7e192f0`, **391** in Quality on `086e22d`, 0 in Quality with the fix.
  Films: `captures/compare/flicker_086` and `flicker_fix`.
- **Fix.** The batches share one piece of the pool (`accel::ScratchTurns`, 32 MB), used in the order the queue runs them. A
  build that would pass its end starts at its front again after a barrier. There is no range to run out of, and the
  structures stay those built for rays. `kalm.little_scratch` (`tools/rdc/replay_capture_set.py`) runs with a pool too
  small for all.
- **Why 56 flights passed.** The fallback was counted and only printed. `check_lighting_session.py` now fails a flight
  with more than 2% of its frames in the game's light (0.4 to 0.7% before the fault, 11 to 16% with it) or any batch left
  out ("Batches left out for want of room", also in `check_place.py`).
- **Figures.** Every speed of `ea89d84` to `086e22d` in Chapter 12 has a ninth to a sixth of its frames without our light.
  The 14 flights again on the fixed `2727c41` (2026-12-27): 1.7 to 2.3 fps less with our light on. **The fix itself costs
  nothing.** In the 80 seconds of the flight where `086e22d` dropped nobody a frame takes 0.02 to 0.41 ms less on the card
  now, in the 37 to 49 where it dropped people in both runs 1.9 (default) to 6.7 ms (RT Quality) more.

## Quality, half a millisecond slower in some sessions (2026-12-26)

The 14 Chapter 12 flights of `086e22d` put both Quality modes 0.6 to 0.7 fps under `e309fe1`, in all four runs. The
other modes stayed within 0.5 fps. The end of the flight is steady, so its frame time shows the difference best
(PresentMon, seconds 100 to 143, PT Quality, a session each):

| Build | GPU time of a frame (ms) |
| --- | --- |
| `72f7b0f` | 20.00 / 20.00 |
| `e309fe1` | 20.00 / 19.72, later 19.65 |
| `086e22d` | 20.48 / 20.47, later 20.06 |

The two marked "later" were flown one after the other, the new build first: 47.6 fps against 47.9 for the whole flight.
RT Quality was 18.84 / 18.64 against 18.31 / 18.17. PT and RT Performance did not move.

- By the add-on's own timers it is the ray passes, above all our light at the pixels (6.48 to 6.63 ms against 6.05 to
  6.33). The probes' blend, the sky, the reflections at the composite and the direct light are the same.
- All 155 compiled shaders in the two DLLs are the same bytes in the same order. The reports of that minute agree on
  the scene and on the work a frame. `086e22d` changes only when the water's pipelines are made.
- So the work is the same and its speed is not. Where a session's buffers land in video memory could do that. Not
  shown: the new build was the slower one every time, but in one pair flown together by only 0.4 ms, and sessions of
  one build differ by as much.
- **Gone in `2727c41` (2026-12-27).** PT Quality 19.99 / 19.99 in the same seconds, RT Quality 17.91 / 18.58: `e309fe1`
  again, with nothing done for it. RT Quality's two runs differ by more than the builds did. Nothing to fix.

## Where the graphics card stopped (2026-12-26)

`GpuCrashReport` was a tool for our tests: Direct3D's own record of every operation (DRED) costs 0.35 ms a frame in Kalm,
and with nothing but our markers in it still some 2%, for the driver keeps it for the game's lists as well. A report from
a player is worth more, and only one that is always on gives it.

So our steps are marked without DRED now (`GpuCrashReport=1`, the default; `src/gpu/gpu_crash.hpp`, `CrumbRing`). A mark is a
number that the GPU writes when all before it in its list is done (`WriteBufferImmediate`, `MODE_MARKER_OUT`), into 64 KB
of the process's own memory (`OpenExistingHeapFromAddress`), which is there after the device is gone. For every list under
way the log names the last of our steps that was done and the first that was not, or says that the list stopped in the
game's own work past the last of them. In Kalm with the default lighting 77.9 fps with the marks, 77.4 without, 78.5 with
them again; with the lighting off 6.80 ms of GPU either way. `GpuCrashReport=2` is DRED: the very draw or dispatch, the
game's own too.

As of 2026-12-26, each device has its own marker buffer and history. A command list selects its device by COM
identity before leaving a mark. A list on a second device cannot use the first device's GPU address. The report
reads only that device's history. Like the 64 KB buffer, its identity and ring live for the life of the process
because already submitted work and a removal report may both outlive the add-on.

With the game closed, run `gpu_crash_test.exe reached` on its own. This is also the new default. It uses live
buffers, splits a submission to simulate a stop and checks a second device with WARP. Only the explicit `markers`
and `dred` modes deliberately remove the device. Invalid mode names exit before creating a device.

## A later overlay still calling ExecuteIndirect (2026-12-26)

Another overlay can keep the function it found in the method slot when it arrived. Putting the original function
back in the slot cannot change that saved pointer. The old pointer still called the water hook after removal in
`common/tests/method_hook_test.cpp`.

Frame Limit already used a forwarding entry for its call counter. The water hook uses the same entry without
counting. Removal points it back to the original before restoring the class slot, and only replaces the slot
if it still holds our entry. The two pages for each published entry remain until the process ends so a saved
pointer is valid even after DLL unload. The test unloads a DLL and calls through the pointer its mock overlay
kept. As before, the host must let an invocation already inside the add-on finish before unloading it.

## What the instance table holds (2026-12-24)

A group of the game's environment is a table of control points, each the place of a prefab. Most of a town's are the town
(Kalm's three building groups: 35,000 to 40,000 points of some 300 prefabs each). The rest is scatter: one group of
Chapter 6's coast has 411,935 points of four prefabs, stones and plants of a metre over kilometres. Every point became
an instance of our TLAS, in the order of the groups' hashes, in room for 262,144.

- **What did not fit was left out by hash, buildings included.** A tour of Chapter 4 has 1,297,116 points in 233 groups,
  one of Chapter 6 747,116 in 146: 228 and 226 of their log lines say that whole groups had no instance. Those cast no
  shadow and closed no room.
- **What fitted cost time.** The TLAS took 0.24 ms a present with 40,000 instances, 0.45 with 100,000, 0.9 to 1.04 with
  240,000.
- **The game's own rule** (its culling pass, `CullMassiveEnvironmentControlPointsCS`): a point is kept while
  `4 r^2 P.y / max(1, P.z d^2) > P.w`, with r the radius of its prefab's bounding sphere (`FMassiveEnvironmentPrimitiveInfo`
  +96: centre and radius in the prefab's space), d the camera's distance from that centre, and P the pass's
  `ScreenSizeCullingParameters` ($Globals +128): P.x is 8/9 of the projection's M00, P.y its square, P.z 1, P.w the least
  size, 1.6e-5 in the chains of buildings and 1e-4 in those of small things. (One dispatch of capture 19959 has other
  constants there, so only a plausible least size is taken: `SurveyRecord::least_size`.)
- **What a scene holds now** (`src/capture/group_instances.hlsl`, `tests/environment_test.cpp`): the points this rule keeps,
  whichever way they lie from the camera, chosen on the GPU in the frame that is traced. Where even those have no room the
  smallest on screen go: the least size rises in steps of the square root of two until the rest fits. A shot's first scene
  has room for every point; the next follow what was read back, with a quarter to spare.

| control points | in all | by the game's rule | at twice the least size | at four times |
|---|---|---|---|---|
| Kalm, the main view | 321,420 | 164,505 | 142,359 | 133,820 |
| of them 150,032 hillside plants, 210 to 990 m off | 150,032 | 27,856 | 10,207 | 3,616 |
| Costa del Sol, the street | 45,232 | 39,021 | 35,463 | 31,854 |
| the passenger ship | 8,921 | 8,707 | 8,560 | 8,452 |

In films of Chapter 6's harbour nothing was left out any more: at most 82,833 of 294,010 points in 52 groups, the least
size never raised, 0.35 to 0.61 ms a present for the scenes. `tools/rdc/rdc_scatter.py` lists a capture's groups with
these numbers. The toggle `sizes` (percent of the game's least size; 0 every point) compares in the game.

## What our scene takes of the video memory (2026-12-25)

The pools by the card's memory (`SceneMemoryFor` in `src/capture/capture_manager.hpp`; `SoupMB` and `BlasMB` in the INI, 0: by the
card), in MiB:

| | 14 GB and more | from 11 GB | less |
|---|---|---|---|
| triangles (36 bytes each) | 512 | 384 | 256 |
| their UVs | 171 | 128 | 85 |
| acceleration structures | 768 | 512 | 384 |
| copies of the game's tables, cuts and decodes, builds | 384 | 384 | 384 |
| characters' vertices | 96 | 96 | 96 |
| masks and colours | 128 | 128 | 128 |
| together | 2,059 | 1,632 | 1,333 |

- **Structures are copied into the room they take** (`RecordCompaction`), at most 128 or 32 MB a frame, the original
  freed 32 frames later: Kalm's 87.3 MB to 30.5, the promenade's 240.5 to 86.1, 58 bytes a triangle to 21, rays as fast.
  Costa del Sol's most in use went from 842 MB to 607.
- **A group's triangles lie in up to eight pieces** (`soup_map.hlsli`, `TakeSoup`). In one piece each, 1,917 of some 2,230
  requests were refused for want of an unbroken run in a pool a good part free (Costa's load, simulated at 511 MB): 93
  with eight pieces. In the game 8,030 refusals became 2,348, now for want of room.
- **Who goes first:** groups leave a sixteenth of the triangles to characters and props, finer versions of what is there
  an eighth; under 12% free, kept groups out of view go, one a present.
- **With the least memory** Costa's opening fits in 98.7% of the presents as with the most (98.8%), with 1.8% of its
  points farther than drawn instead of 1.1%, the same to look at, and 12.6 GB in use on the card instead of 13.6.
- **Beside 4 GB held by another program** (about a 12 GB card; the Chapter 12 flight, 4K, DLSS Performance): path tracing
  38.7 frames a second against 39.5 without, the game's own lighting 100.1 against 100.4. Most in use: 9,523 MB the game,
  11,467 with path tracing.

## Our copy before the drawn surface (2026-12-24)

Black shapes on the quays and walls of Chapter 6's harbour, in both modes and in the shadows and AO profile, for seconds
at a time while the camera flew in. The rays of those pixels started inside our own scene.

- **Why our scene lags.** The game streams its meshes' details in all the time; we hold each group as cut from the mips
  resident at our last copy, and a new cut takes 20 to 25 frames from there (three readbacks and the BLASes). Until then our
  wall is the coarser one, and coarser walls bulge: it stood centimetres to metres before the drawn one.
- **How far.** Of the depth check's samples (480 x 270 a view) 5 to 21% met our scene before the drawn surface in the
  harbour's worst seconds, 2% or less in a room. Of those 44 to 100% (median 72) lay within 2% of the distance from the
  camera, 57 to 100 (82) within 5%.
- **The lift** (`src/indirect/ray_lift.hlsl`, once a view). Nothing can stand between the camera and what the picture shows. So
  whatever opaque part of our environment the camera's own ray meets just before the surface is an old copy of it, or
  something the game does not draw; every ray of that pixel starts over it. A byte a pixel, read by all our passes
  (`OverOurs`); only the rays' origin moves, shading and history stay with the drawn point (moving the point itself made a
  lamp 2.5% brighter). It looks as far as 5% of the distance (5 cm to 16 m), from the lowest height any ray starts at: the
  ambient occlusion's 0.1 cm. From the lamps' start height on, it left thin black slivers in the shadows and AO profile.
- **The spread** (`SpreadLifts`, the same file). A copy has thin parts that stand upright on the drawn face like fins
  (creases, edges of panels). A start level with the place where the camera's ray met one still has the rest of it beside
  it. So a pixel also looks at the lifts 1, 2, 4 and 8 pixels round it, and where they jump both sides start over the
  higher one's top; a step taller than those pixels are wide keeps the natural shade at its foot. Both passes with the body
  marks take 0.30 ms a present at 4K with DLSS Performance.
- **By the numbers.** Beside a fin the darkest column of the test had 0.59 of the ambient light without lifts, 0.96 with
  both passes; beside a step four pixels high 0.05 and 0.97. The street of Costa del Sol lit with our scene five mips
  behind the game's (`street.stale`): under half their light 0.46% of the lit pixels without lifts and 0.22% with them (what
  is left are palm leaves, which take none), under a tenth 0.074% and 0.010%.
- **The lag itself.** Eight groups are rebuilt at a time, and a rebuild whose group left the view held its place for 300
  presents: in one flight eight such were waiting for a pass that did not come while up to 43 groups in view waited for
  them. And every change of a group's mip table between the copy and the decode threw the rebuild away, 2,268 of 3,136 in
  Chapter 4. Now one out of view is parked and holds no place (two at most are kept, none while memory is short), and only
  a mip that is gone (a coarser one in its place) ends a rebuild: a finer one harms nothing (`UpdateWants`,
  `ResidencyLost`; the check stays because the decode cannot tell another mesh's UVs from its own). In films of the same
  flight 81 rebuilds were done before, 263 and 345 after.
- **The surveys.** Groups the camera passes without the game drawing them asked for their first copies in every frame: some
  46 surveys a frame, 0.9 to 1.4 ms a present. The periodic surveys carry those requests too, so only a group its pass drew
  lately asks in between, and the passes take turns over the period's five frames: 10 to 20 a frame, 0.3 to 0.66 ms.
- **Not every odd shape is ours.** While a level streams the game draws half-loaded walls itself, with missing panels and
  slanted strips of brick. Compare with the game's own picture of the same second before looking for a cause here. And a
  check's log line "ours stands before the drawn surface on N samples" names the meshes, or the prop's section and its
  pixel shader, that stand there.

## Cut-out props: whose mask, and where their UVs come from (2026-12-25)

What was left of the black shapes in Chapter 6's harbour: trusses, a ship's bridge and a lattice hall stood solid in our
scene. All three are props (GPU scene draws) that the game cuts out by a mask. Kalm, where we learnt the draws, has none.

- **Which draws are cut out.** Those whose own pixel shader binds `Material_Texture2D_5` and declares `dx.op.discard`
  (`DrawLayout::cut_out`). By the shadow passes alone (the rule until now) a cut-out thing that casts nothing was solid;
  and what a mesh is drawn as by one draw says nothing of its others (the next section). Of 180 pixel shaders (a session's in Chapter 6 and two captures') 54 read that texture and
  discard: the 41 of meshes sample it at the first UV exactly as it comes and keep the red channel from 0.5 on; the other
  13 are effects' (12 particles', one with a coordinate of its own). Three skinned shaders discard by something else, the
  one of a section of the sword among them (`Material_Texture2D_15`): solid for us.
- **No vertex stream holds a prop's UVs.** Its pipeline has the positions (`ATTRIBUTE0`) and the primitive IDs
  (`ATTRIBUTE13`, in shadow passes also 1). Its vertex shader fetches the rest by hand from
  `LocalVF_VertexFetch_TexCoordBuffer` (a typed buffer, `R16G16_FLOAT` in every draw seen) with the constant buffer
  `LocalVF`, whose first member is the int4 `LocalVF_VertexFetch_Parameters`: y is the number of UV sets, w the first
  vertex. The first UV of index value i (without the draw's base vertex) is entry `(i + w) * y + min(0, y - 1)`. That gives
  the game's own `TEXCOORD0` to the last bit in six draws of two frames (`tools/rdc/export_cut_props.sh`).
- **How they come to us.** The buffer's descriptor is the game's for that frame only, so the UVs are copied at the close of
  the list that drew the prop (`StageUvs` in `src/geometry/draw_geometry.hlsl`): a slot of the staging ring for each section with a
  stamp of its own, three half2 a triangle, less the whole number nearest to the triangle's middle (a half has no
  precision to spare far from 0). Any batch of the next 8 presents takes them with its build. A slot without its stamp (the
  list never ran) leaves the section solid until the next copy.
- **The masks' slots** are given back once more than 256 are held and theirs went undrawn for 240 frames. There were 512
  for the session, and what came after was solid.
- **A full BLAS pool.** A section's next BLAS is built beside the one in use. Where the pool had no room for it, the one
  in use was already gone, and the prop or person fell out of our scene until some came free. Now whatever keeps a build
  from happening (no room, nothing staged, a list that never runs) puts the one before back (`RoomForBlas`, `UndoBuild`,
  `UndoCharacterBuild`).
- **Two builds of one BLAS in one list hang the GPU** (`DXGI_ERROR_DEVICE_HUNG`, the first of them not finished). A prop
  drawn in a shadow pass and in the base pass is one section in one batch, and two draws that disagreed about its mask
  would each have built it. So a section is cut out when any of its draws lately was, and is built once a batch whatever
  they say. `tests/prop_masks_test.cpp` holds all of this; every offline GPU test now ends with DRED's report when its
  device is lost (`tests/gpu.hpp`).

## Props drawn twice: the ground of Chapter 10's airstrip (2026-12-25)

From the moment play begins on that airstrip our scene never again fitted the view (0 of some 79 judgements a second), and
the game's own light showed for good. Ours lay farther than the picture at 45% of the points: the sand was missing
(capture 37644).

- **What the game draws.** Seven of the nine meshes among that base pass's GPU scene draws are drawn twice from one index
  range: once solid (the rock; no pixel shader at all in the prepass and the shadow passes), and once by a pixel shader
  that discards by `Material_Texture2D_5` (the sand over it). Both draws have the same primitive ID: one object in two
  materials, not two objects in one place.
- **What we made of it.** One section by its index range, cut out as soon as any draw of it was. The holes in the sand
  went through the rock.
- **Now** a mesh's cut-out draws and its solid ones are two sections (`RecordDraw`, `kCutOutDraws`), each with a BLAS of
  its own, whichever a worker thread records first. In eleven captures every section is drawn the same way in the prepass,
  the base pass and the shadow passes: solid in all, cut out in all, or both in all.
- **The layer is left out where its solid mesh stands**, by comparing their placements on the GPU (`SolidThere` in
  `src/geometry/draw_geometry.hlsl`). It could stop no ray that the solid one lets pass, and a second, non-opaque copy of the ground
  would cost every ray near it. The same layer placed where no solid one stands stays, with its holes. The log counts them
  ("of a mesh drawn solid too N").
- **Cut out by something else:** 14 pieces of characters (glass and the like, 18 to 8,640 indices) are thinned by a
  dithered fade that reads no texture. They are solid for us.

`tests/prop_masks_test.cpp`, part 7, on two captures' props.

## The sun's shadow map of the level (2026-12-24)

Our scene knows what the game has drawn since the load. A building the player has not come by yet cast no shadow for us:
in Chapter 4 the big ship's hull had false sun on its pipes, tank rims and edges. The game has the answer at hand.

- **The pass.** The first of the sun's shadow projections covers the whole picture (pixel shader `MainStaticShadowPS`); the
  cascades draw over it. It reads a shadow map of the whole level's static things, made with the level, for this one sun.
- **The map.** Four typed buffers: `StaticShadowDepthTileIndices` (where the tile at a place is, -1 none; the places are
  `StaticShadowDepthTileRange`: the first tile and the one past the last, x and y), `StaticShadowLoadedTileData` (a bit a
  tile: in memory), `StaticShadowDepthTileData` (256 x 256 depths a tile, 16 bits each, two to a word, 0xFFFF open) and
  `StaticShadowDepthRanges` (a tile's first depth and how far they go, cm). A tile is 102.4 m wide, a texel 40 cm; its rows
  run against y. `StaticShadowDepthTileSize` is 0 in every frame.
- **The way there.** `ScreenToShadowMatrix` takes (x w, y w, w, 1), a pixel's clip space by its depth, to tiles and to
  centimetres along the light. With its rows R and the rows T of TranslatedWorldToClip, a translated world place goes
  there by M[k] = T[k].x R0 + T[k].y R1 + T[k].w R2 (and + R3 for the last row), which does not depend on where the camera
  looks (`sun_map::FromGame`).
- **Where the game counts on it.** Past its cascades, whose own constants say where they fade out: 36.5 to 50 m deep in play
  (45.5 to 50 at times, 65 to 80 on Chapter 11's airfield), and anything from 9.5 to 10 up to 29 to 35 m in cutscenes. They
  are read from the cascades' draws.
- **Ours** (`src/direct/sun_map.hlsl`, `sun_map.hlsli`, `tests/sun_map_test.cpp`): copied at that draw round the camera, three
  levels of 1024 x 1024 texels of 0.4, 1.6 and 6.4 m (205 m, 819 m and 3.3 km each way), what has come into reach and a few
  rows more every frame: 0.006 ms with a still camera, 0.061 for the whole. A texel holds the farthest the light comes at
  3 x 3 points, and a place must lie 0.5 to 4 m behind what shades it, asked 0.5 to 3 m out along its normal: shade only
  where the map is sure of it. Every sun ray of ours that ends in the open asks it, in all modes.
- **Its limits.** A static thing that the game has taken away since keeps its shade past the cascades, in the game as in
  ours. And the even shade the game has on far walls that the sun grazes is its 40 cm map shading itself: ours has them lit.

## Daylight against a real sky (2026-12-29)

The look's check for the open by day held our picture's mean to 0.75 to 1.35 times the game's, a made-up range against a
picture with the bake in it. In its place: how much light has open level ground in the shade beside the same ground in the
sun. The handbook's clear sky (`src/atmosphere/sky.hpp`) gives 0.36 at a sun 15 degrees high, 0.21 at 30, 0.18 at 40.

*What was wrong.* We paired the handbook's whole sun with its part-clouded sky, which belongs to a sun that is behind
clouds half the time. By that the shade had 0.44, 0.34 and 0.32 of the sun's light. The skies that the game draws, read off
the picture by what a clear sky has at each point, over a clear sky's light:

| Chapter | 4 | 6 | 7 | 9 | 10 | 11 | 12 | 13 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| The sky one sees (median of the opening) | 1.49 | 1.38 | 1.10 | 1.46 | 1.45 | 1.29 | 1.40 | 1.40 |
| Ours before | 1.59 | 1.94 | 2.21 | 2.21 | 2.21 | 2.21 | 2.21 | 2.21 |
| Ours now | 1.3 | 1.3 | 1.3 | 1.3 | 1.3 | 1.3 | 1.3 | 1.3 |

(Chapter 2's is seen through an inn's windows and Chapter 3's from inside a mine: neither tells.) It stays one number and does
not follow the picture: the reading moves by a third as the camera turns, and the light would with it. Over the films of
those chapters, some twenty shots each, it is the same to the last digit. Clouds before the sun are told as before, by a
sky over 1.74 times the part-clouded one.

*Under clouds, by night and in the rain* the sky is what the picture shows, and that did follow the camera: from 816 to 1,111
nits within half a minute of Chapter 5. A sky belongs to the place. So it is now measured by its parts (`SkyPartOf`: eight
round the horizon by three upward), each part is kept for as long as one stays there, and the light is the mean of all the
parts that were seen. A new part comes in over ten seconds. To and fro between two sides, one twice as bright as the other,
the light holds to 0.8% (`fit_seen_test --part shown_sky`).

*How it lies.* A clear sky is bright round the sun and dark opposite it: a wall that faces away from the sun gets 0.96 of what
an even sky gives it at 15 degrees, 0.84 at 30, 0.79 at 40. Tried with the CIE's own shape in every ray: right, but the
patch by the sun is four to nine times the mean, and a pixel's light strays 0.57 of itself from frame to frame for 0.41.
Capping the patch at twice the mean still leaves most of that. So the sky leans: 1 plus a slope along the way to the sun,
set so that the wall that faces away has the clear sky's light to 3%. Level ground keeps its light, and the noise is 0.409. What
it leaves out: walls across the sun's way get up to a fifth less than they should at 15 degrees, and those that face it 1.04 to
1.2 for 2.5 to 1.9, but these have the sun itself.

*The ground beyond our scene* sent back half the sky's light whatever the sun did. It is a fifth of the light on it now, the
sun's with it: 0.47 of the sky at 15 degrees, 0.9 at 40, 0.2 without a sun.

*In Costa del Sol* (the saved promenade, sun at 30 degrees, linear light): its floor in the shade has 0.166 of the light in the
sun for 0.228, 2.6 stops under it for 2.1. Photographers count two to three for open shade.

## The light on what a reflection shows (2026-12-29)

With the real sky the street's sharp reflections stood +0.152 over the reference at the 90th percentile of its tiles, the mark
being 0.15 (+0.145 before; the median +0.031). The sun, the lamps and the shadows at a reflection's hit are traced; the
bounced light there came from the cascades, which hold the light in the open air before a wall: 1.2 (Kalm) to 1.8 times (the
market) what reaches it. That was known since stage 7 and left, since the reflections came out no brighter than the game's,
which counts for nothing now. More frames do not help (+0.157 at 256), nor the bounce cache's switches 1 and 64.

Now one cosine ray from the hit finds it (`HitBounce`, probes_common.hlsli): what stands within 100 cm gives on the cache's
light there, past that the cascades' light at the ray's end counts. +0.098 at the 90th percentile, +0.016 at the median, the
sums 1.022 for 1.038, metals 1.040 for 1.070. It costs 0.13 to 0.23 ms in path tracing (Kalm, the ship's hall).
`pt_debug` 32 has it as before.

That one ray also showed a fault that had always been there: 21 to 49 reflections in 20 million were below zero, by a
ten-thousandth of a nit. The metalness of an albedo tile, 255 of 255, comes to 1.0000001, and 1 minus that times the
light is a negative light (`albedo.hlsli`, now held at 0). Beside the sun and lamps of a first hit nothing showed it.

## Light that came and went (2026-12-29)

In the hall of Cosmo Canyon's inn patches of light came and went on the far ceiling, the floor and the railing, the clock
held and nobody near. The user saw it in play. A cell of the bounce cache has one ray a frame, and the hall's day comes in
by one opening: one ray in some hundreds finds the sun on the floor, a thousand times as bright as the rest. The mean of 32
such frames is dark, jumps at each find and fades again, and the pixels round it go with it. Offline, on Kalm's inn by day
(`room_view.py`'s frame, `probes_test --view-drift`), half of the cells wandered by 31% or more.

So a cell keeps the mean of up to 1024 samples (`kBounceMaxSamples`), as many as its samples' spread asks for, and forgets
quickly only where its light changes (`bounce_watch.hlsli`, 12 bytes a cell):

- **Told by what changes.** The sun and a scene that grows tell every cell for two seconds; a lamp whose light changes by
  a third, comes or goes tells the cells in its reach (`FF7RT_LAMP_TELLS`).
- **Found by its own samples**, for what tells of nothing: a door, a lamp behind a corner. The mean place of the last 33
  samples against that of the last 500. This is a guess, wrong in one cell in 5,000 at a time, so it shortens the memory
  to 128 samples and not to 32.
- **Not passed on by the cells' rays.** Each cell told the next one, and the hall was told 99.8% of the time: cells not in
  use kept what they were told last and gave it back. Without that, 1 to 3% are told while one stands.

| offline, in the inn of Kalm | 32 samples | now |
| --- | --- | --- |
| a cell's light wanders by (median), the room | 31% | 8.7% |
| the same, by the door | 23.5% | 5.7% |
| the picture's mean | 36.9 nits | 36.8 nits |
| lamps down to a fifth, told: still to come after 64 frames | 0.20 | 0.20 |
| the sun down to a tenth or up five times: still to come | | as before |
| lamps down to a fifth, told nothing: still to come after 64, 128 and 256 frames | 0.20 after 64 | 0.86, 0.73, 0.55 |

The last row is the price: a change that nothing tells of takes some seconds. It is rare, for what gives light in the game
is a lamp or the sun.

In the hall itself (films of 90 pictures over 360 presents, the clock held, before and after; the share of the
picture, in blocks of 32 x 32 pixels, whose light swings by more than that):

| | by over 20%, before | after | by over 5%, before | after |
| --- | --- | --- | --- | --- |
| path tracing | 9.4% | 1.7% | 43.8% | 25.7% |
| ray tracing | 10.9% | 2.5% | 57.4% | 32.1% |

The picture is as bright as before (30.96 and 30.99 nits). What is left is mostly the noise of the pixels' own rays: from
another spot of the hall path tracing had 2.9% and 27.3% with the cells' memory, 0.8% and 18.5% without the cache. The memory costs 12 MB and no time that shows (0.0 to 0.1 ms on the street).

`tools/rdc/room_view.py`'s frame gives the first numbers again: `probes_test --view-drift`, and `--view-change
lamps=0.2`, `hidden=0.2` or `sun=0.1` for the changes. The log's cache line says how many cells are told and how many find.

## A place first seen (2026-12-12)

The hall's first look, counted as in the section before (`docs/plan.md`, "A place first seen"; batches by turns
against 85b09e9, our input alone with Ray Reconstruction's history anew every present, `rr_fresh`):
- **The grey before a tile is the first look's too-bright light.** An environment mesh whose material has no tile
  yet was the neutral 0.35, brighter than most of the game's: every mesh that grey (`albedo_off`) took the first look
  through Ray Reconstruction from 11.7% of the still tiles off at 1 s to 7.4%, its too-bright tiles 7.1% -> 2.9%, its
  settled picture 1.16x ours at the median tile. Not the captures' pace (every material captured by +0.6 s: 11.1%
  against 12.5%), the bounce cache's young cells, the floor (off 3.5% of our input at 1 s, held 4.5%, against 5.9%)
  or the textures' variance (offline, each tile its own mean: a cold frame as with the tiles).
- **A mesh learns its colour where the game shows it.** Until its tile lands, a mesh's record takes the G-buffer's
  base colour (times 1 - metallic) where the sections' sampling meets it, an eighth a sample (`src/geometry/learned_albedo.hlsli`;
  the sun shadow and AO pixel passes in the hybrid mode, the path-traced mode's sampler): offline every environment
  pixel took it, 0.022 from the G-buffer at the median pixel (the tiles' means 0.028, the grey 0.28). In game our input
  alone at 1 s 2.8% against 5.2% (six runs an arm), its too-bright tiles 2.1% against 4.2%; the still view's flicker
  and the settled picture as before (1.02x at the median tile), no frame-time step. A mesh only bounce rays meet (off
  screen) stays grey until its tile lands.
- **Through Ray Reconstruction the rest is its settle of our noise.** The first look 9.4% at 1 s against 9.0% (seven
  runs against four), where the game's own lighting through the same holds 0.4% (the repeat look 0.2%, ours 6.5%) and
  our input alone 2.8%: it settles a clean input at once and ours over 1-2 s, longer after a turn than after a cut with
  the camera still (3.4% at 1 s on four rays, "Our light where Ray Reconstruction has no history"). Its guide asks for
  less noise and samples uncorrelated between pixels (`docs/plan.md`, "Our noise after a turn").

## Our noise after a turn (2026-12-12)

The look route (`wait:5,:1.4@26,wait:5,:1.4@-26,wait:4,:1.4@26,wait:5,wait:5`) filmed through Ray Reconstruction,
`s112_tiles2.py`'s still tiles whose pattern held, more than 10% off the step's last 0.5 s, the first look (step 2) and
the repeat look (step 6) at 1 s, three runs an arm by turns:
- **Not its inputs or its model.** Our specular hit distance withheld 10.3% / 6.4% against 10.7% / 6.1% (the rough
  reflections' 0, as the surface's own motion: 10.7% / 5.5%); preset D 10.4% / 6.1% against F's 8.8% / 6.4% (the
  game's own lighting through D 0.4% / 0.4%); the game's reflections in place of ours 8.9% / 4.9% against 9.1% / 6.5%.
  The hybrid mode settles worse (12.7% / 9.5%).
- **No one term off settles it.** The bounce cache off 7.3% against 8.7%, the glow lights 8.2%, the lamps' ReSTIR
  history (M cap 0) 8.4% and 5: 7.6% against 9.7%, two together 9.0% and three 7.5% against 8.9%; eight rays a pixel
  8.9% against 8.7%: not the pixels' own noise. The maps (`s112_strip.py`): blotches a few 32 px tiles across over the
  whole view, strongest on the bar's shelves and ceiling, fading over 2 s; the game's own map flat but for the people.
- **The repeat look's extra is what Ray Reconstruction keeps from the turn, the first look's is ours.** Its history
  anew at each turn's end (a test key, F20, 1.38 s into the turn): the first look 8.0% against 8.4%, the repeat look
  4.4% against 7.2%; a whole cut (our lamps' history too) 9.2% / 4.4%. From a fresh history at the turn's end it
  reaches 8% at 1 s on a place first seen, where a cut with the camera still reaches 3.4%.
- **The floor moves.** With Ray Reconstruction's history anew at each turn's end in every arm, each floor cell held
  once it has a floor (`bounce_test=32`) took the first look to 3.5% (2.6-4.3) against 7.5% (6.9-8.1) and the repeat
  look to 2.1% against 5.1%, every run of it under every run without; the bounce cache off 6.5% / 5.2%. The floor is
  29% of our light at the fit pixels in the hall (the health line: 4.51 of 15.53), and a cell's floor is the mean of
  one ray's difference from the bake at one pixel in 16 a frame where that ray was open: a cell the view shows by a
  few dozen pixels gathers a few samples a frame, each about as spread as the floor itself, and its mean still moves
  by tens of percent a second after it is first seen.
- **Its samples and its mix.** With the history anew and the glow lights off in every arm (batch BA): every pixel
  a fit pixel (16x the samples) took the first look to 6.5% against 9.0% and left the repeat look at 4.2% against
  4.3%; each cell held 3.3% / 2.5%. More samples settle a place first seen, not a place seen again: a 2 m cell holds
  floor, wall and shelf, whose shortfalls differ, and its one floor is the mean over the pixels the view shows of
  each, so a turn that shows another mix moves it. Held from its first fits, the settled picture came 4-5% brighter
  (7.7 against 7.35): holding is no fix, the early fits are the noisy ones.
- **The floor's slots.** Every environment pixel fitting, into its cell's slot for the way it faces (batches BB-BD,
  no history reset): the first look 8.8% over ten runs against 11.2% over four of the build before, the repeat look
  6.3% against 6.7%. The ground's 2 m blocks are gone from the maps; the shelves' fine grain, the counter's rim and
  the rails stay (brighter for the first 0.5 s). A slot held once it has a floor: 7.4% / 4.7% against 7.8% / 5.8%,
  so the floor no longer carries it; a slot's memory of 48 or 16 frames 10.4% / 10.6% (it follows the view's mix).
  The game's reflections in place of ours 6.6% / 5.6% against 9.8% / 5.9%; eight rays a pixel 8.1% / 4.7%.
- **What is left is not one term (a702cb8, batches BE-BG, three or four runs an arm).** The bounce cache off
  8.9% / 6.2% against 8.6% / 5.6%; the glow lights off 6.9% / 4.4%, the drop in the tiles still darker at 1 s
  (2.7% against 4.7%: light that still comes in); the glow lights off with the game's reflections 6.1% / 5.5%
  against 8.0% / 5.9%, eight rays a pixel with those no further. Our lamps' direct light left out made it worse
  (9.8% / 8.6% against 9.2% / 6.5%: the indirect light, the noisiest, a larger share), and with everything above
  8.6% / 7.0%. The repeat look's tiles off are mostly darker at 1 s in every arm (4-6%): Ray Reconstruction's
  history from the turn runs dark and fills over 1-2 s, where our input alone (its history anew each frame) holds
  all but 2-3% of the tiles within 10%.
- **Ray Reconstruction settles our input at once; our input still learns the place (batches BH-BJ, three runs an
  arm).** A cap on a pixel's diffuse light at 4x or 2x the bake's: 9.5% / 5.4% and 9.0% / 5.2% against 7.8% /
  5.5% (fewer tiles off at 0.1 s, more at 2-3 s): no spikes to blame. Its history anew at each turn's end 5.8% /
  4.8% against 8.0% / 5.2%, our input alone (its history anew every frame) 1.0% / 0.5%. The camera still 6 s and
  its history anew (the test key F20 on an empty hold step, `:5+131/0.05`): 5.9% at 0.1 s, 0.6% at 1 s, as
  without. Anew 0.25 s after a turn's camera stops: 6.5% at 1 s against 8.2%. Offline (the bar, four rays, one
  frame's jitter held, `rr_frames --frames 320` over 64 frames of our input) from a reset 2.0% at frame 8 and
  0.5% at 32, twice the samples a frame halving it. So no correlation in our settled noise holds it (RTXDI's
  ReSTIR PT answer for Ray Reconstruction, a pixel's swap to its unresampled sample by how long it kept one,
  with firefly replacement and a history cap by duplication, its sample's `ApplyDLSSRRPreset`, is for that); what
  it averages after a turn is our input learning the place over its first second (our input alone by half-second
  windows, the first look: 5% off at 0.5 s, 3% at 1 s). Unseen: the user on the installed build, "I don't see
  any" (2026-12-12).

## Out of view, and a cache cell's one point (2026-12-13)

The user: is light from what is out of view not ray tracing's main gain over screen-space effects? Our scene holds it:
every control point of each environment group the game culls, characters and props out of view from the sun's
cascades, each lamp 300 s after its last draw. It lacks the lamps the game has not drawn since a load or a cut (the game
draws a lamp only while its bound meets the view, so a lamp's direct light on what is seen is never missing). On the
deck those are 8% of our indirect light, but the floor, fitted to the bake that has every lamp, puts it back: through
Ray Reconstruction 99% of the tiles within 4% with them or without (`docs/plan.md`, stage 7 item 7).
- **A bounce cache cell's light was the light at one point:** the update samples a cell at its stored point, which
  was the claiming ray's hit for the cell's life. With the camera still every cell in view is asked each frame and
  never freed, so a cell whose point lay by a lamp stayed bright all run, and which cells got which points was a race
  between threads: the deck's median tile 2-5% over the reference from run to run, its 90th percentile +0.12 to +0.23.
  One ray in 32 of those asking for a cell now makes its hit the cell's point (`kBouncePointShare`): steady.
- **Light near a lamp falls off fast:** the update and a miss's hop took the lamps' light at the lifted ray start
  (`WallSafeOrigin`, 2 cm and 0.2% of the distance along the normal). A lamp's light belongs to the surface point; only
  its shadow ray starts lifted (`LampsOverPiStochastic`'s `bias`). With both: the deck +0.03 / +0.12, the bar within
  the marks, Kalm (the sun alone) as before.
- **Measuring:** a lamp-lit view's tails need 768 frames to compare two builds (at 192 a run's 90th percentile moved
  0.05 with the fixed points, which made a bisect name the wrong commit), and the suite needs a lamp-lit scene:
  `pt_lamps`.

## Beyond the boat: a decode's sizes and a river's waterline (2026-12-13)

The first places played past the ship (the tests' save, slot 27, through Chapter Selection; the places' own saves in
`../build/test_saves`, `../tools/game.py start --save`).
- **The GPU lost twice in three chapter loads.** Kalm's inn, Chapter 2, about 50 s after the load: an MMU fault in
  many SMs (System log `nvlddmkm` 13 and 153), the game's message `DXGI_ERROR_DEVICE_REMOVED`; no report (it was
  off). Chapter 12's first cutscene (the Tiny Bronco, the world streaming under a flight), 2.5 min in, with
  `GpuCrashReport=1`: `DXGI_ERROR_DEVICE_HUNG`, no page fault, the one list under way stopped in our work at a list's
  close, the sixth dispatch after "the kept base pass and shadow mesh surveys and decodes": clear, mark, describe,
  size, place, then **decode** (`DecodeFromGame`). Its trail: one survey with 31 size requests (up to 1,279 frames old)
  and one decode, of a group the game had dropped and brought back three times in 40 s (8,294 to 27,084 meshlets
  cut).
- **One source of excessive work in the decode:** the stale branch. An entry is one meshlet, so Size gives it at most
  128 triangles, but the branch wrote `sized` of them (the entry's offset to the next placed one, or to the mesh's
  total), bounded only by the request's whole soup: with sizes that are not this cut's (an older generation's, or a
  region given to another since), up to a million triangles an entry, for each of 8,294 entries, over other meshes'
  triangles. `decode_test`'s case 6 (a mesh's total 100,000 more at the Decode) shows it without the guard: 100,062
  triangles written as stale, 540-558 words past the entry's range. Now an entry sized past one meshlet writes
  nothing, counts stale (the decode is dropped, the group cut again) and in its own counter, which the log's "Stale
  decodes" and "Guard" lines give (`src/capture/decode_core.hlsli`, counter 5).
- **Not yet known:** which writer leaves a decode sizes not its own. The tickets keep a finished request from running
  again while its status word is its own; a request in a list that runs after its generation was freed and its word
  given to another would run on regions that are someone else's. The guard's counter says whether and where it
  happens; the Kalm fault's step is not known (the report was off: `GpuCrashReport=1` stays in the installed ini).
- **The river's waterline (Chapter 12, the Bronco on the canyon river, daylight):** along the base of each cliff the
  water shows a band near white where the game's own reflects the dark rock: 99 nits there against 25 with our
  reflections off and 20 in the game's own, the open water 20 nits against 10 and 9. The band's level is what a sky
  of about 3,000 nits gives at a grazing Fresnel: the reflection rays from the water at a cliff's foot meet nothing of
  ours and take the sky. The ship's sea reflects only sky, so it never showed.
  **Correction (session 139).** The river bands came from actual hits. See "White cliff reflections" below.
- **The canyon's frames:** 1,505 in 27 s on the river, median 17.75 ms, no spike; our scene fit every frame; our GPU
  work 7.1 ms a present, 5.2 of it the path-traced light at the pixels (the ship's hall 7.6 with four rays).

## When two lists offer the same Size (2026-12-13, session 116)

A request can wait for its group for a thousand presents while each list that offers it runs promptly. The age in
the Chapter 12 trail measures that wait. It cannot tell us how long a particular list waited for submission.

- **Reproduction on Kalm's captured tables** (`manager_test`, late Size). Record group 12's B sizing pass twice.
  Hold one list while the other finishes B, the 32-present quarantine passes, and cuts D and A replace it. A status
  word means done only while it holds B's ticket. Once reused, the delayed list ran B again and changed 6,635 bytes
  in the work buffer. This gives a writer that can change sizes. The old crash report cannot establish that it did.
- **Recycling** (`capture_manager.cpp`, `Retirement`). After the normal quarantine, hold a range or word if a pending
  record was made during its lifetime. Reset or destruction releases an unsubmitted record, fence completion a
  submitted one. The old timeout freed a list's upload slot after 600 presents even though the game could still
  submit it. The test now waits a further 601 presents, checks the survey comes back, requires the entire work
  buffer unchanged, verifies A against the reference and checks the work allocation returns to its starting size.
- **Completion order.** Read a queue's fence once per present. If it advances during a scan by slot number, sampling
  it per slot can put an "already done" record in the ready set without the earlier one with the decode counters.
- **In game.** `Capture` counts records still pending at 32 presents once each. `../tools/check_place.py` checks this
  count and both decode counters through loading and play. Ordinary stale meshlets from streaming still get recut.
  An old request alone is no evidence of a delayed list.
- **First replays** (`22acce7`, `../captures/2026-12-13-late-size/`). One start each, no input after Continue.
  Kalm's inn (`kalm_ch2_start`, 8 windows) fit 2,944/3,008 times, all 64 misses in the first window. Chapter 12
  (`ch12_bronco_start`, 17 windows) played through to the river, 8,376/8,443 fits. Group `356869a438b3cbf8` cut
  at 24,412, 27,084 and 16,697 meshlets. The run did not duplicate the old 8,294 cut. Across both logs, 373,396
  records read including startup, none pending at 32 presents, no oversized entries, no unchecked decode, no GPU
  loss. Ordinary stale decodes dropped 22 and 75 respectively. Neither original fault is explained by these runs.
- **The Chapter 12 hang recurred** (`control/ReShade.log`, 12:14:25). F2 at 12:13:07 confirmed the game's lighting.
  The capture manager still builds geometry with F2 off. The same device hang without a page fault at dispatch
  #37 on the one list under way, again `DecodeFromGame`. Match the list address to its last trail row: present
  10,605, base with UVs, slot 774. It has 28 sizes, three decodes waiting over 2,000 presents and one new decode,
  `356869a438b3cbf8`. Session 115's list (present 13,560, slot 35) had 31 sizes and only that same new decode.
  Both lists were full (32 requests). The group had cut 8,294 meshlets this run, then reappeared and cut 16,505.
  No completed log window reported a late slot, oversized entry or unchecked decode. The stopped dispatch has no
  readback. Neither the entry bound nor the recycling fix resolves this hang.
- **Next diagnostic:** separate the decodes in a full batch and record each request's actual entry count and
  dispatch dimensions. Today every request, even a Size, gets the largest decode's grid (`survey.cpp`). A trail
  row says which requests were offered. Only the GPU knows which matched the pass and actually ran.

### Cabin lighting (2026-12-13)

Both control runs with geometry capture disabled (`Capture=0`, Ray Reconstruction still on) passed the hang point.
Under `../captures/2026-12-13-late-size/`, compare `bronco/flight.png` (path tracing) with `cabin/game-1.png`
(game lighting). Both are near the end of the same moving shot, a few frames apart. Path tracing flattens the
shadows on faces and turns much of the pilot's dark gloves almost white. Even the empty seat back on the left
has a median grayscale value of 103 against the game's 36 (x 311-437, y 210-277, 8-bit tone-mapped 1280x720
previews). This records the visible difference. It does not measure scene luminance or isolate the lighting pass
responsible.

## The Chapter 12 flight (2026-12-13 and 14, sessions 117 to 139)

The notes are in [the archive](archive/recon-202612.md). What stands:

- **The GPU hang.** The decode of group 356869a438b3cbf8 (request 31 of 32, 16,600 entries, 939,792 triangles) hung the
  GPU once. The hunt found a real fault: with two UV sets the game's UV stream has 8 bytes a vertex, and we read 4. The
  base pass's mesh shader now says which it is, by its digest (`src/geometry/mesh_views.hpp`). A shader not listed there gives no
  UVs, and a new one's loads are looked at before it is added. Whether that fault made the hang was never shown. Seven
  stress runs and every session since ran without one. If it comes back, `GpuCrashReport=1` names the step.
- **Buffers.** The game writes its UV and position buffers from a copy queue of its own, none of them between our draw
  and our replay. A trace of the transfers cannot tell mapping or residency.
- **White tiles.** A material whose whole tile is white with no metal is a placeholder: the mesh takes the colour learned
  from the G-buffer (`CopyAlbedo`). Before that the river's cliff shone in the water at six times the game's light.
- **Inside a moving set** the probes and the cache know only the world outside it ("The light on what moves").

## Streamed opacity and water inputs, 2026-12-23

On the Costa del Sol street the early and late resident textures
of the same group can differ by three mip levels while that
group stays resident. For a masked batch, keep the
copied width and height for **every** material in the second
half of its table. This includes the two constant cases. An
apparently opaque or transparent mip can resolve into holes.
Only inspect materials named by entries the batch reads. Reuse
its texture index and select the same level in the claim and
copy passes. Upgrade an existing record atomically only for a
larger level, restoring the previous record on claim overflow.
Use a new slot. A previous frame's record still has the earlier
row pitch. Keep the old slot owned by the group until its mesh
records are written again, then use the normal quarantine.
This costs 16 KiB per active mask table and 256 bytes per list.
Character and prop masks already refresh on their own schedule.
Base-colour tiles have a maximum side of 64.

Use `rdc_meshdispatch.py` with `RDC_SAVEBUF` on masked draws
3810, 3848 and 3866 of the street frame. Export their masks
with `export_masks_reference.py`. On these three and three inn
batches, `masks_test --gbv` saw 53 upgrades, 52 with previous
slots. The test binds coarse views at up to 64 texels a side,
restores the full textures and then binds the coarse views again.
It compares the new bits with a direct capture, keeps the previous
slots byte-identical and requires zero downgrades. See
[the in-game check](lighting-tests.md#leaf-shadows-after-loading).

The river water draw 5774 reads scene depth 2340. Its full depth
plane was identical to the opaque depth at composite 5680. The
draw's own depth target 2339 was closer on 1,089,762 pixels
afterwards. Use the water shader's existing **read** texture.
Its colour copy 227413 matched the pre-draw colour 2382 on all
2,073,600 pixels. On the beach, draw 14504 bound copy 315964
and target 2381, matching on all but one pixel. Both shaders
passed the two patch checks with DXIL validation. The copy
already holds exposed values. Undo the pre-exposure once.

Update on 2026-12-29. In both dumped shaders the direction at the cubemap
lookup favours the tangent. Let V point from the surface to the eye and N
be the normalized material normal. The game forms T = -V + N dot(N,V)
and normalizes 2T + N abs(dot(N,V)) before the roughness correction. That
stretch puts the mirrored rock too far below the bank. In the direction
clone only, use T + N dot(N,V). Match the two inspected shader digests and
the tangent, refraction and dot operations. Keep the old direction for an
unknown variant. No change to the transmitted scene-colour sample, its
depth-dependent attenuation, material normals, reflection response or alpha.

The current 16-byte record contains half RGB, signed scaled Z, the packed
address and share below, and two half fractions from the 2x2 footprint.
Test depth per tap and substitute traced light for any rejected weight.
Escaped rays get the environment capture, unavailable traces keep game
behaviour. The shader may still execute inline SSR. Its confidence is zero
on escapes and the colour is replaced on hits. At 1920x1080 the additional
four bytes cost 7.91 MiB. No world-space history or second water ray.

Before the update, the extra four bytes per pixel in `water_reflect.hlsl` hold
13 bits per projected coordinate and six for a weight. Limit
the weight to 52/64. Store the projected reversed Z scaled by
1,024 in the existing fourth half. The inserted loads use the
same texel in depth and scene colour. Fade from full weight to
zero between 1/256 and 2/256 relative depth error and over the
outer 4.5% of the view. Only visible hits use this path. A ray
missing the captured geometry preserves the game's colour and
confidence. A ray that hits something behind the viewer still
has its own traced colour.

## Character samples

A rough jacket does not need the sample count of an eye. The character queue in `path_indirect.hlsl` reserves one range
at each end of the pixel list using wave prefix counts, and `probes.hlsl` does the same for GI alone. Skin and eyes use
the upper end, descending. Every live pixel enters at most one range. The extra count is kept apart from the one that
drives the indirect dispatch. Empty waves, mixed shading models and a dispatch rounded up to a whole group all obey that
bound. A camera cut doubles character samples for two frames and leaves scenery alone. `tests/player_lighting.hpp` reads
back the counts and pixel indices.

On cut 24 of the Chapter 12 flight, compare the same 1152×856 crop
from the 4K output. Exclude the first tenth of a second. The captured
rate in RT rose from 41.7 to 53.1 frames per second on Performance
and from 31.7 to 39.8 on Quality. The median time in pixel lighting
inside the cabin fell from 7.3 to about 4.1 ms in Performance.
These development measurements include recording overhead.
Use unfilmed PresentMon trials for play speeds.

For a check on noise, warp neighbouring facial patches into the centre
frame with Farnebäck flow, interpolating to ±40 ms. Take the median
absolute deviation from their average in log2(0.2 + nits). In the
3–14 pixel band on the cheek the result was 0.0047 stop with game
lighting, 0.0050 before and after in Performance, 0.0050 and 0.0046
in Quality. On the forehead it was 0.0102 in game, 0.0173 and 0.0165,
0.0169 and 0.0178 respectively. Motion, lighting changes and RR all
contribute to the residual. The forehead still shows more variation
than the control.

### How far short of a lamp a shadow ray stops, 2026-12-25

A game lamp may stand inside a fitting of the environment's geometry, which the game never sees: it leaves such a lamp
unshadowed. So our rays stopped 25 cm short of every lamp in path tracing, and in ray tracing 1.2 times its source's
radius, 25 cm for the unshadowed. In Chapter 14's helicopter the rim light on a hooded man, one the game shadows, has a
source of 10 cm and hangs 12 to 25 cm behind his hood: both of our modes let it through the cloth onto the lining. A lamp
the game shadows (`extra` below 0 in `LampsIn`) is now reached to 1.2 times its source's radius in every pass, and the
clearance is for the unshadowed alone (`LampStop`, `src/lighting/light_origin.hlsli`; `tests/direct_history.hpp`, part 4). The
game's own light draws use no stencil test and no lighting channels (frames 12266, 20426, 22745 and 33127, by
`tools/rdc/rdc_lights.py`): a lamp that lights nothing but one person does so by its cone and radius.

### Lamp images and origin precision, 2026-12-24

A radial shader can use `DeferredLightUniforms_SourceTexture`.
The 538-lamp ship view has 12 such draws sharing one image.
Kalm's inn has 16 such draws with **three** different images.
All four observed bindings were 64×64 BC6H. The images varied
almost exclusively with latitude. The darkest band in one was
full intensity in another. Applying one image to all 16 draws
gave a game-to-replay energy ratio of 0.8370 on default lit
materials. Selecting by the resource actually bound gave 0.9996.
The difference from using bare lamps was 45.6% of bare light
in Kalm and 0.004% on the ship.

Read the SRV in its pixel shader state at the draw. Copy its RGB,
the two light axes and the slot stamp to the tail of the mask
buffer. The alpha slot count excludes that region. A lamp's
record carries the stamp in the word reserved for the identity
of emissive geometry. The high bit distinguishes them. Keep both
angular coordinates, so a pattern with horizontal variation can
be reproduced as well. The game samples using derivatives. Our
rays read the most detailed bound level and use bilinear filtering.
Only the winning sample needs a lookup for stochastic lighting.
Importance selection can still use the unshaped source.

The 99th percentile relative error of the lamp shader against
double precision was 0.105% in Kalm. It also appeared on pixels
with no textured light. The compiler emitted a subtraction from
a world position near 100,000 cm before adding the pre-translation.
Rounding the receiver to a float in world coordinates in the CPU
reference reproduced the error. Keep the independent double
reference. Bound the translated light position to the geometry
domain before subtracting the receiver. Applying `precise` to
the whole calculation also inhibited fusion far into the inlined
shading calculations.

### Interpreting cutouts at Costa del Sol

Of the quarter-grid depth matches lost by applying cutouts on
the beach, 76 came from the apparent ground behind the palm.
For these samples two opaque LocalVF dispatches contained the
actual foreground. Their mesh output projects onto 29 and 47 of
the samples respectively, in each case within 1% of the game's
depth. All 5,578 decoded triangles matched their mesh outputs
within 0.0022 cm. Without these props the opaque card can produce
a coincidental depth match. Use `export_meshlet_draws.py` for a
separate replay with these surfaces present.

### The circle beside Cloud's sword in the main menu, 2026-12-29

With path tracing, the blade held still long enough for a scan to find a small source. Its colour
already ruled it out as a fixture. Even so, the kept list sent its measured colour and 10 cm tracking
bounds to the shaders as a game light. The game's light falls off with distance and stops inside the
source sphere. A source with a radius of about 4 cm left a hard dark oval inside a bright patch on
the trousers. With a different idle pose the light fell on the wrist instead. Turning off just the
found lamps removed the patch, which returned when they came back.

Only the game supplies a lamp's own light. A scan can supply the soft light computed by
`LiftsFor`, after accounting for fixtures the game already lights. With none left the uploaded
record has no colour. With some left its own inverse reach is zero. Both grids exclude it from
the game lights, as do the direct pass and the ray hits that visit every lamp for change marks.
`lighting_profile_test` checks the blade, a fixture and a fixture covered by a game light.
`fit_seen_test --part lamp_draws` checks the exact sum and both stochastic paths at 3, 6 and 11 cm
from a found fixture of radius 4.62 cm.

Local check under `captures/hip-light/` with `cleared_ship.sav`, 3840×2160 HDR, frame generation
off. Compare `repeat_pt` and `check_pt`, opening frame 218. Each film has 240 native samples of
the 940×620 area from (2250, 1540). In the last 120 of each the raw lamp log still places the
sword light on the hip. In rows 275–594, 68–245 pixels left of the bright blade, the median number
of pixels with the blade's spill fell from 12,777 to zero (10-bit PQ, G ≥ 235, G − R > 55 and
G − B > 6). Replaying the same `repeat_pt` inputs through the kept list with the menu's 2048 nit
white gave a direct light from the blade in 1,752 of 1,752 updates containing it before the fix and
zero after. The game light stayed on in every one. The other control, `start_pt`, caught the wrist.
Verify the startup log precedes capture. A cold shader cache can take longer than the menu load.

### First-frame scenery samples in Kalm (2026-12-30)

Chapter 2 opening, PT Performance, 1920 × 1080 to 4K HDR, RR Auto requesting F, frame generation
and limiter off. Five presents each for six cuts. Same floor and right boxes as in “The first frame
in the inn”. Count pixels brighter than the next frame's neighbourhood by 0.05 / 0.10 PQ.
The interval is between the second and third capture timestamps of cut five, including recording
overhead. It is a warning about stalls, not an isolated GPU measurement.

| Scenery rays | Floor | Right | Floor peak ΔPQ | Interval |
|---|---:|---:|---:|---:|
| One, before | 11624 / 1501 | 1533 / 531 | .283 | 33 ms |
| Four throughout | 562 / 0 | 777 / 56 | .091 | 80 ms |
| Four on the cut only | 622 / 74 | 973 / 202 | .169 | 79 ms |
| One, repeat | 8028 / 508 | 1882 / 721 | .206 | 33 ms |
| Four on the cut, repeat | 550 / 12 | 763 / 112 | .109 | 86 ms |
| Two on the cut | 4215 / 255 | 1668 / 494 | .226 | 37 ms |
| Two on the cut, repeat | 4738 / 160 | 1413 / 466 | .170 | 38 ms |

In RecordPathIndirect the private trial raised one to four only for PT with since_cut zero
and no test override. It reduced bright dots but left a broader change on the next frame
(1044 floor pixels over 0.05 PQ against 16 and 47). Mean floor light fell from 4.40 to
3.75 nits in five frames. On repeat the second frame had 95 such pixels. Two rays left
only four on both second frames but also left 221 and 190 distinct first-frame spots.
Mean floor light on that first frame exceeded frame four by 22% and 21%, against 15% and
18% in the controls. Keep the normal budget. Hair in cut six stayed warm across all seven
starts. Five frames cannot rule out the later door jump.

### Tracking the door and hair in Kalm (2026-12-30)

Use the same PT Performance settings with the ordinary build. To keep all 32 presents per
shot at native resolution without recording the entire screen, use a new folder per run.

```
python tools/chapter_tour.py opening captures/door 2 pt --cuts 6 --frames 32 --set x0=2304 --set y0=630 --set y1=1200 --ini LampLog=3 --ini FrameLimit/DynamicFG=0 --ini FrameLimit/Limit=0
python tools/chapter_tour.py cuts captures/door build/door.png --first 4 --count 2 --gain 2
python tools/chapter_tour.py inn captures/door
```

Check that the two shots match before scoring. Track the darkest column by median over
rows 680–759 from x 3760, searching 12 pixels either side each time. Reject a groove on
the search boundary or one at least 70% as bright as the panel. Checking all 64 strips
at native size showed the sample remained on the panel, 18–31 pixels right of the groove.

| Run | Door first → mean of 28–31, nits | Largest step after frame 4 | First hair median, nits | Green share |
|---|---:|---:|---:|---:|
| A | 1.330 → 0.993 | 3.0% | 11.54 | 20.89% |
| B | 1.267 → 0.714 | 2.8% | 10.11 | 20.31% |

No sudden late jump in either run. The gradual fall leaves the first panel sample 34% and
78% above the late mean, well outside 5%. Compare the same moving view with game lighting
before attributing this to our probes. Both starts had warm hair without an isolated pink
frame. Report the fixed hair box only through frame three. By frame 14 it shows the wall.

The neighbouring panel 36–23 pixels left of the groove fell too. Its first sample exceeded
the late mean by 30% and 74%. Divide the right-to-left ratio each frame by the ratio of
the two late means. It stayed within 5% of one in both films. Look for a shared change
before treating the right panel in isolation.

### Door edge flash in RT (2026-12-30)

**Caught once.** The earlier right panel check misses the strongest change. With the same crop,
record RT Performance, frame generation off. In shot five, track the median 61–70 pixels left
of the groove across rows 680–759 (`chapter_tour.py inn`, edge column). Another ten pixels
left mixes in the trim. At 100 ms a bright band appeared along the jamb. It was still visible
at 753 ms. The right panel changed only 2.5% at the onset. The left centre rose by 22%.

| Run | Edge at frame 2 → 3 | Frame 7 | Near 330 ms | Last, nits |
|---|---:|---:|---:|---:|
| Game, 32 frames | .482 → .477 | .474 | .466 | .466 |
| Game, 64 frames | .477 → .482 | .474 | .469 | .463 |
| RT, view 7776 | .828 → 2.551 | 3.299 | 2.850 | 1.488 |
| RT, view 7725 | .863 → .809 | .763 | .733 | .635 |
| RT, rotation trial | 1.108 → 1.095 | .989 | .805 | .685 |

Use `inn --bevel` with game lighting. The bright lip 8–16 pixels before the shallow groove
distinguishes it from a similar dark strip. The game reached 346 and 649 ms. Its right panel
went from .569 and .565 nits to .556 and .557 near 330 ms. The much larger drift seen in
both PT films also appears in both normal RT films, separately from the flash.

All three RT starts drew 52 lamps and kept 63, with 56 changes. For the private trial only,
set g_asked_frame to 7776 in RecordUpdateAsked on each cut. The actual view was 7652.
Reusing the rotation alone did not reproduce the flash. Per-pass light choices, ordinary
probe updates, earlier lighting, geometry and reconstruction history remain uncontrolled.
Next replay the failing view's light selections too and compare the input before reconstruction.
Keep the timing and edge sample in regression checks even if the panel centres pass.

**Seed controls and regression test.** Run `chapter_tour.py inn FOLDER... --check-edge`
with at least 32 presents. Use a separate invocation with `--bevel` for the game. This
fails on a rise over 25% between adjacent edge samples. It flagged the failing film
at frame three (3.079×) and no others in 12 recordings. The next largest rise was
1.097×. This screen for abrupt changes does not test the 5% settling goal.

| Private RT trial, inputs set from view 7776 | Actual cut views | Largest adjacent increase, ratio |
|---|---|---|
| Asked probes, fixed rotation and per-pass light selection seeds | 7733, 7750 | 1.015, 1.014 |
| All probe passes, including ordinary update phases | 7653, 7717 | 1.050, 1.014 |
| Pixel light passes alone, first 32 frames | 7687 | 1.020 |

For asked probes use 7776 plus the update index in the per-round hash. For all probe
passes use 7776 plus the probe update counter for the frame and rotation, restoring
the original frame before the bounce cache. For pixel light alone set pixel_in.frame to
7776 plus frames since cut. Each override applied at every cut in its own build.
None forced the flash. This cannot exclude a particular earlier history, lamp list,
ray hit or interaction between passes. Retain the unmodified sampling in the build.

## First light in the moving cabin (2026-12-31)

The walls of the Chapter 12 cabin move with the plane. At a cut the moving
surfaces have new keys. In the captured cabin the first frame made 4.08 million
lookups and missed every one. Each hit could trace four bounces to reach the
windows. Only 0.04% missed on frame two, but the first update of that cache had
only the probes for the next wall. The people went dark for a frame.

On a new shot, if at least half the pixels queue for diffuse lighting of
moving surfaces, take one of each pair of queued pixels and trace its first
direction. Use the same opacity tests, strand transmission and cell jitter as
the full pass. Light the cells they ask for with eight paths each. A path
continues along moving walls up to the same bounce limit as a pixel on a miss.
Then trace all pixels as before. The ordinary update picks up where the
prepared part of the list ends. Both passes use the existing buffers.
This applies to PT and joint RT, with contact and the moving cache enabled.
It does not affect the separate shadows and AO preset.

With the usual short update before the pixels the first frame took about
14 ms for indirect light, down from 37 ms, but reached only 81% of the
settled light. The longer paths corrected that loss. Four paths left
more variation across 32-pixel tiles. At eight paths in a 20-cut comparison
the mean absolute tile error on frame one was 12.4% against 12.9% before.
On frame two it was 12.5% against 37.5%. Preparing a small queue in Kalm
cost about 0.9 ms with little change in the picture. The coverage check
keeps that view on the ordinary update.

### The cabin replay

The [moving-set test](lighting-tests.md#moving-cabin-cuts) marks strands
and bright surfaces as in play. Twelve cuts with seed 3714, PT Performance.
Ratios are the mean incident diffuse light over all pixels in each group
relative to the same group in the uncut view, before Ray Reconstruction.

| Subject | First frame before | First frame now | Second frame before | Second frame now |
| --- | ---: | ---: | ---: | ---: |
| Whole view | 0.990 | 0.996 | 0.804 | 0.988 |
| Skin | 0.954 | 0.982 | 0.588 | 0.967 |
| Hair | 0.915 | 0.987 | 0.553 | 0.982 |
| Bright surfaces | 0.953 | 0.984 | 0.659 | 0.982 |

### Timings in play

One pair of unfilmed, instrumented flights. At 4K DLSS Performance with
frame generation off and PT Performance, seconds 3–146 included 20 full
updates in each run. The new passes prepared cells at 19 of those cuts.
Mean GPU busy time on the 20 frames fell from 58.1 to 39.9 ms. The
compacted lighting passes including the cache update fell from 30.4 to
11.6 ms. Frames over 50 ms of GPU work fell from 16 to 4 across the two
runs. Some long presents remained. These are diagnostic timings for
individual frames. Compare average rates separately on regular builds.
