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
shaders), the GPU-scene props none. Three of the four shaders (42 draws, 0.24 M triangles) first fade by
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

- The members our code reads, by byte offset (`src/view_layout.h`, included by C++ and HLSL alike):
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
- With frame generation (DLSS-G, the user's setting) ReShade's present event comes for every shown frame, the
  generated ones too (FF7RebirthMods FrameLimit counts 2 per game frame), so presents do not count frames; our frame
  counter counts presents (quarantines and periods in presents are at least that long in game frames).

## What casts the game's shadows (2026-11-08)

Kalm, every indexed draw with its depth target (`tools/rdc_draw_targets.py`, `captures/draw_targets_f8775`) and the
shadow passes' pixel shaders (`tools/rdc_draw_ps.py` with `RDC_MIN_TARGETS=0`, `captures/shadow_ps_f8775`):
- The cascades' atlas (4096 x 2048 `R16_TYPELESS`) gets 209 indexed draws in 8912-11031, every one a skinned or GPU
  scene draw whose vertex shader binds `ShadowDepthPass` (vertex shaders 109955, 109949, 109977, 117963 and six
  more), no colour target, a 2040 x 2040 viewport per cascade. They draw the same sections as the base pass: Cloud's
  hair, body and sword are the same index buffer ranges.
- A base pass section casts when a shadow depth draw draws its index buffer range (`tools/export_casters.py`): 104 of
  Kalm's 177 do, 73 do not. Left out per section while the rest of the mesh casts: every character's face parts
  (Cloud's face, 17,916 triangles, pixel shader 3986; the eyes, 110087, 64 triangles on an NPC; a 150-170 triangle
  section with 110061; the masked lashes, 110084). Left out whole: the lamp posts (a 4.45 m pole, 1,951 triangles,
  and its 108-triangle head), the lanterns of the wall shrines, two other props, and one 225-234 triangle masked mesh
  per NPC (110084). So in this game the lamp posts cast no sun shadow at all.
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

`tests/sun_shadow_test.cpp` on Kalm: one ray per pixel (`src/sun_shadow.hlsl`) from the scene depth's surface, offset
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
  `Material_Texture2D_5`; the add-on keeps that flag with the section) gets, from the base pass draw, the mask's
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
  (7, 5,873 pixels), cloth (8, Cloud's clothes) and eye (9). Unreal's hair model keeps the strand's tangent in G-buffer
  A, not a normal, so our normal offset and facing test are wrong there. Next: by shading model, hair offset toward the
  sun only (a few cm), and skin, foliage, hair and eyes traced also when facing away (offset to the sun's side), as the
  game lights their transmission from `.y` of the same texture.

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
  side (5,873 pixels, 1.6% "facing away" by its tangent).

`src/sun_shadow.hlsl` now reads G-buffer B: hair (7) starts its ray `hair_bias` + 0.002 per cm of distance toward the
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
cards). 8 cm is the default (ini `HairBias`). The skin pixels left are other sections' contact shadows 0.1-9 cm away
(hair on the face, an arm), sharper than the game's blurred cascades. The test now fails if more than 1% of the hair
is shadowed where the game lights it, or if fewer than 80% of the skin pixels facing away that the game lights are lit.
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

Build 2's judgement of our scene's fit (src/scene_fit.cpp) is a compute pass reading the depth at the first of our
passes in a list. The scene depth (res2289, the base pass's depth target at 11450) is in DEPTH_READ |
NON_PIXEL_SHADER_RESOURCE | PIXEL_SHADER_RESOURCE (its depth plane; the stencil plane in DEPTH_WRITE) at the first
local light 14287 and the sun's draw 14481, so compute may read it there; at SampleGI 14538 and the composite 14568
the depth target is in DEPTH_WRITE, and SampleGI reads its depth through its own input, which is what our pass there
judges with (the scratchpad's rdc_depth_states_at.py).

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
  `tools/direct_light.py` (numpy) and `src/direct_light.hlsli`; each gives the game's own light draws back. The game's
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
  distance; G-buffer B's bit 5 picks View_LightModifierDirectionalLight and the fog contexts scale it, 1 in every
  capture. 165072's light texture is a lat-long image in the light's (Direction, Tangent) frame (64 x 64 BC6H, 0-1,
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
in those frames (`../tools/cpu_sampler.cpp --watch`, `../tools/cpu_hitches.py --waits`) named two causes, and the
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
`../tools/cpu_hitches.py --game "thread #0"` on the three runs with such frames), while the render and RHI threads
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
`../tools/cpu_hitches.py --under RVA`). They are one chain on the game thread: a tick of the game's (`b38904`) hands the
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

The bounce cache's cold start (`src/bounce_cache.hlsli`; the pixel rays claim cells at their hits, the update lights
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

A glow light's light is its section's learned glow (`src/section_albedo.hlsl`, `Finalize`): a running mean of its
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
  base colour (times 1 - metallic) where the sections' sampling meets it, an eighth a sample (`src/learned_albedo.hlsli`;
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
  decodes" and "Guard" lines give (`src/decode_core.hlsli`, counter 5).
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

## Isolating the Chapter 12 decode (session 117)

Goal: one dispatch per decode, in request order, with a grid sized for its entries. No triangle dispatch for a
Size. Look up the matching element once in Place and reuse it in Decode. Keep the existing ticket, counters and
soup layout. Record the grids in the crash trail and check completed matches separately.

Pass checks: exercise all 32 slots with mixed modes, missing and already-served groups, dissimilar entry counts
and a second row. Check the last entry and its UVs, exact counters and no duplicate stores. Require the manager's
Kalm reference, the GPU validation suite and fresh Chapter 12 runs past the flight. A clean replay without a
matching full batch does not exercise the original case. The old reports show where execution stopped, not why.

### What stopped and what to test next

`3ed90ec` passed all 36 GPU validation tests. The first control with the game's lighting on hung again
(`../captures/2026-12-13-decode-grid/game-lighting/ReShade.log`, present 10,554, slot 594). The first decode
(#37, 13,397 entries) finished. The next (#38, request 19 of 30) stopped. Its group was `356869a438b3cbf8`,
16,505 entries. This rules out a full batch as necessary. DRED reported no page fault, but the graphics driver
reported MMU faults at 12:46:19, as at 12:14, 10:43 and Kalm's 10:31. These events identify no buffer.
The path-traced replay passed the same 16,505-entry decode in a full batch and found 21,240 stale triangles
(`path-traced/ReShade.log`, present 7,403). All three stopped lists followed a long wait between cut and Size.
The last recorded Size ages were 195, 381 and 419 presents.

Test whether the cut has gone out of date before the decode reads vertex data. Keep the mip hash from the
survey that actually copied the table. If a delayed cut has since lost its match, recopy and cut again. Require
Kalm to skip a superseded cut when the base pass comes back, keep the last good geometry, decode the replacement
and recover all storage. An unchanged selection must still complete. Check for the refresh in the flight logs,
follow the replacement and require travel past the hang with the game's lighting and with path tracing.

### Refreshing selections and what still fails

- In `manager_test` the base pass goes away, B is cut, then the game changes the resident mips to D before
  drawing again. The original code decoded B first, with the wrong geometry and UVs on 26 of 278 meshes.
  Now A stays in use until D is ready. Both a 196-frame wait before Size and a 15-frame wait after Size give
  D's 88,635 triangles and UVs exactly, with only one decode, and returning to A recovers all five allocations
  and the status words. Phase E still covers an unchanged selection through a long absence.
- `ProcessSurvey` takes the resident mip hash when the culling copy runs, instead of assuming the table stayed
  the same since planning. Phase D now avoids a redundant rebuild. `Advance` compares it with the latest survey
  while waiting to decode, including waits for storage. A mismatch discards only the pending generation and
  requests another copy. After a long absence the returning base pass also needs a recent culling survey.
  This is a CPU readback. The contents of the GPU tables may still change before a dispatch.
- With a refresh only after 30 frames, the control stopped at present 10,697, dispatch #37, group
  `356869a438b3cbf8`, 15,631 entries in a **new** cut, 16 frames into its decode stage (`refresh-game/`).
  Comparing on every pending decode caught that change at cut age 3 and two more in the same group.
  The control then stopped at present 10,912, #37, slot 249, **another group** `6742fd001b83095e`, request 3
  of 32, 3,218 entries (`current-game/`). No other decode in this batch. The renderer was still capturing
  geometry with F2 off in all three controls. All six GPU losses since Kalm had 14 MMU fault events apiece
  in the graphics driver log. The driver recovered after each fault. Stop repeating this
  control unchanged. A stale cut was real but refreshing it does not resolve the GPU fault.
- With path tracing, `current-path/` reached the river, as did `path-traced/` before the refresh. Each ran
  17 windows after Continue. The new run rejected 16,505 entries at present 7,401 (cut age 188, the mip hash
  changed), then 18,664 at 7,408. The group later decoded 19,189 entries at 8,640 (request 25 of 32),
  1,080,562 triangles stored and zero stale. Across the log, 416 refreshes, 184 completed decodes, one rejected
  for stale triangles (before, 381 completed, 53 rejected). The scene fit 8,417/8,479 judgements against
  8,417/8,468 before. The previous session had 67 misses. These are individual runs. Neither timing nor the
  scene's completeness away from the view follows from these counts. No late records, oversized entries or
  unchecked decodes in either path-traced run.
- Repeat with the shared analysis Python and `tools/check_place.py OUT build/test_saves/ch12_bronco_start.sav
  --windows 17 --pictures --full-decode 356869a438b3cbf8` from the repository root. `--game-lighting` labels and
  checks the F2 control in the log. `stopped_decodes` matches single-survey closes to the latest trail row
  by list address. It reproduced all three dispatch identifications above. The first unfinished operation is
  a clue, not proof of the faulting memory access. Next isolate the index, position and UV reads within the
  decode using independent GPU steps, checked against the recorded Kalm tables first.

## Separating the geometry reads (session 118)

With GPU crash reporting enabled, give the meshlet and vertex indices, positions, and UVs separate dispatches
with a barrier between stages. Keep the normal pass when reports are off. Require an independent check of
the compiled shaders' bindings, matching triangle bytes, UVs and counters on a mixed batch, correct attribution
of the report for multiple requests, and Kalm's exact scene through both base and shadow passes. Check stale
and already completed requests. Run GPU validation offline before using this path in game.

Lighting checks: compare the same cliff surfaces at the dark and bright ends against the game's lighting,
separately from water. For the cabin, establish which geometry the lighting sees before changing brightness.
The observed loss of shadows alone cannot distinguish a missing blocker from excessive ambient light.

- The first step writes three indices into each triangle's 12 bytes reserved for UVs. The second reads
  those indices, checks the positions against the bounds and marks any stale triangle with missing indices.
  The last replaces each triple with the actual UVs. There is no extra allocation per triangle.
  `tools/check_shaders.py` checks the compiled base and shadow shaders' game streams at each step.
  The mixed batch in `survey_test` gave identical output with and without the split, including the stale
  case. In GPU validation mode `manager_test` and `shadow_group_test` now use all three steps on Kalm.
  `../tools/check_place.py` uses the trail's `split-decode` label to identify the step, counting each
  intervening barrier once. Old reports still use the single grid per request.
- **Cliffs, parked river save.** In `../captures/2026-12-13-beyond-the-boat/dumps`, convert the two-frame
  linear RGB means to luminance in nits (BT.709 weights times 80). In [1300,1826) by [180,554) on the
  right cliff, select the darkest tenth of the game's pixels, then read the same locations in each image.
  Medians were 2.03 nits in the game, 10.72 in path tracing and 7.61 with our reflections disabled. For
  the brightest tenth they were 77.72, 71.69 and 78.79. On the left [238,600) by [256,484), the dark
  medians were 2.88, 9.61 and 7.20. Neither crop includes the water. Selecting the dark pixels afresh
  in each image also shows the loss of contrast (right cliff's 10th percentile 3.35 vs 10.43).
  `reflections=0` also selects the hybrid indirect light in `ActiveAmbientEngine`. Compare it with
  `path_indirect=0` to hold the indirect method fixed.

- **Chapter 12 replay.** `../captures/2026-12-13-split-decode/pt`, build `ac3791c`, one-second log windows.
  The 32-request batch at present 8,459 completed request 25, group `356869a438b3cbf8` with 19,189 entries,
  1,080,562 triangles and none stale. 9,114/9,121 scene judgements fit. No late records, oversized entries or
  unchecked decodes. Reached the river. No GPU loss to attribute to a step. No repeat of F2 during flight.
- **Barret, camera cut 24.** `pt/24.png` and `game/24.png` are previews from separate runs timed to the same
  NPC Motion camera cut. The control used `Capture=0` and `Enabled=0`, Ray Reconstruction on. It has no lamps
  line for the launcher to wait for. That wait failed, but a separate watcher recorded cuts 13-25 from the
  same run before close. `game.py` now uses the existing timed wait for that setting. Compare the 4K scRGB
  samples in nits (`24.npy`), boxes in 1280x720 preview coordinates scaled by three. In [500,730) by
  [110,330) the median was 23.14 vs 3.31 nits, the forehead [590,710) by [133,203) 28.47 vs 3.92.
  At cut 20 the seat [503,606) by [253,465) measured 12.69 vs 1.85. These moving shots are close in time,
  not frame-locked. The game's depth, first ray hit and caster hit agreed within 1% for all 7,138 points
  of the face box in `check_114.bin` and 3,002 of the seat in `check_100.bin`. The log writes checks one
  window after it requests them. This says nothing about what a ray leaving that surface will meet.
  In `check_80.bin` a moving mesh (`a0f8d9c34519aeaa`, 7 sections) filled the raw camera rays at a median
  1.67 cm. **Zero** of the 129,600 nearer hits remained with the game's visibility rules. Check the
  "stay so seen" line before treating a raw near hit as a wrong mesh.
- **River after the flight**, a different angle. Four HDR10 frames per step, 100 presents to settle each.
  Within x 1218-1859, y 132-445 (1920x1080), the 10th percentile in nits was 19.22 and 19.31 for two
  baselines, 19.35 without the fitted floor, 19.40 without glow, 18.90 for hybrid indirect, 18.37 for hybrid
  with game reflections, 13.22 with the game's lighting, 19.26 restored. Right cliff depth and caster
  agreement at least 99.9% in checks 149, 152, 157, 166, 172, 179, 184 and 188. The reflections alone
  account for little of that view's difference on rock. The water is a separate problem.

- **Isolating the cabin reflections.** Trigger the installed capture key on cut 24, each step 2 HDR10
  frames at scale 2 after 23 presents. Use the same face box as above, now [750,1095) by [165,495).
  The head turns across that box. Compare the order and size of the change, not exact ratios. In `terms/`,
  default, `pt_debug=2` (zero the characters' diffuse irradiance), default again gave medians 23.64, 19.36
  and 26.21 nits. With `path_indirect=0` (hybrid) and our reflections it was 33.59, with the same hybrid
  and `reflections=0` it was 5.70, back to default 29.91. In `reverse/`, hold hybrid throughout and switch
  only reflections. Game, ours, game, game, ours gave 2.97, 30.77, 6.59, 5.50, 32.81. Exclude the last
  step labelled restored, which fell in the next shot. The 33.59 and 6.59 samples were logged as written
  2.79 and 3.01 seconds into the same shot across runs. This identifies the reflections path as the first
  place to investigate. Next distinguish the light on a hit inside the moving cabin from a ray taking
  light from outside, including the far field. Keep the cliff and water tests separate.

## Cabin reflection test (session 119)

Check the light reused by skin reflections in cut 24 of Chapter 12. Isolate the character pass, separate
light past the first metre from light on a hit, then keep moving surfaces in the ray's way before consulting
the static probes. Compare the same face and seat areas from session 118, including a same-frame split and
the full image in motion. A change must restore shadow detail on skin and the seat without blackening them
or changing open sky and rock. Keep the game's lighting settings. Check the ordinary outdoor and interior
references and all 36 GPU tests before committing. A ray that reaches open space must still receive light.

- **Cause.** The skin models skip the glossy queue. Their rough reflections take the character
  diffuse rays' radiance, even with `pt_debug=2` zeroing the diffuse output. At one metre a miss took
  `FarFieldAt`. Its probes trace only `kStatic`. A moving interior behind that point could never block
  that light. The first diagnostic build (`s119-cabin-test`, `../captures/2026-12-13-cabin-light/probe/`)
  compared the original, a longer check for dynamic surfaces, no light from open directions, and no
  reused character reflections. In the face box at cut 24 these gave 23.97, 2.34, 0.69 and 4.04 nits,
  then 30.02 restored. Different poses. Suppressing all open directions loses the light through openings.
- **Correction.** `PathIndirectChar` passes `GatherRaySharcFast` a second distance when its rays include
  characters and props. One closest-hit query reaches across the cabin (8 m). Within 1 m it works as
  before. A first hit on a moving surface in the extra distance now returns that surface's light. A
  static surface there still takes the field at 1 m, as does a miss. An absent field retries to the full
  ray limit as before. A moving mesh behind a static wall cannot take the wall's place. No name or
  scene test, no gain change. This applies to path tracing's character diffuse and reused reflection
  samples. The separate glossy rays, water and environment pass have their previous ranges.
- **Replay.** From the repository root, use the shared analysis Python with
  `tools/check_cabin.py captures/NEW_FOLDER --replay` (4K HDR10, the existing capture key and test save).
  Without `--replay` it measures the recorded folder only. `pt_debug` 1 and 8 put the original reach on
  even and odd squares, 9 everywhere. Each photograph averages four frames. Half-size captures give
  64-pixel squares, compared without their outer 12 pixels. The checks require the whole sequence in
  one cut, both assignments to show the contrast on the seats and face, the corrected face median
  within a factor of two of the game's control, and the cliff's 10th percentile within 5% across the
  full-frame switches. These are regression checks for this save and view, not lighting targets.
- **Results.** `../captures/2026-12-13-cabin-light/proof/`, 7,928/7,942 scene judgements fit. Barret's
  face (cut 24) 2.52 nits in the first full frame set vs 23.14 previously and 3.31 in the game.
  Short vs long on the same frame sets, 21.46 vs 2.84 nits, then 27.83 vs 3.17 with the pattern
  reversed. The right seat at cut 14 was 26.28 vs 2.47 and 25.77 vs 2.53. Cut 20's seat was 12.84
  vs 4.68 and 15.09 vs 4.75. At the river, right cliff 10th percentile 19.49, 19.39, 19.35 for long,
  short and long. The separate cliff discrepancy remains.

## Cabin in motion (session 120)

Check for short pulses while Barret sits behind Tifa in cut 20. Distinguish local lighting from
a camera cut or a scene fit transition. Check the metal on Aerith against the game, with the same
display pipeline and the same shot. A correction should remove the pulses across repeated flights
and leave narrow specular highlights and surface detail on metal. Check the floor and dress too.

- From the root, with the shared analysis Python, run `tools/cabin_motion.py FOLDER --replay ARM`
  with a fresh folder per flight. As in `check_cabin.py`, use the Chapter 12 test save, 4K HDR10 and
  CaptureKey 220. `game` runs with capture of geometry and lighting both off from launch. `pt` uses
  path tracing. Both film the pullback, first the seat at left and Barret behind, then the jewelry.
  `terms` keeps the first film unchanged and samples the later shot at defaults twice, then with
  pt_debug 64 (no first-hit bounce in GatherRayDirectSpec), 4 (diffuse hits only), and default
  again. `dark` repeats that test without local lamps in the renderer (ProbesLamps=0, including
  the list used by DirectLightPT). Omit --replay to read saved films. This is a diagnostic.
  The script fails on incomplete recordings. A peak alone needs visual confirmation.
- Original films in `../captures/2026-12-13-cabin-light/motion` kept every other frame. The two
  bright intervals in cut 20 are at indices 14 and 16-18. Only the later close-up retained its
  timestamps. The new captures under `../captures/2026-12-13-cabin-pulses` time each frame from
  the logged cut. Inspect the raw median luminance of a surface in nits, using PQ decoded
  independently per channel with BT.2020 weights. The pulse search samples a 2-pixel grid,
  averaging 5 by 5 sites. Count a site over both neighbours' local maxima by more than 50%
  and more than 0.5 nits, allowing motion up to 12 display pixels per sample along either axis.
  The successive frames test catches a broad rise even when moving hands cross the view.
- At one sample each side, `pt` peaked at 8,788 sites (frame 45, +1.509 s), `terms` at 7,006
  (frame 8, +0.466 s), `game2` at 889. Barret lights from underneath for a single frame in
  each of the first two films. Both pulses follow recovery of scene fit (by +0.263 and +0.228 s
  respectively). In `terms` the fourth spot first appears at +1.068 s, well after the flash.
  Spot 55, already present at the cut, is 11 m from the camera at world Z -607 cm, radius
  15 m. The position makes it worth checking. No glow lights were active.
- In the crops of Aerith at cut +3.526 s (`pt`) and +3.557 s (`game2`), use coordinates from
  (2550,1146) in display pixels. The lower bracelet [182,280) by [890,912) was 60.65 vs 4.81
  nits, the buckle's bottom edge [1124,1196) by [912,918) 259.70 vs 3.79, the adjacent dress
  [380,452) by [828,918) 22.58 vs 47.55. Medians of hand-checked patches at similar poses.
  Over +3.28 to +4.17 s the two larger boxes in the script include the fabric. Their median
  counts of pixels over 100 nits were 10,964 vs 366 at the wrist and 2,750 vs 0 at the belt.
  In check_104 of `pt`, the wrist area [334,357) by [242,260) and buckle area [459,468) by
  [256,258) in the 480 by 270 depth check agree with both first hit and caster within 1%.
- `terms`' first sample precedes the buckle's entrance. With the buckle in view, the belt box's
  99th percentile was 251 nits, 208 without bounced light, 261 with diffuse hits, 268 restored.
  The bracelet regains dark areas without the bounce but the floor loses light and the buckle
  still appears luminous. These are successive poses, not a measurement of exact contributions.
- The `dark3` flight with local lamps logged only still flashes (+1.422 s, frame 48, 8,193
  sites at one sample each side). The belt is still bright at the restored step (266 nits at
  the 99th percentile) and at the step without the first-hit bounce (210). Neither symptom
  requires a local lamp. Scene fit recovered by +0.215 s. Earlier attempt `dark2` filmed the
  preceding shot due to an extra reset at the title. The tools now recognize the durations
  of the preceding shots. Only use the target shot for these comparisons.
- **Diagnostic only**, `shadow` (temporary shader patch saved beside that folder, then removed,
  installed add-on and ini restored byte for byte). The two offline GPU validation checks
  probes_rr and pt_reference passed with the diagnostic build. This validates the ordinary
  path, not the diagnostic switches. In the first film, on even squares discard the character
  samples returning first_t below zero. An upward flash still crossed both sets of squares at
  frame 24 (+0.964 s). Compare images 23, 24 and 25. This makes light from missed character
  diffuse rays alone unlikely. Isolate lighting returned by actual moving hits next, checking
  the geometry for the secondary rays on the very frame of the flash.
- In the same build, let the glossy hit's shadow rays use the primary ray's mask for the sun
  and lamps, including moving objects where the ray does. The first two samples used the
  normal static-only shadows. At +3.42 s, the second sample's wrist and belt regions were
  229 and 254 nits at p99. With moving blockers (+3.91) they were 138 and 128. Keeping
  those blockers and suppressing the first-hit bounce (+4.40) gave 60 and 44. With
  normal shadows and the sky share alone suppressed (+4.88) they were 170 and 196.
  On restoration (+5.38) the camera was already moving past the belt. The metal still
  looks luminous with moving blockers alone. The no-bounce test loses floor detail. No
  brightness adjustment warranted from these different poses. Test a visibility-aware
  bounce at the hit on complementary squares before changing the shipped path. The
  installed build remains 74c8a71.

## Glossy light inside moving geometry (session 121)

Keep moving occluders between a reflected hit and the sun, local lights and indirect light.
Compare both assignments of a checkerboard in cut 20, plus continuous footage against session 120.
Require a reduction of the broad bright areas on both bracelet and belt, with detail and narrow
highlights left on metal and no black patches on the floor. Preserve the face correction and
check open-air and room reference captures for a wider loss of specular energy. Check the pulses
separately on consecutive frames. Reject attempts that dim all reflections or discard open sky.

Replays in `../captures/2026-12-13-moving-reflections/`, using the same Chapter 12 save and
`../tools/cabin_motion.py` as above. The `glossy` arm runs two ordinary samples, puts the
old lighting on even then odd squares (pt_debug bits 21 and 22), then everywhere, then
restores normal light. Each sample has four frames. Use only the interiors of the 128-pixel
squares at 4K for the split measurements to limit mixing through Ray Reconstruction.

- `hit-split` let moving objects block direct light and traced one cosine ray up to 8 m
  from a glossy ray's moving hit. A moving surface blocking the static probe field gives
  back the light it reflects, estimated by its diffuse albedo times the field there. A
  closer static surface is already in the field. This removed the wide highlights but
  also left black patches in the worn paint. The `materials` flight temporarily showed
  roughness and metal content and tested easing into the rough path's probe estimate.
  That path reuses diffuse samples on one side of the glossy queue's roughness cutoff.
- `blend` kept the check for metals and tapered its probability for dielectrics over the
  last 0.20 of roughness before each quality level's cutoff. One probe lookup either way.
  The floor [2352,2587) by [1800,2150) at the repeat step went from 0.41 nits at p5 in
  `hit-split` to 2.13 (`terms` from session 120 measured 2.45). The chipped areas again
  have detail. Wrist p99 on old vs new squares was 174 vs 49 nits and 195 vs 52 with
  assignments swapped. The belt measured 181 vs 39 and 218 vs 93. These are moving
  regions at +3.88 and +4.36 s, with different pixels in each set. Reject this variant.
  At full resolution its ordinary replay (`confirm`) showed a ragged dark fringe and
  little engraving. Count pixels below 1 nit beside the wrist at [2572,2728) by
  [1920,2092), +3.28 to +3.73 s. The median was 1,738 against 104 in the game's
  lighting and zero in the previous build. The rest of the aisle had looked fine.
- The earlier view of Barret omits character diffuse samples that hit moving geometry
  on even squares (bit 23). At the pulse in `blend` frame 41 (+1.458 s), inside squares
  excluding a 16-pixel margin, 52 sites rose on even squares vs 2,688 on odd. With a
  fixed 5% of sky in place of those samples (`materials` frame 41), 114 vs 2,646.
  Omitting these hits also darkens the cabin sharply. Inspect moving-hit radiance and
  geometry at the pulse before attributing it to a specific surface or light.
- `soft` blends the blocked and open estimates according to roughness, retaining
  moving shadows on all moving hits. Metals use the high quality transition on every
  preset. In the pullback (+3.28 to +4.17 s), the wrist region's median count over
  100 nits fell from 10,964 to 344 (game 366), the belt's from 2,750 to 0 (game 0).
  Their p99s were 82 and 50 nits, down from 225 and 251. Zero sub-nit pixels at the
  edge in the median frame. The engraving shows at +3.43 s and softens as the camera
  moves. At +3.538 s the same lower band and buckle patches as session 120 were still
  brighter than the game, 17.44 and 58.48 nits. The short flashes persist on Barret
  at +1.478 and +1.541 s (frames 39 and 41). No change to the normal diffuse path.
- `soft-split` gave mixed results by square. At +4.08 s even static, the belt p99
  was 11 on static squares and 195 on the others. At +4.57 s odd static it was 254
  and 81. The buckle passes between squares and carries light over the boundaries.
  Don't take p99s of different parts of a moving object as a paired measurement.
  Inspect the same part in the uninterrupted films too. At +4.12 s and +4.62 s,
  looking along the buckle's bottom edge at Y 2062–2084, p90 in 10-pixel-wide
  strips on the metal is about 60–70 nits in `soft` and 270–310 in session 120's
  `pt`. Mixed squares in the same positions can show intermediate values.
- Offline 4K Ray Reconstruction, `out/s121-control` (pt_debug 6291456) and
  `out/s121-soft` (default), both with the same hybrid comparison. Median character
  metal relative to the game, old to new, was 0.686 to 0.681 in The Hold, 0.699 to
  0.686 with motion, 0.242 to 0.242 on deck, 0.885 to 0.883 in Kalm and 1.579 to
  1.578 in the market. No pixels over the 5x firefly threshold in either run.
  Glossy tile pulsing at p90 moved by at most 0.02 percentage points. These check
  for new regressions only. The existing gaps against the game remain.

## Cabin skin and transient light (session 122)

Separate the tint on skin in cut 20 from the transient light on Barret. Compare forehead,
cheek and upper arm against the game at three poses outside the flashes. Check Tifa and
the wall separately. For a correction require a smaller error in skin colour and light,
preserved shadow detail and no global white balance change. For a flash fix require a
reduction on repeated flights, with no broad darkening. Check other scenes before keeping it.

Same Chapter 12 flight as above. `../tools/cabin_motion.py` measures each pose from the
three closest frames in a 4K HDR10 crop. Use linear BT.709 blue/red for the direction
of the cast and PQ-decoded luminance separately. `../captures/2026-12-13-cabin-skin/`
holds the diagnostic flights. Controls are session 120's `game2` and 121's `soft`.

- At +1.15 s the game gave 0.60 and 4.25 nits on Barret's forehead. Session 121 gave
  1.42 and 2.71. The same shift on cheek and arm at +0.56, +1.15 and +1.80 s, but the
  wall behind him went the other way. On Tifa's upper arm at +1.80 s, 0.78 and 27.41
  nits in the game vs 1.02 and 6.43. The sky estimate held steady at 3672/5791/11624.
- `bake` substituted the game's indirect light on characters and props, keeping our
  direct light and reflections. The forehead went bluer still (2.06 at +1.14 s).
  `stage` kept our indirect light but let the local spots shine through every blocker.
  The highlights returned and the forehead went to 0.87, but also to 7.90 nits.
  The game's three spots at the cut have no shadow attenuation (0x83100). One is
  11 m away below the cabin. A fourth arrives with attenuation (0xb3100).
  The flag alone cannot distinguish fill from fixtures. The unshadowed spots at
  the cut have source radii 40–60 cm. The largest in the four offline captures
  is 25 cm. This is an empirical distinction, not a cinematic marker. For broad
  unshadowed spots only, direct light now checks static geometry for visibility.
  Moving objects can no longer shadow one another under these lights. Keep the
  original shadow test on the sun, point lights, small or shadowed spots and the
  indirect paths. Check new cutscenes for spill. The user's clearance setting only
  changes the shadow ray's endpoint.
- `components2` showed four versions of a moving hit in 64-pixel squares. In the
  normal squares at +1.471 s 1,786 sites rose. With fixed albedo (0.055), 24.
  With fixed irradiance (5500), 1,708. Replacing only the default grey (0.35)
  with 0.055, five. At +1.537 s the counts were 1,386 / 0 / 1,100 / 60. These
  diagnostic counts exclude square edges and use a 40% rise, 0.4 nit minimum
  and 8-pixel search. The first run (`components`) missed the large flash.
  The diagnostic shaders were removed.
- New sections can wait a frame or longer for the first average from the G-buffer.
  During that wait, estimate reflectance from the other measured moving hits at
  the same pixel. Keep the unknown hit's incident light, and leave emission alone.
  In `fill` and `fill2` the standard one-frame pulse count on the torso peaked at
  1,509 and 2,188 sites, down from 7,468 (`soft`) and 7,367 (session 120's `pt`).
  A smaller flash remains on the lower jacket in `fill2`, frame 34.
  `flight-check` passed cuts 14, 20, 24 and 27. Face 4.82 nits in the first
  pose of cut 24 (game 3.31), cliff p10 between 19.29 and 19.35 across the reach
  switches. This cliff check measures stability across switches only.
- In the final pair (`local`, `local2`) the source test uses the original radius
  above 25 cm independently of clearance. If a pixel found no measured moving
  surface, use the wave's mean over measured hits only when all active lanes lie in
  one 16×16 screen tile. Compaction can put distant pixels in a wave. If neither
  estimate is available, keep the neutral grey. In the +0.75 to +1.90 s window
  the torso peaks were 1,654 (frame 42, +1.492) and 400 (frame 29, +1.216).
  The game gave 12. Check frequency as well as peak. The torso box had over
  100 sites on 2 of 38 frames in `soft`, 1/39 and 1/36 in the `fill` pair,
  4/38 and 6/39 in the `local` pair. Totals in the last pair were 4,676 and
  1,610 against 14,948 in `soft`. The lining flashes on frames 42, 46 and
  52 of `local`. It can extend past the box at the start of the pullback
  (`local2`, frame 18). These runs show a reduction against `soft` but do
  not establish an advantage over `fill`. Check the first-hit section IDs
  and availability of measured reflectance on those frames next.
- In nine samples on Barret (three patches at three poses) mean absolute error
  against the game fell from 0.65 to 0.19 and 0.18 in blue/red and from 1.90 to
  1.04 and 1.17 nits. At +1.15 s the forehead gave 0.91 and 0.89 at 4.58 and
  4.85 nits, the cheek 0.97 both times at 4.55 and 4.88 (game 0.77 and 4.72).
  His face is still cooler than the game's and the early forehead highlight is
  brighter (6.64–6.72 vs 4.28 nits). Tifa's arm at +1.80 gave 0.75 both times
  at 25.33 and 24.98 nits.
- The wrist region regained highlights. Its median count above 100 nits rose from
  344 to 1,991 and 1,748 (game 366, before session 121 10,964). The 99th percentile
  reached 102.5 and 101.2 nits. Both medians stayed zero for the belt over 100 nits
  and the patch beside the wrist below 1 nit. These are moving regions including
  cloth and skin. Check the bracelet separately before changing the light again.
  In the same patches as session 120, at +3.519 and +3.561 s, the lower band
  measured 22.87 and 18.02 nits, the buckle 53.43 and 59.47, the dress 45.78
  and 45.63. The cloth is close to the game's 47.55. Both metals are still much
  brighter than the game's 4.81 and 3.79. The engraving shows in both frames.
- 4K Ray Reconstruction in `out/s122` vs `out/s121-soft`, same hybrid frames.
  The character metal medians relative to the game stayed at 0.681, 0.686,
  0.242, 0.883 and 1.578 to three places. No pixels above the 5× firefly
  threshold. Glossy tile pulsing at p90 moved up to 0.05 percentage points,
  skin jitter at p90 up to 0.26 points. The replay uses the game's direct light.
  It checks the indirect change. The cabin flights exercise the fill light rule.

## Screening the cabin lining in one flight (session 123)

Use `../tools/cabin_trial.py` with `../tools/cabin_trial.json` (see `../tools/README.md`).
The question is whether a fallback for the last unresolved hits can remove the flash
without changing measured materials. Require a flash in the control, swap the assignments,
then verify a candidate on full frames for both brightness and flicker. This is a screen
only. The tool reproduces all eight full-crop counts above for `components2` frames 36
and 38. Its tighter torso counts exclude a different number of sites per assignment.

In `../captures/2026-12-13-cabin-trials/run1`, +1.501 s, the current estimate had
515 of 4,452 torso sites rise. None rose on the other three sets in that frame. The
first candidate keeps the learned estimate when available, using 0.055 only in place
of the remaining 0.35. The others substitute 0.055 or zero on all unmeasured hits.
`run2` exchanges the first candidate and control (rotation 1). Inspect both recordings
before any change to the renderer. A fixed value may be too dark elsewhere.

## Cabin skin across shots (session 124)

The user saw a much stronger blue cast earlier than the cut 20 still. Treat that
still as evidence for one pose. Before judging any more cabin lighting changes,
compare all angles and require the early face and upper arm to come closer to
the game's colour and brightness without losing the tattoo or the later face.

`../tools/cabin_sweep.py` recorded the opening twice (`pt` at 0f124f5, `game`
with the add-on's lighting and geometry capture off). See
`../captures/2026-12-13-cabin-sweep/` and `barret.mp4` there, the labelled
six-shot SDR excerpt. Use the HDR measurements for comparisons. Anchor on the
camera cuts leading to 14. The tool samples 12 angles in two 1920×1080
recordings of the 4K picture. Poses can differ by a few frames. Treat small
background faces and moving edges as leads only.

- In cut 16, as Barret turns towards Cid (+1.97 s vs +1.98), his forehead
  measured 1.27 blue/red and 5.25 nits vs 0.86 and 3.01 in the game. At +2.24
  vs +2.28 the cheek gave 1.06 vs 0.67. The upper arm stayed in view through
  all 18 sampled frames (25 on game lighting). Its median ratio was 1.17 vs
  1.07, the tattoo region's median p90/p10 contrast 1.81 vs 3.91. The dark
  tenth rose from 1.64 to 5.55 nits, the bright tenth from 6.48 to 10.01.
- Cut 19 at the fist bump, cheek 0.93 vs 0.70, wall 1.35 vs 1.99. A uniform
  shift would move these errors in opposite directions. Cut 20 at +1.11 s
  forehead 0.88 vs 0.62. In the later close-up (24) the forehead gave
  0.78, 0.73 and 0.69 vs 0.57, 0.61 and 0.54. The discrepancy varies by view.
- Next isolate the lighting terms in cut 16. First test the glossy contribution
  over dark ink against the diffuse contribution, preserving nearby skin and
  comparing each with the original lighting. The measurements do not isolate
  the source of the excess yet.

## Skin reflections inside moving sets (session 125)

Reduce the excess blue and brightness early in the flight. Require improvement on
the moving face and upper arm, better separation of the dark ink, and check the
later close-up and outdoor shots for regressions. Use the 12 angles from session
124 and review motion. The change must leave the surrounding light alone.

In cut 16 the traced surface matched the game's depth to 1% at all 756 samples
over the tattoo in both depth checks 89 and 90 (session 124, PT). The cause of
the washout here was light. In `../captures/2026-12-13-skin-contrast/`, four
frames per setting, 4K output recorded at half dimensions, HDR10 decoded to
linear light. These temporary character shader tests switch during the turn,
so compare the arm that stays in place. Each flight includes a return to the
starting shader settings.

- `terms`. The dark tenth of the tattoo patch was 5.56 nits, 0.24 without
  reused rough reflections, 5.28 without direct highlights, 4.47 without
  direct light and 5.54 restored. Cutting all reflections crushed the arm.
- `paths`. Dropping moving hits gave 0.16 nits. Dropping open directions gave
  5.48. The character rays reach the cabin wall, but the static probes there
  give it outdoor light. Checking for a second moving surface, as for glossy
  reflections, cut the tattoo median from 7.12 to 0.67 nits (game 3.64).
  The same effect showed on alternating squares in a single picture.
- `lamps`. Adding the local lights at the wall, even using static shadows
  only, gave 0.68 nits. Including sun gave 0.69. Keeping the diffuse light
  and checking just the reflection at full strength gave 1.00.
- `weight`. Compare two partial corrections to the reflection alone. At 60%
  the median was 3.05 nits, upper arm blue/red 1.05. At 75% they were 2.19
  and 1.00. Sampling the GGX lobe and diffuse together gave 7.78 with the
  original lighting, 3.27 with the 60% correction but weaker tattoo contrast
  (1.73 vs 1.93). Use this flight only through cut 19. The next sequence
  did not complete. Confirm with the continuous recording below.

`PathIndirectChar` keeps the diffuse estimate and changes the reflected
share on preintegrated skin and subsurface profiles. A moving first hit
takes one more cosine ray, reusing `MovingBounce`. If another moving
surface blocks the static field, mix in its reflected light at 60%.
This is an empirical compromise for missing light on the last bounce.
Apply the same estimated material to the correction for unmeasured hits.
The check uses its own random sequence. Open rays, emission, direct light,
eyes and the separate glossy pass keep their previous treatment.

`confirm` vs session 124's `pt` and `game`, using `../tools/cabin_sweep.py`
with `--previous` and `--video`. The three views in `updated.mp4` in session
124's folder share one mapping to SDR. For the early cut 20 measurement
move all three samples to +0.55 s. The new sweep jumped from +0.303 to
+0.575 s. The three frames now fall at +0.53, +0.58 and +0.58, and the same
boxes still cover the face. Keep the 110 ms tolerance. 5,744 of 5,764 scene
judgements fit, zero late records, oversized entries or unchecked decodes.

- Across 38 cabin skin patch and time pairs (cuts 14–26, excluding the
  wall), mean absolute error vs the game went from 0.169 to 0.108 blue/red
  and 2.46 to 1.00 nits. Small patches, poses and lighting vary between
  flights. This weights the patches equally, including several on one arm.
- Cut 16 forehead near +2 s, 1.27 to 1.15 (game 0.86), 5.25 to 2.41 nits
  (game 3.01). Cheek near +2.25 s, 1.06 to 0.90 (game 0.67). Upper arm over
  the turn, 1.17 to 1.06 (game 1.07), 18/16/25 frames. Tattoo p10, median,
  p90 in nits went from 5.55/6.95/10.01 to 2.18/3.02/4.30 vs 1.64/3.64/6.48.
  Median frame contrast 1.81 to 1.99 vs 3.91. The bright part now falls
  short. Test the diffuse light over the ink and adjacent skin next.
- Cut 19 near +4.3 s, cheek 0.93 to 0.78 vs 0.70. The neck's colour error
  grew. Cut 20 near +1.15 s, forehead 0.88 to 0.70 vs 0.62, 6.03 to 4.24
  nits vs 4.29. Cut 24 near +2.5 s, forehead 0.73 to 0.62 vs 0.61, but
  5.71 to 4.09 nits vs 5.43. Check fill before increasing occlusion again.
  The blue cast persists on the small face in cut 10 and temple in 14.
  Cuts 6 and 7 outdoors over ±0.25 s around each sample, median arm blue/red
  0.58 to 0.59 and 0.85 to 0.83. Both remain brighter than the game.
- Offline 4K RR in `out/s125` against `out/s122`, same hybrid control.
  Skin medians moved under 0.5%, p90 jitter from 3.12% to 2.97–2.98%
  in the bar and 0.83% to 0.84% in 7739. Character metal medians
  moved at most 0.001. No pixels above the 5× firefly threshold.

**Flashes.** The sweep samples every fifth present. Also recorded 104
consecutive 1920×1248 crops of the 4K image at (1344,48) in each of cuts
16, 20 and 24 (`motion`). Use only the first 70 frames for cut 16, before
the next camera change. The upper arm measured 1.07 blue/red and tattoo
contrast 1.99. Five-frame medians on the early forehead and cheek were
1.15 and 0.91, the later forehead 0.59 at 4.05 nits (24 near +2.5 s).

- Cut 16, +0.864 and +0.903 s, frames 15 and 18. Much of the cabin flashed
  in the full-rate flight. Tattoo median 325 and 323 nits between frames
  near 3 nits. The next log reports two losses of scene fit (4/2,250
  and 5/2,251 points within 1%) and frame 6503 has no environment name
  in any of the 36 rows. The reports lag the pictures. Inspect the moving
  geometry and the one-frame unshadowed fallback in `DirectLightPT` when
  the current fit fails after the game's light draws have been skipped.
  Correlation only. Check the actual frame before changing the fallback.
- Both PT sweeps show Cid's cabin flash in cut 18, the game control stays
  steady. `cabin_sweep.py` now checks for wide brightness pulses in all
  cabin shots, even between the video excerpts. On the earlier build it
  flagged +1.829 and +1.938 s, on this one +1.834 and +2.045 s. The same
  test on the full-rate crops flagged both cut 16 flashes, none in 20
  or 24. It needs samples on both sides and can miss a flash at a cut.
  Cut 20 still has the smaller torso flicker (1,804 sites at +1.587 s
  with `cabin_motion.py`'s test on its usual crop). Keep the material
  trial estimates consistent on both reflected and diffuse light.

## Kalm after removing RenoDX and upscaled textures (session 126)

Use `../captures/2026-12-13-nexus-base/`. Both Chapter 2 starts used 20692d4,
the installed combined INI with temporary diagnostic settings, and the same
display settings as before. Only the combined add-on registered with ReShade.
The first run (`kalm`) recorded desktop pictures and missed the in-game capture.
The second (`kalm2`) recorded four HDR10 PQ frames, DXGI format 24, at half
4K, with Ray Reconstruction preset F requested. The game still outputs HDR.
Refresh the controls before comparing lighting. This was a development install.

At both starts scene fit fell to 2 of 2,304 points during the transition.
The logs report recovery 1.55 and 1.17 seconds later. The first run recorded
267/275 fit judgements in its reporting windows and the second 305/305.
Both had zero late records, oversized entries and unchecked decodes. Test the
transition against the Chapter 12 failures at the point where the lighting
decision is made. These logs alone do not establish a shared cause.

## Kalm without SCSKiller (session 127)

The per-game recorder for Rebirth is off. Its D3D12 proxy and eight other
files stayed out of Win64 across a launch and exit. Existing shader caches
remain. Use `../captures/2026-12-13-nexus-base/kalm-no-scs/` for the log.
On 20692d4 the same Chapter 2 start lost scene fit again (2 of 2,304 points
at 18:11:35.821, recovered at 18:11:37.118). The 12 reporting windows after
loading had 497/497 fit, no late records, oversized entries or unchecked
decodes. The transition is reproducible without the recorder. Its timing
relative to visible frames still needs checking. No frame-time comparison
was made in this run.

## Which geometry the lighting actually traced (session 128, 2026-12-13)

Two mid-shot failures shared the dynamic geometry path. Reproduce with the
Chapter 12 start, game HDR, PT and RR on, no RenoDX, texture pack or SCSKiller.
Evidence in `../captures/2026-12-13-scene-fit/`. The numbers below use the
swap chain's HDR10 PQ frames at one pixel in five on each axis, every
present, and the 75th percentile in nits over a regular grid across each
frame. Keep a cut out of its neighbours' brightness comparisons.

A temporary build joined a CPU record of each submitted scene to the GPU fit
by scene serial. It stamped the serial and present against the frame writer's
local clock. The readback was seven presents behind. In f1 the clock alignment
was within 1 ms across the film. A row naming no environment instance only
says the row did not name a nearer blocker. It cannot diagnose a missing set.

* f1 frames 93–95 in cut 14: 237 staged draws and 1,872,255 triangles selected
  in each. The scene had 65, then zero, then zero dynamic instances. On 94
  only 30 of 2,274 depths matched, 2,244 too far. The sun and four local
  draws were under the last verdict's predicate. The GPU fit changed from
  pass to fail and DirectLightPT's unshadowed fallback ran. The brightness went
  from 11.7 to 287.2 nits, then to 6.9 with game lighting. The next loss
  on 99 reached 297.8. No build budget wait on either.
* A whole batch could fail its allocation of contiguous BLAS scratch.
  Finished refits held this short-lived memory for at least 32 presents.
  Force pressure with ScratchMB=64 for a replay only. low0 lost 203 batches
  to scratch allocation. low1 changed the scratch lifetime alone and lost
  none. In the recorded interval the fit failed 115 times against one.
  Scratch now follows the build slot to its queue fence, or back to the pool
  on list cancellation, like the environment's. The geometry still follows
  its own lifetime. The offline refit test found 4,022,016 bytes still held
  after GPU idle before the fix, zero after.
* A character was grouped only within whichever command list supplied its
  first section. Sections on other lists got individual instances. The
  worker lists can close in different orders for identical geometry. This
  changed character identities, caused unnecessary builds and could remove
  sections when the build budget ran out. In f3 cut 14 at +2.633 s, five
  sections waited, only 1,074 of 2,262 depths matched and brightness hit
  270.9 nits. In cut 18, even with good fit, brightness could triple as
  geometry regrouped. Raising both build limits for f2 still left eight
  flagged frames there. That experiment was reverted.
* Group by primitive across lists already submitted to the same queue.
  Keep pending and different-queue sources separate so the scene can still
  exclude their blocks. In the manager test, splitting identical draws over
  eight and seventeen lists added four and 21 instances and delayed builds
  before the change. Afterwards all partitions matched the single list.
  group1 and group2 at normal settings had zero fit losses and zero broad
  pulses in cuts 14–18 (545 and 546 consecutive frames). No change to the
  fit thresholds, build limits, lighting, materials or exposure.

On the clean build, without the temporary trace, the 2,730-frame recording
in `clean` passed the same pulse check across the complete shots 7–20.
The 549 frames in cuts 14–18 start at 1,665. The only loss of fit after
loading (3,787/3,788 fit) was at the start of cut 7. There were 986 draws
in the corresponding diagnostic replay. On the clean run 326 sections
waited for builds and no draws lacked memory. The loss at frame 162 was
hidden by a fade. All sampled RGB values were zero through 167 and the
fit had already recovered before the picture returned. The first world
frame in Kalm (`k1`) still had the 30 environment instances seen at the
title. It matched 2/2,304 depths. The mismatch was during the loading
screen. Only the spinner was visible. All 299 post-load checks passed.

The log now includes instance counts and the light batch's budget and
capacity losses on the scene that failed. For new flights use
`../tools/cabin_sweep.py FOLDER --replay flashes`. Inspect the start of
each shot as well. The detector needs frames on both sides, and a small
patch may still flicker without affecting the upper quartile. A genuine
loss during visible play can still take the unshadowed transition path.
Keep the decode fault, offscreen misses, torso flicker and colour tests open.

### Chapter 12 UV dispatch (session 128)

The release decision from sessions 128–131 was superseded after the
session 138 stress test. See "Chapter 12 game-lighting stress test" below.

The final PT replay of installed 469f15a hung the GPU on the way out of
the cabin, after the first three successful films. See
`../captures/2026-12-13-scene-fit/final/gpu_crash_20261213_191221.txt`.
This run is a failure. Its partial raw file has no timing sidecar. No
further loss of fit was logged after the short fade at cut 7. The renderer
has the same environment decode as before this session. The fault is now
known to occur in PT as well as with the game's lighting selected.

One list in progress. First unfinished dispatch #41, base UV slot 542,
request #28 of 32, group `356869a438b3cbf8`, 15,631 entries, grid 15631×1.
Present 7092 was the last trail row for that list. Positions and indices
had finished. No page fault address was reported. The compiled base UV
pass branches around each texture coordinate load on an out-of-range
index. That checks the declared view size. It does not establish that the
streaming data still matches the earlier cut.

At 7093 the CPU saw a change in the same cut's resident mip hash from
8b7cb45caf108b7d to 8544f7f1ab4fab11 (cut age 5, cull age 0). This is a
delayed readback. It does not put the change after the actual UV fetch.
The successful clean run rejected a 15,967-entry cut at age 6 as it
changed to that same second hash. A refresh alone is not proof of a fault.
`stopped_decodes` now matches the group, entry count and cut lifetime to the
refresh. The previous F2 failure on 15,631 entries predates this change.

Offline, survey_test now overwrites just group 1's UVs after the recorded
Size result, with the GPU idle. Same descriptors, lengths, positions and
control point fingerprint. The split decoder accepted the changed data
for all 62 triangles (each vertex returned the marker UV). With a stale
63-triangle range for that same meshlet it wrote zeros to all its UVs.
The other group, positions and skipped replay matched the reference
byte for byte. GPU validation passed. A same-size UV change alone can
therefore go unnoticed. This does not recreate live residency changes or
establish the cause of the hang. Zero output does not prove no loads ran.

### Immediate residency change after Size (session 128)

On 245cd8d the extra `--immediate-residency` option exposed this failure.
The original log is in the scene-fit folder as immediate-residency.txt.
Session 129 includes the immediate and delayed returns in the default test.
Run `bash tools/run_tests.sh --only manager,survey --gbv` in RayTracing.

Change Kalm group 0's resident mesh detail from B to D after Size and
let the base pass return immediately. The earlier test let 15 frames pass
first. Only this interval differs. With the delay, all 278 meshes and UVs
match D. Without it, the first replacement has B's old culling table.
26 meshes have the wrong selection, geometry and UVs. The manager also
decodes twice. Reproduced twice with zero GPU validation errors.

This demonstrates a window for wrong geometry even with the CPU refresh
in Advance. The earlier delayed test must stay. Neither this test nor
the UV replacement above reproduces a GPU hang.

### Rejecting an obsolete selection on the GPU (session 129)

The CPU check in Advance still handles changes it has already seen.
When a decode can run, survey the culling passes even between periodic
surveys. UpdateWants supplies watches for the pending decodes reachable
by RecordKept. Base, shadow with UVs and shadow without UVs have different
waits. Each class needs at most the first 32 decodes in group order.
A culling dispatch only checks groups the game references in that pass.

Describe already hashes the resident mips. When a watched group's hash
differs from the one copied for the cut, write the decode's ticket in a
64 KiB extension of Survey, indexed by the request's work status word.
No CPU wait or extra dispatch. The existing UAV barriers order this
write before Place in a later pass. A matching observation cannot undo
an earlier rejection. A reused word with a new ticket is independent.
An already completed request still takes precedence over a later change.

Place returns status 5 before the prefix sum. All decode steps see that
verdict and skip the request. Finish leaves the completion word alone.
ProcessSurvey retains the active geometry, discards the pending generation
and requests a fresh copy. The report counts this separately from stale
triangles caught inside decode.

* In manager, after waits of 196 frames before Size, 15 frames after Size
  and no wait after Size, all three go from A directly to D. Each matches
  the reference on 278 meshes, 88,635 triangles and UVs. One completed
  decode each. Only the immediate case needs a GPU rejection. Storage
  and status words return to baseline.
* In survey, the last of 96 watches rejects the last of 32 requests.
  Both the combined and split dispatches leave positions and UVs untouched,
  including on replay. Unchanged groups and a reused slot with a new
  ticket still work.

This catches a change observed by culling before decode. It cannot
detect arbitrary edits that leave residency unchanged, or a change for
which no culling pass observed the group. It does not prove the cause of
a device hang. Use `../tools/cabin_sweep.py FOLDER --replay streaming`
to test the flight past the earlier hang. The shorter flash test can
finish before the affected group is decoded.

### Flight after the residency check (session 129)

Installed d5f1a7e, 36/36 offline tests passed with GPU validation. Files
in `../captures/2026-12-13-residency`. The shader change fixes the offline
selection error. It did not resolve the Chapter 12 hang.

* PT reached the river. 18 GPU rejections across the run, including
  group 356869a438b3cbf8. After cut 19 that group completed on present
  7759, request 24 of 32, 19,189 entries, 1,080,562 triangles stored,
  none stale. No late records, unchecked decodes or oversized entries.
  Fit 5,213/5,217 after loading. The two losses of fit began at cuts
  7 and 25, two judgements each. This run did not exercise the exact
  15,631-entry dispatch of the previous PT fault.
* With game lighting (F2), 8 of 17 requested windows finished before
  DXGI_ERROR_DEVICE_HUNG. The saved report is in `f2/ReShade.log`.
  One list in progress, first unfinished operation 41, base UV slot
  669, present 11147, same group, request 29 of 32, 18,578 entries.
  No reported page fault or matching refresh in the saved trail.
  No proof that the mip hash changed for that selection, or that a
  particular load caused the hang. Do not retry the same control.
* Next separate the UV step's index read, actual typed UV fetch and
  output write offline. In particular check the case where an index
  exceeds the position count but still fits a larger UV view. Verify
  the base pass's binding lifetime and the element's actual UV range
  before another live test. Keep the last complete group on rejection.

The 2,400-frame PT recording passed the original check on cuts 14–18
(548 frames). On cut 25, frame 1399 at +3 ms flashed brightly.
The sparse upper quartile was 102.8 nits against 15.3 over the next
quarter second. See `transition.mp4` at 0.75 s. A normal-speed resample
can miss that single frame. The original detector needed samples on
both sides within a shot. The new check compares the first frame to the
same shot only. It flags just this frame over cuts 14–26 (1,526 frames).
Count the extended visual test as failed.

Scene 6465 had 29,052 environment instances and 185 dynamic ones. 81
sections waited for builds at the light draw and zero ran out of room.
Only 1,363 of 2,304 depth samples matched, 941 were farther. All ten
saved capture-on sessions with completed film steps and this shot in
the Dec 13 capture folders showed a fit loss within 0.15–0.28 s of
this cut in the readback log (1,363–1,373 matched). Only this run has
the per-scene wait count. This is separate from the texture coordinate
fault. Test competition for the build budget between newly visible
characters and environment work at a camera cut before changing limits.

### Inactive triangles and the UV stream (session 129)

Compare the position count (the float view's length divided by three)
to the UV count in saved base pass tables. Of 59 distinct sets, 49
have more UV entries than positions. In Kalm's
`survey_reference_f8775_c2875/base`, element 1 (16c541420cc6f42e)
has 780,970 positions and 786,432 UVs. Four unique-vertex entries
(1000680, 1000681, 1005400, 1005401) name vertex 786175. They occur
in seven triangles of meshlets 12330 and 12396. Both records pass
the header range checks. Replaying the LOD walk puts them in mesh
231 at mip 0. The capture has mip 8 for that mesh and does **not**
select those slots. This is evidence about pool contents alone.
The scan and selection check are in the residency capture folder
(`views.py`, `selection.py`).

Before the change a triangle with an index outside the position stream
became inactive but could still fetch from the larger UV view. Even
in-range neighbours of a bad vertex were read. In survey_test give
the second meshlet its real UVs but shrink its position view below
one complete vertex. Both the combined and split paths returned UV
data on inactive triangles. Neither triggered a validation error
because those loads were inside the UV view.

DecodeEntry now discards all three indices before the split path stores
them, or before the combined path checks UVs. The 62 inactive triangles
get zero UVs in both variants. The compiled index pass selects all-ones
for all three on the same predicate. The UV pass branches around the
loads for those indices. Other groups, valid triangles, counters and
replay semantics remain covered. See `uv-before.txt` and `uv-after.txt`.

There is no saved table for the Chapter 12 faulting group. The two
successful PT builds of that group reported zero inactive triangles.
This fix prevents an unnecessary read. It does not establish that
the hang used an invalid vertex. Inspect descriptor lifetime and
distinguish a typed read from an output write before repeating the
Chapter 12 control.

Installed 84f06ed after 36/36 passed with GPU validation. Kalm's
16-window check gave 661/661 fit after loading, no late records,
oversized entries or unchecked decodes. Group 16c541420cc6f42e
completed twice in full batches (16,827 and 146,178 triangles,
zero stale). This verifies normal capture of the group in the town
and the transition to the inn. It does not show that the inactive
slots were selected. The Chapter 12 runs above used d5f1a7e.

### Separating UV reads from publishing the triangles (session 130)

The two earlier flight stops point to one dispatch type. The CPU's
trail alone cannot tell which base pass actually won the ticket. For
example five lists at present 11147 of the F2 failure offered the same
decode. MakeBindings resolves space 7 on the same heap as the other
streams. RecordKept reuses that heap and those table handles in the
same command list, before a compute dispatch or at its close. The
ranges are volatile. We have no capture of the descriptor contents at
the fault, and no proof of a rebinding or an invalid address.

With GPU reports on, keep the index and position steps. Before any
UV loads, copy the GPU survey into the slot's mapped readback. The
usual final copy replaces it. If the device stops, DecodeCheckpoints
tries to read still-owned slots without waiting on the manager.
`../tools/check_place.py` joins by present, slot, request index and
fingerprint. Status 1 means Place matched, 0 absent, 3 already done,
4 range failure, 5 residency changed. A missing checkpoint proves
nothing. Neither a match nor an unfinished dispatch proves an actual
texture access.

Read the UVs in linear tiles of up to 131,072 triangles. Use a private
range of the work arena (at most 1.5 MiB per pending decode, retired at
readback). The gather reads the indices, checks the verdict and counts
and touches only the UV stream of the game's arrays. A different
dispatch writes the final UVs from our tile. No new traversal of the
meshlets. Both paths flag a gap in the accounted triangle count as
stale. Only the split path can skip all UV loads for an entire stale
group after position validation. The normal one-pass shader still
has separate per-triangle checks. Do not infer its stability from a
flight recorded with GPU reports on.

The mixed Kalm batch in survey_test covers a tile plus a short tail,
an empty run with space assigned, a completed ticket and a rejected
one, missing positions, stale meshlets, and replay. Check the
pre-UV verdict against the counters at Finish. The compiled publish
shader has no game SRV arrays. The parser tests keep the old crash
formats and skip barriers, the checkpoint and Finish.

### Which build gets the first slot at a cut (session 130)

Both environment prefabs at list close and individual props in
RecordDraws could consume the first build before a new character.
Only that first build may exceed the triangle cap. Reproduced in
manager_test by changing the largest Kalm caster's section keys
and those of the casting props at the same time. The caster has
148,844 triangles against the test's 131,072. Before, zero characters
built on the cut and ten sections waited. Now the character builds
on the cut, five sections wait and none wait on the next frame.

Determine identities in draw order and prioritize changed characters
by triangle count before routine rebuilds and single sections. Keep
the instance and submission order. If there was a light batch last
present, wait for this one's batch before recording environment
builds. When queued prefabs got no budget, give them first use next
present. No new budget, lighting adjustment or shot identification.
The offline case proves the scheduling failure can happen. It does
not identify all 81 sections in the earlier flight.

Local evidence in `../captures/2026-12-13-stream-reads`, including
`priority-before.txt`, `priority-after.txt` and `before.txt`.

Installed code 4abef96 after 36/36 with GPU validation. The compiled
capture metadata says 93ba358+ (built from the working tree before
committing). Kalm passed 658/658 judgements after loading, including
four full-batch decodes of 16c541420cc6f42e up to 206,012 triangles.

The first PT flight (`pt`) stopped filming after 1,175 frames because
the disk writer missed its 500 ms deadline. The close timed out and
game.py ended the process. No GPU report. The streaming check now
records 480x270 from 4K every present, 61% less data than 768x432.
It requires actual frames through cut 27 as well as the later log
windows. Keep the old short flight at 768x432. Session tests reject
a truncated long recording even when the log kept going.

The completed PT flight (`flight`) reached the river with 2,400 frames.
Group 356869a438b3cbf8 ran after cut 19 at present 8273, request 25
of 32 (zero-based), 19,189 entries, 1,080,562 triangles, zero stale.
1,865/1,865 fit judgements from cut 19 onward. Across the replay's
measurement window 5,180/5,181 fit. The miss was early, at the
transition with 12,952 environment instances. 460 sections waited
(646 in the cancelled run, 380 in session 129), fit back 31 ms
later. The scheduler still cannot place every new object at once.

All 1,530 consecutive frames of cuts 14–26 passed the broad flash
test. At cut 25, compare the first frame's spatial 75th percentile
in nits with the median of that statistic over the next quarter
second. Before (session 129, 768x432) 102.8 against 15.3. Now
(480x270) 12.9 against 14.6. Different grids, same full field of
view. No fit loss there. The video (`flight.mp4`, 38.5 s, frame 1406
of the raw capture) agrees. Still visible in other shots are dark,
cool skin, noisy hair, bright jewellery and white bands on the water.

The game-lighting control (F2, capture stays on) still hung at
21:05:04. The NVIDIA driver reported a graphics MMU fault. DRED
reported no fault address and one list underway. The checkpoint
copy is operation 41, the first unfinished dispatch 44, UV gather
tile 1 of 8. The separate publish dispatch at 46 had not run.

The game recorded list 0x2a8b7b63470 at presents 9740 and 9741
with different heaps. Choosing the latest CPU row would attribute
the job to slot 368. Only the earlier row has a matching GPU survey.
At 9740 slots 356 and 358 reported absent. Slot 360 on that list
reported a match at element 0, request #31 of 32, 16,600 entries,
939,792 stored, zero inactive and zero stale. No checkpoint for
9741. The slot, present, request index and fingerprint all matter.
The parser prefers a unique checkpoint and reports ambiguity if two
recordings have one. Run `stopped_decodes` on `f2/ReShade.log`.

The same fingerprint, element, entry count and stored triangle
count completed in `pt` at present 6700 and in the earlier
`../captures/2026-12-13-moving-reflections/soft-split` at present
6686 (even request #31 of 32 there). Equal counts do not prove
equal bytes. This isolates the failure to the gather, including its
own index reads and tile stores. Neither a specific load nor an
invalid game view is proven. No unchanged flight retries.

Next, establish the actual view and backing resource for positions
and UVs at dispatch and at replay, and compare with the first tile's
vertex range before any typed UV load. The existing descriptor mirror
in NPC Motion tracks buffer SRV handles for the combined add-on. A
handle alone does not establish a resource's lifetime. Use an offline
replay with the typed read disabled to validate the comparison before
risking another device loss. Keep this a release blocker.

### Which buffers supply the UV gather (session 131)

The next flight had to trace the suspect group without accessing its
UVs. With `--inspect-views --full-decode 356869a438b3cbf8` in
`../tools/check_place.py`, the combined add-on records the base and
shadow mesh tables at the game draw and at replay. Buffer generations
distinguish reused handles. `live 1/1` means that the original resource
generation still existed at submission and readback. This cannot see
a sparse mapping change or an overwrite of the contents.

Instead of the typed UV gather, read our triangle indices, write
zeros to the same scratch tile and publish as usual. Do not judge
appearance or performance with this enabled. The compiled base and
shadow inspection shaders have no game SRV dependency. Check the
first 131,072 triangles' half-open vertex range and order-sensitive
32-bit index hash, plus the exclusive end over all tiles. Hash equality
is evidence for similar index work, not identity of the source bytes.

In `../captures/2026-12-13-uv-views`, the initial build d408a95 failed
the range check in `kalm` and `f2` despite reaching the end of both
runs. Both failures were in the measurement.

- Kalm finished the full batches before the harness started watching.
  Include loading for inspection. For the F2 control only accept records
  after the confirmed switch. Require a range for each completed full
  base batch of the named group and check every nonempty, non-stale
  base observation. Shadow draws with no UV binding are separate.
- The D3D12 view callback reported element counts where the header
  describes bytes. For 92 Kalm and 335 flight base records, the raw
  R32_FLOAT size equalled the GPU float count. Multiplying by four gave
  the buffer's byte capacity for both R32_FLOAT and R16G16_FLOAT,
  offsets zero. The first report divided by four again. Calibrate
  from the GPU position count. Reject unknown offsets in count mode.
  Tests cover byte and element reports and a mismatched GPU count.

The first F2 trace completed through cut 27. All 16 observations of
356869a438b3cbf8 used the same views and buffer generations, including
five full batches. Positions started at GPU address 0x133f930000,
49,086,464 bytes (4,090,538 complete vertices). The UV buffer followed
at 0x1342800000, 32,702,464 bytes (8,175,616 half pairs). Both were
sparse. No range overrun or lifetime mismatch. Request #31 of 32
at present 9838 stored 618,512 triangles, not the prior 939,792.
See `metrics.py` and `addresses.py` in the capture folder.

### How much of a UV buffer the two draws touch (session 131)

Offline, `pages.py` in the same folder takes `survey_reference*/base`
from `RayTracing/captures`. Join to culling, LOD and meshlet records
by fingerprint. Walk the recorded streamed mip as in capture_cut.hlsl.
Compare the triangle vertex indices against those from the recorded
base batch (offset and count from Globals +400 and the two count
tables, meshlet in the low 24 bits). The Kalm shader at event 11450
indexes TexcoordsSRVs with the same vertex number it multiplies by
three for a position. Extra capacity alone does not imply a stride.

Across 36 comparable pairs (28 groups), 32 cuts referenced additional
64 KiB UV ranges beyond that single batch. Counting a range once per
pair, the game list touched 336 ranges and the cut 1,098, including
762 extra. Kalm 16c541420cc6f42e at c2875 touched 11 and 45 respectively.
Every range used by a cut had some nonzero data in the capture. This
does not measure the union of all draws, physical residency at replay,
or the failing flight. The compared pairs do not include 356869a438b3cbf8.

### Flight with corrected view sizes (session 131)

Installed 115d0a0 after a second 36/36 under GPU validation. The
manager and sun differences from the saved baseline were identical
to the first run. Only albedo, probes_rr, pt_glow, pt_lamps and
pt_reference varied between runs. Session INI and saves restored.
The following three inspections used zero environment UVs.

- `kalm-unit` passed 415/415 fit after loading, 73/73 base observations.
  The 16,827 and 146,178 triangle requests matched the first run's
  ranges and hashes. The 780,970 position and 786,432 UV counts match
  the saved reference.
- `f2-unit` reached cut 27. 299/299 after F2, 308/308 including startup.
  Four full batches of the target. All 11 workloads with matching
  element, entry and stored counts across both F2 runs matched on the
  first tile's range and hash and the entire request's upper bound.
- `pt-unit` reached cut 27. 171/171 base observations, two full batches
  of the target. 5,813/5,814 scene fits after loading. One miss in
  the 21:56:31 window. The five workloads shared with `f2-unit` matched
  on the same measures. Use `compare.py f2 f2-unit pt-unit`.

At present 6685 in `pt-unit`, element 0 of 356869a438b3cbf8 completed
16,600 entries, 939,792 stored and zero stale. First tile [0,591132),
hash 1135790466, whole request end 3,895,811, position limit 4,090,538
and UV limit 8,175,616. Same resource generations 5258 and 5259 at
draw, replay, submission and readback. This was #30 of 31 under PT,
versus #31 of 32 with F2 when the GPU stopped. That earlier run has no
hash. Equal counts cannot establish identical data. Even the smaller
689,660 triangle request at 6493 had the same first-tile signature.

`tier.cpp` queried D3D12_FEATURE_D3D12_OPTIONS on the test GPU and
reported tiled resources Tier 4. [Tier 4](https://microsoft.github.io/DirectX-Specs/d3d/D3D12TiledResourceTier4.html)
includes [Tier 2's zero reads for NULL mappings](https://learn.microsoft.com/windows/win32/api/d3d12/ne-d3d12-d3d12_tiled_resources_tier).
A properly NULL-mapped tile alone is a poor explanation for device
loss. This says nothing about a racing remap, heap lifetime or state.

Next isolate the typed gather against a known, fully backed, add-on
owned R16G16_FLOAT buffer at the same capacity, with the same indices
and tile stores. First prove offline that the game UV table cannot be
accessed in that control. Keep the live game UV route blocked for
flight tests until its failure mechanism changes. Normal play still
uses it. This is a diagnostic build and the release blocker remains.

### Reading a private UV buffer (session 132)

The command list that hung at present 9740 in session 130 was replayed at
close. Test that path with `../tools/check_place.py OUT_DIR SAVE --owned-uv
--full-decode 356869a438b3cbf8 --windows 128` and repeat with
`--game-lighting` in a fresh folder. The harness stages InspectMeshViews=2
for the session only. Mode 1 remains the no-read comparison. Neither mode
reads the game's environment UVs. Synthetic or zero UVs distort materials.
These are geometry diagnostics, unsuitable for image or performance tests.

The control allocates 32,702,464 committed bytes, matching the target view's
8,175,616 half pairs. A private heap has 64 identical R16G16_FLOAT views.
Each pair encodes its index in two normal halves. The shader reads with
the original triangle indices and array element, converts back to halves
and counts exact matches. Require three matches per stored triangle on
each non-stale base control and a full 32-request target batch using this
path. `owned-video` means GPU upload memory, `owned-system` regular upload
memory. Earlier replays during game recording keep the index-only path,
since switching heaps there would invalidate the game's live graphics
tables. They do not count as evidence for the typed control.

The first offline run produced expected values but the D3D12 debug
layer caught tables from the previous heap in the shared signature.
Use a separate root signature for the gather, publish and finish.
It has no game tables. Invalidate the bound heap cache so the next
survey rebinds its heap. The offline test switches back on the same
list and checks the next fingerprint, the published halves, a second
partial tile, stale, rejected, missing position and missing run cases.
The compiled base and shadow controls must contain a float buffer load
from space 100 and no other SRVs except the request buffer. Six negative
checks on temporary header copies rejected a wrong space, missing float
load and extra game UV binding for both shaders.

Use `../captures/2026-12-13-owned-uv/audit.py kalm f2 pt` from the repository
root to compare each run to its session 131 counterpart. Compare only
matching element, entry count and stored triangle count. The signature
is the first tile's index range and hash and the entire request's end.
It cannot establish identity with the original fault, which had no hash.

Installed code 3cd816d after 36/36 with GPU validation. Manager and sun
differences from the baseline matched the previous run. All three
replays used GPU upload memory on the test GPU.

- Kalm passed 442/442 scene fits. All 28,564,071 base UV values verified
  over 80 observations, including five full target batches. Both workloads
  shared with `kalm-unit` matched on the signature.
- F2 reached cut 27. All 456,404,904 values verified over 286 base
  observations after F2, 468,586,032 over 296 including loading. All
  12 workloads shared with `f2-unit` matched on the signature. Present
  13511 completed #25 of 32, 19,189 entries, 1,080,562 stored, all
  3,241,686 UV values verified. First tile [173,1003756), hash 709419874,
  end 4,074,286. Did not see 939,792 triangles with F2.
- PT reached the river (28 cuts logged, cabin anchor at 15). All
  303,006,792 values verified over 168 base observations. All nine
  workloads shared with `pt-unit` matched. Present 8233 completed #27
  of 32 with the same 1,080,562 triangles and signature as F2. Scene
  fit 5,783/5,784 after loading, with one miss at 22:26:44.
- `pt-repeat` reached cut 27 with 5,808/5,809 fit after loading. All
  305,797,431 values verified over 164 base observations. Nine matching
  workloads with `pt-unit`, including the same signature for 1,080,562
  triangles at present 8144 (#28 of 32). Neither PT replay saw 939,792.
  All four runs had zero late records, oversized entries or unchecked
  decodes. Saves and settings restored. Across the harness windows,
  1,093,773,198 of 1,093,773,198 base values verified.

No verified read failed in these controls. The load, half conversion,
tile write and publish can work with live indices at this scale. The
control also changes the heap, signature, shader instrumentation and
timing. A pass cannot identify which difference matters, prove a bad
game buffer or certify the shipping path.

Next use the existing barrier callback in addon_lists.cpp to check
the game's UV stream between mesh draw and replay while keeping game
UV reads off. Track transitions and copies by resource generation and
list position. Absence of an observed transition is not proof of a
readable state. Preserve the full-batch evidence requirement. Keep
normal-UV flight retries blocked pending a mechanism change.

### Which transfers reach the mesh before replay (session 133)

In `../tools/check_place.py`, `--trace-transfers --full-decode FINGERPRINT`
temporarily sets InspectMeshViews=3. The same shaders as mode 1 measure
the would-be UV indices without loading game UV data. Exclude such
sessions from visual comparisons. The monitor tracks sparse buffer
generations from creation through destruction, ReShade barriers, copy
sources and destinations, uploads and submissions, including lists
with no work of ours. A reset starts a new recording ID. The draw and
replay stamps bracket the game commands observed on that recording.
The report thread hands off numbered windows to the existing file
writer. The reader checks continuity, event counts, buffer generations
and submission uniqueness. Re-run `../tools/mesh_transfers.py` on a run
folder and fingerprint to include startup. See also `review.py` and
`coverage.py` in `../captures/2026-12-13-uv-transfers`.

Callback order across queues says nothing by itself about GPU completion
or fence waits. All the target buffers were created in copy destination
usage (0x400) and written by a separate copy queue. We saw no explicit
barrier on them. D3D12 permits [implicit state changes for buffers](https://learn.microsoft.com/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12).
This trace cannot establish mapping, current residency or GPU ordering.

Code 5835e04 passed 36/36 under GPU validation. No dropped trace events.
All three replays closed with settings and saves restored.

- Kalm passed 396/396 fit and 72 base observations. Another queue
  submitted position and UV writes between replay and submission at
  present 3426 on 3df1eb41977ed786. The UV write started at 327,680
  bytes, above all candidate UV addresses even with two UVs per vertex.
- F2 and PT both reached cut 27. Of 296 base observations after F2
  (305 including startup) and 163 on PT, none showed a same-list
  transfer or transition between draw and replay, or another queue
  submitting writes to those buffers in the draw-to-submit interval.
  PT passed 5,793/5,794 fit after loading. F2 observed 312 position
  and 305 UV uploads for 356869a438b3cbf8, PT 301 and 296 respectively.
- PT present 6705 matched the failing F2 batch's element 0, request
  #31 of 32, 16,600 entries and 939,792 triangles. First tile [0,591132),
  hash 1135790466, end 3,895,811. Stamps 94958/94960/94964 for draw,
  replay and submit. No write in that interval. The original hang had
  no first-tile hash. The two lighting modes are different.

### Two UV sets in the base pass (session 133)

The transfer evidence turned up a separate address calculation error.
At F2 present 4683 the first tile of 356869a438b3cbf8 reached vertex
515932. No prior observed upload at byte 2,063,728 (4v). Byte 4,127,456
(8v) was written in submission 23473, which also wrote the position.
Measured over complete position triples within each copy submission,
counting each upload again on subsequent submissions, 8v matched 97.3%
on both F2 and PT, 4v only 20.3% and 21.5%. This is a clue, never a
layout selector. The recorded endpoints alone cannot identify every
touched page.

The saved shader in `captures/basepass_f8775/eid_11682` loads the
unique vertex index into _171, then reads TexcoordsSRVs at _171 << 1
and that value OR 1. The two half pairs go to COLOR.xy and COLOR.zw
respectively (output 3). In events 11450 and 11650 the load takes the
vertex index directly. Both layouts use the same typed format and
declare the same TEXCOORD and COLOR outputs. Event 11682 had no visible
work in that frame. Compare the DXIL container digest of the actual
draw to the saved shader, independent of the upload calculation.

Code 11c5ca6 passed 36/36 under GPU validation. With game UV reads
still off, the second F2 and PT flights matched the shader at the
original draw. The digest for 11682 is
`d90173eec359f8697a78aa9eda16aa4a`. The single-set shaders are
`1ba4e94389b0a05a5cb63efe88262ba4` (11450) and
`02fee41a3fe1dd139a7688e274a1609b` (11650).

- Across 450 base observations including startup, seven of 34 groups
  used two sets. No group changed shader. All 12 F2 and 10 PT samples
  of 356869a438b3cbf8 used the two-set shader. F2 present 13651 and PT
  present 8276 matched on request #24 of 32, 19,189 entries, 1,080,562
  triangles, first tile [173,1003756), hash 709419874 and end 4074286.
- All 278 observations after F2 and all 162 on PT passed the view
  checks. Neither flight showed an intervening copy or barrier for
  356869a438b3cbf8. Again at vertex 515932 (F2 present 4668) we saw a
  prior upload at 8v only. PT had 5,802/5,803 scene fits. Another queue
  submitted writes inside the coarse bounds of two other groups
  (20b224060c48a847 at 7254, cd6de6d5524d0b2d at 7856). These ranges
  include gaps. Whether a referenced vertex was written is unknown.

In `src/game_survey.hlsl`, LoadTexcoord uses v for all shaders. On the
two-set shader this reads UV0 of v/2 for even indices and UV1 of
floor(v/2) for odd ones. The position can be correct while the texture
sample is wrong. The trace alone cannot show whether a misaddressed
read caused the hang or any particular visible artifact.

Next pass the verified layout from the draw to both decode paths.
Count complete vertices (view elements divided by the number of sets)
before multiplying v to address UV0. Cover both the combined
`s.texcoord_count` in `src/decode_core.hlsli` and the split `kUvs` bound
in `src/game_survey.hlsl`. Test one and two sets with distinct UV pairs,
the last complete vertex, a partial last vertex and invalid indices in
private memory. Keep unknown layouts out of game UV reads. A normal
flight still needs a changed mechanism and offline validation.

### UV0 in the combined and split decoders (session 134)

Pipeline classification matches the original mesh shader digest in
`src/mesh_views.hpp` even when tracing is off. The three base shaders
above cover all 34 groups in the two session 133 layout traces. The
two shadow variants with UVs use the unique index directly. In
`captures/envshaders_f8775`, 8631 takes _159 from _158 and loads _159
(digest `3647f893c70872e68e8279f4c8f43b0d`). Event 8892 takes _198
from _197 and loads _198 (`935e35d0c71bb53159635347b5ca48ca`).
Unrecognized shaders and absent bindings give zero UVs without even
querying the view. A later recognized pass can rebuild the group.
Check a new shader's loads before extending the list and update the
base layout table in `../tools/mesh_transfers.py` at the same time.

GameBindings carries the number of half2 entries per vertex to replay.
The shader counts complete records before computing the first entry.
The combined and tiled paths use the same functions, including the
address calculation used by the private read control. Vertex ranges
remain in vertices. The private control encodes the **element** number
so consecutive vertices of a two-set mesh must read consecutive even
elements. A trace with the shader ID now checks upload coverage and
write overlap at that shader's stride. Older traces without the ID
retain the old four-byte assumption.

Rechecked the 288 F2 (including startup) and 162 PT base observations
in the saved session 133 layout runs. All fit with the corrected
stride. Of these, 158 used two sets. For the matched 1,080,562-triangle
batch the exclusive end was 4,074,286 against 4,087,808 complete
vertices. Every recorded endpoint now has an earlier upload. The
possible overlaps on other groups remain, including a UV write on
20b224060c48a847 at 7254 that lay outside the old four-byte bound.

`tests/survey_test.cpp` runs both production decoders on private views.
Two Kalm meshlets supply the topology for the small tests. Check
their 369 UVs against CPU-decoded indices with one and two sets,
a nonzero first element, distinct UV1, short views, an incomplete
vertex, an unknown shader with uninitialized descriptors and an
invalid index that would wrap when doubled. The large case uses
the Chapter 12 stream lengths, synthetic meshlets and six indices
including 515932 and both final valid vertices. The 32-request batch
puts 1,080,562 triangles in request 31. Check the 3,241,686 positions
and UV0 values through the last partial tile against the CPU, and
compare both paths byte for byte. This uses committed allocations.
It does not reproduce streaming, sparse mapping or the original
hang. Both paths passed. All 36 tests passed under GPU validation,
then survey, decode and shadow_group passed again on their own.
No installed changes or game sessions in this step.

### Faster offline validation (session 135)

The old four-worker suite took 638, 648 and 673 seconds. The new one
took 234 seconds with the same 36 tests, frame counts and quality
thresholds. Within a test, DispatchHarness reuses a pipeline when
the shader bytes are identical on the same device and root signature.
The initial texture data stays in upload buffers. Every dispatch
still resets the outputs, runs the shader and any following passes,
then waits for the GPU. Callers that discarded UAV 0 can now skip its
readback. No test result is reused. The direct lighting comparison
can run as soon as its producer is done and a worker is free.

Earlier `--gbv` suite runs, including session 134, left the ordinary
debug layer on for seven tests without GPU validation. See
`docs/state.md` for the list. The repeat with GPU validation reported
zero errors on all seven. Their output otherwise matched the saved
baseline, including the full-size UV test. The runner and test device
now check for a lost validation flag.

### Corrected UV0 on the flight (session 136)

Installed combined 4004ea6. Two `ch12_bronco_start` replays with
`--owned-uv --full-decode 356869a438b3cbf8 --windows 128` reached
cut 27 (align on the cabin shot, raw cut 14 on F2 and 15 on PT).
See `../captures/2026-12-14-uv-flight` and its `audit.py both`
from the repository root. Private GPU upload memory at list close,
index inspection for earlier replays. The startup log confirmed game
UV reads disabled. Each run had one shadow observation in index
inspection mode. Counts below cover the non-stale base passes only.

- Game lighting after F2 verified 494,909,115/494,909,115 values
  in 285 observations. Of these, 98 two-set observations accounted
  for 357,619,701 values. Three full target batches.
- PT verified 265,029,519/265,029,519 values in 161 observations,
  including 198,579,003 on 55 two-set observations. Three full
  target batches. After loading, scene fit passed 5,795/5,796.
  The one miss was in the report just after the cut at 00:26:25.
- Both had zero late records, oversized entries and unchecked
  decodes. All five original save files and the ini matched by
  SHA-256 after each session. Normal settings are restored.

All five target workloads shared between modes matched on the
first tile's range and hash and the whole request's exclusive end.
At F2 present 13403 (#24 of 32) and PT present 8191 (#27 of 32)
the same 19,189 entries and 1,080,562 triangles verified 3,241,686
values each. Tile [173,1003756), hash 709419874, end 4074286.
Both reported 4,087,808 complete vertices for 8,175,616 half pairs.
PT present 6618 (#3 of 32) also verified 2,819,376 values for
16,600 entries and 939,792 triangles, tile [0,591132), hash
1135790466, end 3895811. This matches the session 133 PT inspection.
The original F2 hang was #31 of 32 and had no tile hash.

The corrected private gather works with live indices. Game UV
descriptors, sparse mapping and timing still differ. Neither run
tests normal texture appearance or proves the hang resolved.

### Corrected UV0 with game buffers (session 137)

Installed 4004ea6 unchanged. Replayed `ch12_bronco_start` with
`InspectMeshViews=0`, one-second reports and GPU markers on.
That uses the split decoder with the game's UV buffers. No owned
substitute, view inspection or transfer tracking. The combined
decoder has only been tested offline with the correction.
See `../captures/2026-12-14-live-uv` for the logs and `audit.py`.
Counts below refer to base group 356869a438b3cbf8, element 0.

- PT reached cut 27 in 128 windows. Ten logged matches, one in
  a full batch at present 8254 (#23 of 32), 19,189 entries and
  1,080,562 triangles. After loading, 5,824/5,825 scene judgements
  passed. The one miss was in the report after cut 7 at 00:35:00.
- Game lighting reached aligned cut 27 (raw 28) in 128 windows after
  F2. Eleven logged matches, one in a full batch at present 13620
  (#20 of 32), also 19,189 entries and 1,080,562 triangles.
  Geometry capture stayed active. F2 stops ongoing scene judgements.

Both completed without a GPU fault, stale target triangles, late
records, oversized entries or unchecked decodes. After each close
all five saves and the ini matched the originals by SHA-256.

Six pairs of entry and triangle counts overlapped between modes.
Five also appeared in both private controls, including the full
batch above. Counts do not identify indices or verify UV values.
Neither live log shows the original 16,600 entries and 939,792
triangles (#31 of 32 on F2). The stride error was real. Its role
in the hang is still unknown. No visual comparison in this test.

### Chapter 12 game-lighting stress test (session 138)

Parsed the original checkpoint with `stopped_decodes` in
`../captures/2026-12-13-stream-reads/f2`. The first unfinished
dispatch was UV gather 1/8 at present 9740. Search for completed
base decodes of 356869a438b3cbf8, element 0, 16600x1 entries,
939,792 stored, zero stale, separately flagging request #31 of 32.
The matcher finds the known PT control at present 6705 in
`2026-12-13-uv-transfers/pt`. The fault had no index hash.

Replayed `ch12_bronco_start` on installed 4004ea6 with GPU markers
and game UVs. Count completions only after the F2 confirmation.
See `../captures/2026-12-14-f2-stress`, `audit.py` and `verify.py`.
Align cut 14 on its five preceding shot lengths. The fault report
followed cut 15. The original lead-in had 375 frames.

| Run | Temporary change | Frames from cut 14 to 15 | Last aligned cut | Logged group matches |
| --- | --- | ---: | ---: | ---: |
| original | Original 10 s reports | 368 | 19 | 10 |
| pace35 | 35 fps | 134 | 20 | 5 |
| pace45 | 45 fps | 172 | 20 | 9 |
| every30 | 30 fps, survey every frame | 115 | 19 | 4 |
| lead28 | Switch during cut 14, 2.8 s delay | 166 | 19 | 0 |
| dense | Survey every frame, rebuild interval 5 | 360 | 27 | 16 |
| lead335 | Switch during cut 14, 3.35 s delay | 135 | 20 | 2 |

All but the first used 1 s reports. No GPU fault, stale target
triangle, late record, oversized entry, unchecked decode or dropped
decode note. Of 46 logged completions, 44 stored more triangles
than the fault. None matched it. Two full batches:

- dense, present 13062, #17 of 32, 19,189 entries, 1,080,562 stored.
- lead335, present 7008, #31 of 32, 10,397 entries, 618,512 stored.
  F2 confirmed 111 ms before cut 15. The group refreshed at 6999.

The refresh before the original F2 fault at 9732 and the successful
PT `2026-12-13-moving-reflections/soft-split` at 6680 both went from
8,294 entries with mip hash 9281bd273ff03fb8 to 74d6eb1c06efda8a.
Both then reached #31 of 32 with the target counts. In lead335
the same starting hash changed to 18fcf604b0b0f287, as in the
two previous F2 view surveys and the earlier F2 private control.
All four reached 10,397 entries. This is a useful way to distinguish
streaming states. The refresh records the observed mip change,
not a hash of the actual vertex indices. Look for the original
transition and dispatch in wider QA. The hang remains unresolved.

**Release decision after session 138 (2026-12-14).** The original
hang on 4abef96 no longer blocks release. With the corrected decoder,
both lighting modes and seven stress runs completed without a GPU
fault. We cannot attribute the hang to the stride error. End dedicated
retries. If the fault returns on the corrected build, keep the crash
report and reopen it as a blocker.

All saves and the ini matched after each run. The two restores
in pace35 tried to use the same second's backup folder. Verified
the only remaining differences were FrameLimit Limit and LogStats,
backed them up and restored the original. `check_place.restore_sky`
now makes unique folders, tested twice in the same second.

### White cliff reflections and material colour (session 139)

Compared Kalm's inn, the ship hall (test slot 27) and the Chapter 12
river with the corrected UV decoder and no extra mods. Captures in
`../captures/2026-12-14-environments/`. Two path-traced samples,
game lighting, then path tracing again. Each sample averaged three
4K HDR10 frames in linear light before taking the median in a fixed
rectangle. Reviewed short clips in motion too. The nearest depth
checks matched the game within 1% at over 99.5% of visible samples in
each scene. That checks the camera view only, not reflection hits,
offscreen occluders or moving geometry during transitions.

The river waterline diagnosis in session 115 was wrong. Keeping the
game's screen-space result and confidence on actual misses alone left
the bands intact. Kept that fallback for misses. In the forward view,
forcing misses took the middle band from 261 to 58 nits. Blacking out
hits took it to 11. Removing direct sun also took it near 11. Probing
the material showed white tiles. Rejecting a tile on 16 white probes
as a diagnostic cut the centre and right bands to 53 and 22 nits.

`CopyAlbedo` now checks all 4,096 samples it already writes. If every
packed texel is white with zero metallic, use the mesh colour learned
from visible G-buffer pixels. One different texel keeps the original
tile path. A genuinely white surface can also qualify. This gives a
mesh average and needs visible samples, with the usual neutral colour
until then. No scene IDs, exposure scale or light multipliers.

River trial, nits (median of three path-traced measurements in each
build, game column from the updated run). See `compare.py`,
`water.png` and `water-review.mp4` in the capture folder.

| Region | Before | Updated | Game |
| --- | ---: | ---: | ---: |
| Forward centre reflection | 279.2 | 41.8 | 46.1 |
| Forward right reflection | 190.0 | 19.0 | 20.3 |
| Open water | 58.1 | 16.1 | 17.6 |
| Sunlit cliff | 74.6 | 68.3 | 63.2 |
| Turned left, reflection | 106.9 | 17.2 | 17.7 |
| Turned left, boat | 17.6 | 7.0 | 6.8 |
| Turned left, shaded cliff | 11.3 | 4.3 | 6.0 |

The first long motion recording stalled on the writer. Shorter clips
with spaced readbacks worked. Used complete 4K samples for the table.
The updated run traced 3,616/3,616 frames. Check indirect fill in the
side cliff shadow, which now reads too dark.

On the installed a1c49f9 the inn fit 1,807/1,807 scene checks and
the hall 1,948/1,948. No late records, oversized entries or unchecked
decodes. In logged capture windows, 1 of 935 material captures in
Kalm and 0 of 82 on the ship had no usable tile, against 38 of 69
on the river trial. These are counts of captures, not unique assets.

Both interiors retained their earlier lighting differences. Kalm's floor
was 1.9 nits before and after vs 5.5 in game lighting. The bookcase
was close in brightness. The ship floor was 12.1 before and 11.9 after
vs 7.2, and the wall 21.7 before and 21.9 after vs 12.2. People move
through the hall and lighting varies across the repeats. The updated
floor's median blue/red channel ratio was 0.24 vs 0.64 in Kalm and
0.43 vs 0.09 on the ship. Inspect the contributions of local lights,
emissive surfaces and indirect fill in both rooms before adjusting
brightness or colour. The errors point in opposite directions.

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

The extra four bytes per pixel in `water_reflect.hlsl` hold
13 bits per projected coordinate and six for a weight. Limit
the weight to 52/64. Store the projected reversed Z scaled by
1,024 in the existing fourth half. The inserted loads use the
same texel in depth and scene colour. Fade from full weight to
zero between 1/256 and 2/256 relative depth error and over the
outer 4.5% of the view. Only visible hits use this path. A ray
missing the captured geometry preserves the game's colour and
confidence. A ray that hits something behind the viewer still
has its own traced colour.

## Character samples and the floor cache

With baked guidance a rough jacket no longer needs the same sample
count as the eyes. The character queue in `path_indirect.hlsl` reserves
one range at each end of the pixel list using wave prefix counts.
`probes.hlsl` uses the same split for independent GI. Skin and eyes
use the upper end, descending. Every live pixel can enter at most one
range. Keep the extra count separate from the count that drives the
indirect dispatch. Empty waves, mixed shading models and a dispatch
rounded up to a whole group must all obey that bound. A camera cut
doubles character samples for two frames. It leaves scenery alone.
`tests/guided_lighting.hpp` reads back the counts and pixel indices.

The six directional floor bins of a cell share a fallback when the
requested directions lack evidence. A reader used to sum the six
bins for every neighbour. Now the writer stores the same mean at
`kFloorMeanAt` when updating the cell, including when the world
grid wraps. The cache takes 2 MiB. The mean is independent of the
viewer. It never mixes cells or feeds the next frame's fit.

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
