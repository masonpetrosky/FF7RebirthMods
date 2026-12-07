# Recon: what the game gives us for ray tracing

Findings log for `docs/plan.md`. Newest at the end of each section.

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
- `uv` is the vertex's `TexcoordsSRVs[group]` entry (`R16G16_FLOAT`, one per vertex, indexed like the positions).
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

## Probe session 1 (2026-11-08 15:17-15:19, build 272081d)

- Ray tracing tier 1.2, mesh shader tier 1.0 (RTX 5070 Ti, 15,995 MB). Video memory budget 15,227 MB; the game
  climbed from 3.0 to 8.1 GB while loading and walking: about 7 GB free for our acceleration structures.
- The descriptor mirror (NPC Motion's, copied) cost 1.2-2.5 ms of CPU time per frame: 2,900-6,300 copy/update calls
  and 15,000-27,000 descriptors a frame. NPC Motion pays the same. The ray tracing add-on therefore keeps no mirror.
- The plain byte search found 85 skinned vertex shaders but no environment, LOD, culling or GPU-scene pipeline: DXIL
  names are LLVM bitcode strings at any bit offset (shifts 1-7 in those shaders, 0 in the skinned ones). The
  bit-shift search (`src/dxil_names.cpp`, from the Vegetation and Hair Fix) finds all of them in the captured
  containers, and the reflection returns their registers (`tests/reflect_test.cpp`).
- The probe split Direct3D 12's one pipeline slot into graphics and compute by the bind event's stages, which for
  `SetPipelineState` are "all": no run was counted. Build 2 keeps one current pipeline.
- RenderDoc lists only the array elements a dispatch read (`tools/rdc_array_extent.py`: 2, 7 and 2 elements at
  11450, 11623 and 4443, sparse: 2-4 and 6-9 at 11623), so the valid extent of an array is unknown on the CPU.

## Probe session 2 (2026-11-08 15:29-15:31, build 4c2f689)

- Found and running (per frame, walking and standing): 8 environment mesh pipelines (~25 dispatches a frame), 2
  culling (~16), 5 LOD (~15-18) and 3 meshlet passes (~16): the LOD chain runs once per view (main view, shadow
  cascades and others); 85 skinned (180-360 draws) and 17 GPU-scene pipelines (200-415 draws). Three pipelines had
  one of the probed names but not the pair (reflection "failures", harmless).
- Every dispatch binds a new descriptor table for its arrays (~20,000 different handles in 10 s, a few hundred
  reused when the ring wraps): Unreal copies the descriptors into its online heap per dispatch. So our passes run
  inside the game's command list at those dispatches, where the tables are valid, and put the game's state back.
- Each bindless array is its own root descriptor table (binding 0), next to Unreal's two shared tables and root
  constant buffers: e.g. the environment mesh shader's `MeshletsSRVs` (t0 space3) in root parameter 5, 9, 10, 11 or
  12 depending on the pipeline; the LOD pass's hierarchy (t0 space10) in parameter 6 or 7; the meshlet pass's group
  indices (t0 space9) in 7 or 8; the culling pass's mesh infos (t0 space4) in 7. Our compute root signature needs
  one table with one unbounded SRV range per array we read, and gets the game's handle of that dispatch.
- NPC Motion's byte search finds all 85 skinned shaders the bit-shift search finds: no NPC Motion bug.
- The probe's callbacks cost about 0.2 ms of CPU time a frame; video memory in use settled at 8.0 GB.

## Probe session 3 (2026-11-08 15:43-15:45, build c7170a8)

- The game ran and exited normally. The GPU read test never ran: in every window the command list's compute root
  signature had a root-constants parameter (3) the game had not set, and the first rule required every parameter to
  have been seen. Direct3D 12 leaves a root argument the game never set undefined before our pass and after it, and
  the game sets it before its own shaders read it, so unset tables and root constants need nothing. Root buffers
  (CBV/SRV/UAV) still block when unseen: ReShade reports them only when it can resolve their address. Build 3b also
  prefers command lists with no compute state for the first 200 environment dispatches of a window.

## Probe session 4 (2026-11-08 15:48-15:50, build e744440)

- The game ran and exited normally; the read test again did not run: "compute root buffer 4 not seen" in a compute
  layout `0:table(srv x64) 1:table(uav x16) 2:push(cbv b0) 3:constants() 4:push(6 samplers, space 1000)`. Parameter
  4 is how ReShade lists a Direct3D 12 root signature's static samplers (after the real parameters): part of the
  root signature, nothing to bind or put back. Build 3c skips sampler-only parameters.
- ReShade has no event for `SetComputeRootSignature`; the layout comes with the argument events. Unreal sets a root
  signature's arguments right after the root signature, with no pipeline bind in between, so at the test (a pipeline
  bind) the tracked layout is the bound one.

## Probe session 5 (2026-11-08 15:52-15:54, build d2ebeda)

- The read test ran 10 times inside the game's command lists and the game ran and exited normally: binding the
  game's tables to our root signature and putting its compute state back work. The game never set its compute
  root signature's root constants (parameter 3).
- One run read a base pass dispatch (a menu scene): all 203 of its meshlets, 4,300 vertices, a 2 m box at the origin,
  the camera nearby. The others landed on other variants of the environment mesh shader and read the wrong buffers
  (every entry skipped, implausible camera): the depth prepass (`MainInPrePass`) binds
  `MassiveEnvironmentCullingGroups` at b2 (group origins at another offset) and the shadow depth pass
  (`MainInShadowDepthBatched`) has the instance counts at t1 (no `BatchedMeshletsOffset0`) and `ShadowDepthPass` at
  b1. Build 3d (`src/env_variant.cpp`) lets the test use only variants whose bindings and constant buffer offsets
  match by reflection; `tests/env_variant_test.cpp` classifies the captured base pass (11450, 11623), prepass (4443)
  and shadow (9390) shaders correctly.

## Probe session 6 (2026-11-08 15:59-16:01, build af750c8)

- The game ran and exited normally; two of the eight environment mesh pipelines are the base pass variant. The read
  test never ran and left no note: it waited for the game's next pipeline bind after a base pass dispatch, and the
  base pass lists have none (as in the Kalm capture: the scenery's mesh dispatches with one pipeline, then `Close`).
- ReShade's `close_command_list` event comes just before `ID3D12GraphicsCommandList::Close`. Build 4 records the test
  there: the dispatch's tables are still valid, the tables' descriptor heap is bound again in case the game changed
  heaps, and nothing of the game's follows in the list, so no game state is put back at all (Unreal sets its state
  again in every new command list). The compute-state tracking and restore of builds 3-3d are gone.

## Probe session 7 (2026-11-08 16:14-16:16, build fbe0364): the GPU read path works in the game

- The read test recorded in all 11 windows, just before the game closed the command list, and the game ran and
  exited normally. Where the dispatch had work, every referenced meshlet was decoded and none skipped: e.g. 1,088
  meshlets, 44,178 vertices (about 40 per meshlet), box -10,291..-5,582 x -29..1,340 x -1,458..-380 cm with the camera
  at (-4,138, 1,186, -317); standing still, two windows read the same bucket (78 and 79 meshlets, the same box) with
  the camera at (275, 3,512, 318). The other windows caught a bucket with nothing to draw that frame (list 0).
- So the stage 1 path works in game: our compute pass reads the game's meshlets, positions and control points
  through the game's own per-dispatch descriptor tables, at the command list's close, without touching the game's
  state.

## Capture session 1 (2026-11-08 17:38-17:41, capture build 1, 980d2f0): the capture works in game

- The game ran about 2.5 minutes of walking and exited normally; the game window read `ReShade.ini` again (Shader
  Injector's dummy swap chain is gone).
- Recognized by reflection: 1 culling, 1 LOD, 1 meshlet and 2 base pass pipelines; 10 others have the names but
  other declarations (the shadow chains' passes and the like) and were left alone. Per frame about 6 culling, 4 LOD,
  6 meshlet and 3 base pass dispatches.
- Our surveys at the culling-chain dispatches, recorded just before the game's own with its compute root signature,
  root arguments and pipeline put back: 100-370 in every 10 s window, about 3,600 in all, none skipped (every root
  buffer the game had set was known every time).
- Groups: 16-21 known at a time, global slots 0-18. Every group the main view's chains surveyed got all its copies
  (8.6 MB of the 256 MB arena) and its cut, with no mesh that did not fit and no reference out of range (deepest LOD
  stack 5). From 1 control point, 1 mesh and 8 meshlets up to 7,589 control points, 266 prefabs, 334 meshes and
  43,332 meshlets (2.46 M vertices); cuts of 1 to 9,258 meshlets. Copy requests: none with sizes that differed, none
  outside the arena, never out of room.
- Readbacks: 300-430 records a window, none stale, never short of slots, every list's records submitted.
- Cost: the add-on's callbacks 26-33 us a frame (66-97 us while loading). Video memory in use rose with the game's
  streaming from 3.3 to 8.4 GB of a 15.2 GB budget.
- Streaming, seen in the log: global slots are reused by other groups as the player walks (slots 0, 1, 2, 13 and 16
  each held two groups); a group cut twice gave 43 then 16 meshlets, its resident mips having coarsened in between.
  Groups unseen for 30 s were dropped (2-4 a window) and copied again when seen again. Both point at the next build:
  copy the resident mips again every few seconds and cut again when they change, and keep a group until its global
  slot shows another group or memory runs short (scenery out of view still casts shadows and shows in reflections).

## Capture session 2 (2026-11-08 18:15-18:18, capture build 2, 030f6d6): the check in game

- The game ran about 2.5 minutes of walking and standing and exited normally; no errors in ReShade.log.
- Twelve checks, one per 10 s window (images: `tools/check_image.py` on the dumps). Once 5-15 groups were captured,
  of the samples where the game shows a surface: 85-97% within 1% (97.1% on a staircase), median relative
  difference between 2^-21 and 2^-20 (about 1e-6: the same geometry to a hundredth of a millimetre at 10 m), our
  ray hitting nothing at most 1.6%.
- Ours nearer than the game (the error case): 0.00-0.34% in eight checks, 0.75-2.6% in four. In every image those
  samples outline alpha-tested foliage (a fern, bushes, palm fronds, a tree's canopy against the sky): our triangles
  are opaque, while the game cuts the leaves out of their cards with their textures. Foliage needs its opacity before
  stage 2 (leaf-shaped shadows).
- Ours farther (2.6-30%) lies exactly on characters and props: Cloud, NPCs, a café's umbrella, sofas and potted
  palm, benches, a vending machine, lamp posts, deck chairs. They are drawn as GPU-scene and skinned meshes, not
  through the environment's mesh shaders, and are stage 1's remaining work.
- 15-20 groups at a time, 0.7-1.3 M triangles, BLASes 44-81 MB.
- Churn: while walking, the resident mips of most groups changed every few seconds (mips copied again 15-192 times a
  window, still 20-60 standing still), and every change dropped the group's soup and BLASes and rebuilt them all:
  1,600-12,400 prefab BLAS builds a window. So at check time some groups were mid-rebuild and missing from the TLAS
  (the checks with about 70% agreement), and the add-on's callbacks rose from 30 us to 0.3-2.1 ms a frame (the BLAS
  builds' recording and their prebuild queries), the frame rate about 8% below session 1's walk. The next build keeps
  each group's last complete BLASes until its rebuild is done, and rebuilds a group at most every few seconds and a
  few groups at a time.

## Capture session 3 (2026-11-08 19:02-19:05, capture build 3, 91f184b): streaming without the churn

- About 3.5 minutes of walking and standing in a resort area (palms, cafés, a bar, a pier); the game exited normally
  with no errors in ReShade.log; no stale record, no missing slot, no buffer or status word short; 0-5 status words in
  use at a time.
- 19 checks (`captures/session10`, images by `tools/check_image.py`). The first ran before a captured group was in
  view; in the 18 after it, with 6-16 groups in the TLAS, 81.6-97.2% of the samples where the game shows a surface
  agree within 1% (session 2: 69.5-97.1%, its dips with groups mid-rebuild), the median difference about 1e-6 as
  before. In the agreement images the scenery is white throughout; gray (ours farther, 2.2-16.8%) lies exactly on
  characters and props (Cloud and the townspeople, umbrellas, café tables and chairs, lamp posts, potted palms, floor
  mats, a curved walkway).
- Ours nearer (0.05-3.33%): mostly only 1-5% nearer, at a median 13-60 m from the camera, and the same in session 2's
  checks (measured again from its dumps): the game draws distant meshes at a coarser LOD than the finest one resident,
  which is the one we cut. At grazing angles a small offset shows as a large depth difference: in check 7 a rounded
  column 27 m away, seen nearly edge-on, makes a sliver up to 11% nearer (our side of it 10-20 cm wider). The rest is
  foliage (black speckles on fern beds, hedges and palm crowns: our leaf cards are solid; check 12's 3.33% is mostly a
  fern bed). For stage 2: a shadow ray leaving the game's coarser surface can hit our finer version of it, so ray
  origins need an offset growing with distance (or, near the camera, a cut at the LOD the game draws).
- Streaming: 407 rebuilds started, 372 done, 22 (5%) found no mesh's cut changed. A rebuild changed about 22 meshes
  (4,204 cut finer and 4,074 coarser over the session: what comes closer refines, what falls behind coarsens) and
  rebuilt 19 prefabs' BLASes while 87 kept theirs (6,987 rebuilt against 32,493 kept: 18%). BLAS builds 10-967 a 10 s
  window, 8,035 in all (session 2: 1,600-12,400 a window), never more than 64 in a frame. 64 groups were new over the
  walk and about as many dropped.
- The add-on's callbacks: 44-388 us a frame per window, about 190 us on average (session 2: 0.3-2.1 ms).
- Groups whose resident mips are newer than their generation: 0-11 at a time, about 5 of the 12-14 in use. The number
  does not grow, but with a rebuild at most every 300 frames per group and 2 at a time, about half the groups are one
  rebuild behind the game while walking.
- Video memory in use rose from 4.3 to 10.0 GB over the session, as in session 2 at the same times (4.5 to 9.6 GB):
  the game streaming the area in (our buffers are allocated once at startup).

## Capture session 4 (2026-11-08 20:05-20:08, capture build 4, ab0bc65): characters and props in the check

- About 3.5 minutes in the same resort area (the promenade, cafés, a bar's interior); the game exited normally with no
  errors in ReShade.log (its two warnings at exit were in session 3's log too); no stale record, no missing slot, no
  buffer or status word short. The game's window reads `ReShade.ini` again now that Shader Injector is gone.
- 18 checks (`captures/session11`; `tools/check_image.py` for the images, `tools/check_stats.py` for the shares and
  clusters, `tools/session_table.py` for the log). The first, about 25 s in, ran before any environment group was complete
  (83.9% hit nothing), and its agreement image already shows Cloud, the townspeople, umbrellas, chairs, tables, stools
  and potted palms white: characters and props need no capture time.
- In the 17 after it: 91.6-99.7% of the samples where the game shows a surface agree within 1% (median 98.6%; session
  3 with the environment alone 81.6-97.2%), 16 of 17 at or above stage 1's 97%; median relative difference between
  2^-22 and 2^-19 (about 1e-6). The exception, check 3 (91.6%, 7.8% farther), came about 45 s in with 6 groups in its TLAS
  and 12 complete by the end of its window: its gray is floor and walls of groups not built yet.
- Ours farther elsewhere 0.0-2.2%: scenery of groups not built yet at the edges, and in check 18 a thin pole a few
  metres from the camera that ours lacks. No draw was skipped, so it is drawn by a kind of draw the add-on does not
  record (neither skinned nor on the GPU scene, or not an indexed draw): to be found in a capture of this area.
- Ours nearer 0.12-2.08% (session 3: 0.05-3.33%), in the images:
  - alpha-tested foliage: palm fronds and ferns, our leaf cards solid, as before;
  - alpha-tested hair: check 9's 1,497-sample cluster is Cloud's hair about a metre from the camera, where the game's
    depth shows the room behind the gaps between his hair cards;
  - glass: in check 18 a shop front's panes at the top right, which the game's depth looks through (translucent
    surfaces are drawn after the depth);
  - distant LOD differences, as in session 3.
- Characters and props: 127-1,169 sections a check (0.31-1.32 M triangles), every draw of the two kinds recorded, none
  skipped. Three pipelines of the two kinds have other inputs; none was drawn in a check's frame. Their GPU time was
  about 1-4 ms a check, once per 10 s (offline 1.2 ms for Kalm's 177 sections, 0.49 M triangles).
- The log's counts of inactive triangles and of bone rows out of range were wrong (tens of billions): the counters'
  readback took their whole allocation, rounded up to 256 bytes, and summed stale words past the counters. Fixed after
  the session (exactly 16 bytes a section; `tests/manager_test.cpp` checks that one counter set per section is read).
- Our GPU work 0.016-0.089 ms a frame on average (surveys, cuts, decodes and BLAS builds). The check's own time read
  0.000 because it was averaged over the window's frames; it is now logged per check, with the instances and TLAS apart
  from the rays (offline on Kalm's frame: instances and TLAS 0.34 ms for 45,335 instances, sample and rays 0.06 ms).
- Streaming as in session 3: 10-20 groups, 6-16 in a check; BLAS builds 64-1,154 a window, at most 64 a frame; BLAS
  memory in use 23-82 MB. Callbacks 63-495 us a frame per window, 211 us on average (session 3: 190 us).

## Capture session 5 (2026-11-08 21:45-21:48, capture build 5, f47bece): the masks never ran

- About 2.5 minutes on the resort's promenade (palms, ferns, deck chairs); the game exited normally with no errors in
  ReShade.log, its window reading `ReShade.ini`.
- The masked prepass is recognized in game: 2 pipelines, about 6 dispatches a frame, their bindings found every time
  they were asked for. But no mask was captured (no round in any window): the add-on's close hook handed a command
  list to the capture only when it held readback records, base pass dispatches or the check's draws, and the masked
  prepass runs in lists of its own (the depth prepass's), so their dispatches were collected and dropped at every
  close (a reset clears them: nothing stale was used). The offline tests call the capture's close directly and could
  not see it. Fixed in capture build 6 (the hook counts masked dispatches too); the log now gives the masked prepass
  surveys and the groups they found each window.
- So the check ran without masks: 13 checks; once the environment was in, 88.0-99.7% within 1%. Ours nearer up to
  10.85% (check 7: palms beside the promenade's railing, our fronds solid cards in front of the sky the game shows
  between its leaves: the case the masks are for), 5.76% and 7.98% in two more palm views, 0.2-2.5% elsewhere.
- Characters and props 68-2,535 sections a check, none skipped, 0.5-4.7 ms of GPU time a check. The check's instances
  and TLAS took 0.20-0.39 ms per check in game (7-15 groups), its rays 0.04-0.07 ms. Callbacks 56-627 us a frame per
  window, 164 us on average.

## Capture session 6 (2026-11-08 21:54-21:56, capture build 6, 5bf5953): leaves cut out in game

- About 2.5 minutes on the resort's promenade again (palms, deck chairs, Cloud); the game exited normally with no
  errors in ReShade.log.
- The masks run in game: 190-340 masked prepass surveys per 10 s window, 3-12 groups found by them, 37-89 rounds a
  window (17 claimed materials in the first: 2 masks, 29 opaque placeholders; 6 masks and 64 placeholders over the
  session), pool slots in use 2-452 of 1,024 (most of them rounds in flight), no round short of room.
- The palms are cut out: in check 6 (the view of session 5's check 7) our fronds have the game's leaf shapes where
  they were solid cards. Ours nearer in the palm views 4.65-4.72% (session 5: 10.85%), its largest connected patch
  110-115 samples (760), within 1% 91.3% (88.0%). What is left lies along the frond edges, both ways: ours nearer
  (mostly 1-30%: a frond behind the one we hit) and ours farther or missing (2.5% and 1.6% in those views, up from
  0.9% and 0.2%). Probable causes: the game's test is plain at 0.40 there (the Vegetation and Hair Fix's threshold in
  the user's ini) and ours at 0.5, so our leaves are a little thinner; our masks stop at 512 x 512; the game draws
  distant palms at a coarser LOD than the one we cut. Elsewhere 0.32-2.4% nearer, within 1% 95.2-99.4%.
- Costs: our GPU work 0.004-0.071 ms a frame; per check the instances and TLAS 0.21-0.38 ms, the rays (now with the
  alpha test) 0.04-0.11 ms, the characters and props 1.1-4.7 ms. Callbacks 43-534 us a frame per window, 147 us on
  average.

## Session 14 (2026-11-15 00:28-00:35, stage 2 build 1, 9ba30e2): our sun shadows in game

The first session with our shadows on screen (`captures/session14`: the check images; the log read with the session
summary script, one line per 10-second window). Daylight on the cruise ship's deck, with palms and a crowd; standing still about
three minutes with ours, 24 seconds with the game's (M4), then ours and walking for a minute. Frame generation was off
(one present per sun draw).
- Our pass ran on every one of the game's sun draws (447-1,073 a window, none skipped); one sun light pipeline, two
  sun projection pipelines, no layout left alone; every View's frame index read. Device: ray tracing tier 1.2. Clean
  exit (ReShade warned about a command queue's reference count at exit: not ours, we hold none).
- The check against the sun's scene (the TLAS the pass traces: 16,289 environment and about 650 character and prop
  instances): 99.4% of surface samples within 1% in every standing window; 92.5-97.4% while walking, the misses flat
  rectangles on the ground (a draw kind we do not capture yet) and palm crown edges. Every character is in it (white
  in the agreement images). Before the first sun draw the check built its own scene (98.6%), as designed.
- At the same spot, standing: 96.5 fps with ours (94.6-99.5) against 112.0 with the game's (111.7-112.2): 1.43 ms a
  frame, our GPU work being 1.62-1.65 ms (characters and props 0.95-0.99, the scene 0.21, the pass 0.46-0.47); the
  game is GPU-bound there. About 560 skinned and 150 GPU scene draws a frame (Kalm's capture: 177): about 545 refits,
  110 kept and 9 builds a frame. Our callbacks took 6.2-6.7 ms of CPU a frame with ours (45-49 us with the game's),
  spread over the game's worker threads.
- The user's eye: "it looked good. The shadows looked more defined and higher resolution" than the game's (no
  flicker, dots or leaks mentioned).
- Wrong or missing:
  - With the game's shadows on, the check frames had 65 and 126 of about 650 character instances (85-87% within 1%):
    a section not drawn for 120 presents is dropped, and with ours off draws are processed only in check frames,
    10 seconds apart, so every check rebuilt them all at 64 a frame. Switching ours back on, 2,663 sections waited
    for the build budget in that window: the characters' shadows came back over several frames.
  - 19-148 sections a window were left out for a frame because a list not yet submitted was building their BLAS
    (each character is built again every 64 frames).
  - In three windows while walking, 103, 139 and 349 lists with characters were submitted after their view's scene
    was built (left out of that frame's shadows); not yet understood.

## Session 15 (2026-11-15 11:01-11:07, stage 2 build 2, ed0552b): switching kept, frame generation, casters lost

`captures/session15`: the check images and the log (`ReShade.log`, read with `tools/session_summary.py`). Session
14's spot on the cruise ship's deck (daylight, palms, the crowd). Standing about 90 seconds with ours, 26 seconds with the game's (M4,
11:03:47-11:04:13), ours again 50 seconds, a minute walking through the crowd, the options menu, frame generation on
(one sun draw per two presents) standing 30 seconds and walking 30 seconds, the menu again, quit. A clean exit
(ReShade's warning about a command queue's reference count, as in session 14: not ours).
- Our pass on every sun draw in every window, none skipped: 1,103-1,215 a window, 819-870 with frame generation.
- The check against the sun's scene: 99.2% of surface samples within 1% standing (473-508 character and prop
  instances), 98.3-98.5% walking, 99.3-99.4% standing with frame generation, 96.0-97.1% walking with it. In the menus
  and while loading 17.8-29.8%, with no character in the check: the game's depth there is not the world's view.
- Ours off and back on: the two checks with the game's shadows had 435 and 445 instances (ours on: 473-508; session
  14: 65 and 126 of about 650), within 1% 98.9% and 99.2%; the window switching back on had 34 sections waiting for
  the build budget (session 14: 2,663). Left out of the first check with the game's: 11 waiting for the build budget
  (in a check's frame with ours off every section is due for its rebuild, as the period counts presents) and 33
  waiting for an unsubmitted list that builds them.
- Sections left out for a build in another list: 44-129 a window standing (0.04-0.11 a frame), and only 1-8 of
  them had a BLAS from before: the rest are first builds (a rebuild keeps its prior BLAS since build 2).
- Late lists, in bursts only (none in the standing windows without frame generation): 16 and 132 a window just
  after loading in (45-70 instances each, one present after a scene with 480-516 of them); 240 and 143 at moments
  while walking, and 869 and 284 in the options menu, where the notes show one list a frame (48-58 instances
  walking, 52 and 30 in the menu) submitted before the frame's present but after a scene built with no character at
  all; 5 and 11 standing with frame generation (two presents after: the next game frame); 170 walking with it, 101
  in the menu, 809 while quitting. So in those frames the sun's draw is recorded, and with it the scene, before the
  frame's character lists are submitted: the scene's premise (Unreal's RHI thread submits the base pass lists before
  it records the lighting) does not hold there. None of the notes say whether the scene's list was already submitted.
- Cost at the same spot, standing: 112.0-112.4 fps with ours against 127.7 with the game's (8.90 against 7.83 ms);
  our GPU work 1.24-1.25 ms a present (characters and props 0.79, the scene 0.20, the pass 0.25); later at a
  slightly different view 114.5-115.2 fps and 0.97-0.99 ms (characters 0.52). With frame generation 0.85 ms a
  present, 1.7 ms a game frame (characters 1.2: twice the builds, below).
- The characters and props a frame: about 391 skinned and 137 GPU scene draws; 380 sections refit, 106 kept, 6
  built. 43% of the draws (235,963 of 553,768 in a window) draw sections that the game's shadow passes never draw,
  so they cast nothing, yet each is skinned and refit every frame for the check. The shadow passes draw about 297
  times a frame; 1,322 sections cast.
- CPU: our callbacks 4.0-4.8 ms a frame with ours (45-71 us with the game's): list closes 3.3-3.9 ms, of which the
  capture's work under its lock 1.2-1.4 (the characters' and props' sections 1.2) and the rest, about 2.1 ms, the
  game's threads waiting for that lock (the callback's timer starts before it is taken); the character and prop
  draws 0.49-0.67, the sun's draw 0.07, presents 0.06.
- With frame generation the rebuild period, which counts presents, halves: 11,317-11,426 sections built a window
  (13.9 a game frame against 6.1), 375-1,359 waiting for the build budget.
- The user: "I wouldn't really call it flickering but it seems like sometimes the shadows come out of view like
  they turn off. I noticed it most when the shadow casting object is close to the bottom of my screen." That is a
  character or prop leaving the view: our characters and props come from the base pass, which draws only what is in
  view, so its shadow goes with it while the game's shadow passes still draw it. The environment keeps its casters
  out of view (a group is dropped only once the game has replaced it and it has been unseen for 120 frames).

## Session 16 (2026-11-15 13:27-13:48, stage 2 build 3, 7446ba3): characters out of view still lost

`captures/session16`: the check images and the log. The cruise ship's deck again: standing, then a spot where the
user saw a shadow at the bottom left of the screen pop out for stretches, M4 to the game's shadows and back, frame
generation on for about a minute and a half (the options menu on the way), quit. A clean exit.
- Our pass on every sun draw in every window, none skipped: 1,094-1,137 a window, 768-944 with frame generation.
- The check against the sun's scene: 99.2-99.4% of surface samples within 1% standing (216-256 character and prop
  instances in the scenes, 317-428 in the checks, which take the non-casters too), 96.8-97.9% loading in; in the
  menu and at moments in a busier place with frame generation 12.9-70.5%.
- Cost at the first spot, standing, no frame generation: 109.8-112.3 fps (session 15: 112.0-112.4); our GPU work
  0.99-1.08 ms a present (1.24); our callbacks 1.9-2.3 ms of CPU a frame (4.0-4.8), list closes 1.4-1.5 ms of it,
  0.74 under the capture's lock. A window: 2,500-2,600 sections built (6,800), about 156,000 refit and 69,000 kept.
- Build 3 (4) holds in game: at the same spot 2.27 sections built a game frame without frame generation (2,540 over
  1,118 sun draws) and 2.28 with it (2,013 over 881); session 15: 6.1 and 13.9.
- Build 3 (2) holds: no list late before its scene's list. Late after it: 2-10 instances at moments standing; in the
  busier place with frame generation 12-41 instances nearly every frame (44 notes, all without a base pass dispatch),
  props drawn again after the lighting, not yet known by which pass.
- The user: "right where I'm standing there is a shadow down at the bottom left of the screen that pops in and out.
  Guessing it depends on the movement of an NPC"; with the game's shadows (M4) it does not pop, and ours is gone "for
  a longer stretch".
- Why: the add-on knew a character's vertex shader by `PreviousBoneMatrices`, which only the base pass's binds (for
  its motion vectors). No character pipeline of the shadow passes was known, so their draws were never taken, and
  never counted either (an unknown pipeline's draws are passed over). The shadow draws taken were the props' alone,
  about 57 a frame of about 367 shadow depth draws; the characters still came from the base pass alone, as in
  session 15, so one out of view cast nothing. The sign was in the log: no character was ever taken twice in a frame,
  where offline every character in view is in both passes.
- In the three captures (`tools/rdc_shadow_draws.py`'s `draws.json`, Kalm's taken again with the colour targets
  counted): every skinned shadow draw binds `BoneMatrices` and no `PreviousBoneMatrices` (Kalm 183 draws in 8 vertex
  shaders, the market 373 in 11, the upper deck 183 in 8); every base pass one binds both; the depth prepass's (no
  colour target, never taken) bind `BoneMatrices` alone. The first stage 1 design keyed on `BoneMatrices`.
- The capture's offline tests could not see it: they take each draw from RenderDoc's reading of its bindings, never
  through the add-on's recognition of pipelines. Fixed with a test of that recognition on the captures' own shaders
  and input layouts (`docs/plan.md`, build 3b).

## Session 17 (2026-11-15 14:09-14:12, stage 2 build 3b, 86f2e71): characters out of view cast, at a cost

`captures/session17`: the check images and the log. Loaded in at the busier place on the deck where session 16
ended; the user looked at session 16's spot, then M4 to the game's shadows for about 20 seconds and back; quit. A
clean exit.
- The user: the shadow at the bottom left "now stays".
- Every shadow depth draw is a known character's or prop's ("no character's or prop's 0"; 262,204-636,066 a window),
  and characters are taken twice in a frame and kept once (213,193-293,531 a window, about 270-345 a frame: the
  cascades and the base pass draw the same ones, as offline). The scenes: 742-807 character and prop instances, 909
  sections kept (session 16 at its first spot: 216-256 and 232).
- The check: 98.8-99.5% of surface samples within 1% (1,017-1,315 character and prop instances), 1.1% loading in.
- Cost there, standing, no frame generation: 79.4-80.6 fps with ours against 93.7 with the game's (12.5 against 10.7
  ms a frame, so about 1.8 ms). Our GPU work 2.11 ms a present: characters and props 1.57, the scene 0.21, the sun's
  pass 0.32. Our callbacks 6.3-6.5 ms of CPU a frame against 0.1 with the game's: the draws 1.2-1.3 ms, list closes
  4.8-4.9 ms, of which 1.9 under the capture's lock and about 2.9 the game's threads waiting for it. So the frame
  waits on the GPU, ours included; the CPU is spread over the game's workers. 8,000-8,500 sections built a window
  (about 10 a frame), 465,000 refit, 68,000 kept.
- Late lists: 15 in one window loading in (1-46 instances, one present after the scene, no base pass dispatch).

## Session 18 (2026-11-15 15:34-15:40, stage 2 build 3 (5b), 1778408): the batch left most characters out

`captures/session18`: the check images and the log. The user: "A lot of the shadows are just missing now and some of
them are flickering"; then quit, a clean exit. Build 3b went back into the game at 15:44.
- One batch at the sun's draw a frame (0.99-1.00), no list processed in itself, no kept draw dropped, no late list;
  and 755,852-834,500 draws a window left out of the batch for their descriptors in another heap than the lighting
  list's: about 840 a frame, most of the frame's character and prop draws. The scenes: 184-217 character and prop
  instances (session 17: 742-807); the checks 87-91% within 1% (session 17: 98.8-99.5%).
- So the game draws with descriptors in more than one shader-visible CBV/SRV/UAV heap: most of its lists (the base
  pass's and the cascades') in other heaps than the lighting list's, and which ones changes from frame to frame (the
  flicker: a list in the lighting list's heap that frame is in its scene). (5b)'s design took the lighting list's heap
  for the game's one online heap; the offline fake game has one heap, so no test saw it.
- Reading another list's descriptors at the lighting is unsafe in principle too: Unreal hands an online heap's block
  (or a context's own heap) out again once the GPU is done with the lists that used it, which can be before the
  lighting list runs. Before (5b) every list read its draws' descriptors while it ran.
- The cost with about a fifth of the draws in: our GPU work 0.70 ms a present (characters and props 0.24, the scene
  0.21, the sun's pass 0.23-0.27); under the capture's lock 0.14-0.17 ms a present at the list closes (session 17:
  1.2-2.0) and 0.33 at the sun's draws (the batch 0.28); our callbacks 1.85 ms of CPU a frame; 90.7-91.2 fps with ours
  against 101-102 with the game's.

## Session 19 (2026-11-15 17:48-17:52, stage 2 build 3 (5b) staged, 00eb521): every character back, the cost unchanged

`captures/session19`: the check images and the log. Loaded in at session 17's place on the deck: about 40 s with
ours, M4 to the game's shadows for about 34 s and back, again for about 7 s, then a short walk (scenes of 47-1,306
character and prop instances) and quit; a clean exit, no error in the log.
- The user: "I didn't notice any popping shadows. Seemed to be working correctly."
- No draw left out unstaged; 874,560 draws a window staged at the closes (2.0 GB a window, about 2.5 MB a frame), the
  bone rows of all 928 character sections learned; one batch a frame at the sun's draw; 0-0.12 lists a frame
  processed in themselves (closed after their view's scene); one window with late lists (four, 49 instances, no base
  pass dispatch, a present after the scene, as in session 17).
- The scenes: 703-762 character and prop instances standing (session 17: 742-807; session 18: 184-217). The checks:
  98.2-99.2% of surface samples within 1% (1,154-1,364 character and prop instances).
- Cost there, standing, no frame generation: 77.6-82.6 fps with ours against 93.0 with the game's (about 1.8 ms a
  frame, as in session 17). Our GPU work 1.06-1.10 ms a present (characters and props 0.54, the scene 0.21, the sun's
  pass 0.30; session 17: 2.11, 1.57, 0.21, 0.32). Our callbacks 3.4-3.7 ms of CPU a frame (session 17: 6.3-6.5): the
  draws 1.24-1.38 ms, the sun's draw 0.82-0.96, the list closes 1.06-1.34; under the capture's lock 0.62-0.75 ms a
  present at the closes and 0.82-0.96 at the sun's draws (session 17: about 1.9 and 0.04).
- So our GPU work halved and our CPU fell by 40%, and the frame costs the same: what holds the frame with ours on is
  not our timed work. Session 17's reading (the frame waits on the GPU) came from the GPU time alone; FF7RebirthMods'
  perf run at the Costa bar (2026-11-08) had the GPU busy 77% of the frame. Next: where the frame goes, by
  FF7RebirthMods' `tools/perf_session.py --only 6 --profile-off` (PresentMon's GPU busy against the frame time, the
  game's CPU threads sampled with ours on and off).
- Of the staged draws, 298,639 a window (34%) are a character's second or third draw in its frame (the cascades and
  the base pass), which the batch leaves out.

## Session 20 (2026-11-15 19:22-19:27, a perf session with session 19's build): the game's RHI thread holds the frame

`captures/session20`: the log as it was after the run (`ReShade_after_perf.log`) and the check images. FF7RebirthMods'
`captures/perf/2026-11-15-deck-raytracing`: PresentMon, nvidia-smi, the CPU samples. Session 19's build and settings
(only `DumpFolder` moved), at session 17's place on the deck, standing, no frame generation, the game in front:
`tools/perf_session.py --only 6 --profile-off` (a ReShade screenshot; ours off and on twice, 10 s each, the first 2 s
of each left out; then the game's 16 busiest threads sampled 15 s with ours on and 15 s with ours off).
- Frame rate: ours 82.0-84.0 fps (frame 11.86-12.10 ms), the game's 91.6-94.5 (10.54-10.85 ms): 1.1-1.5 ms a frame.
  With ours switched off (M4) our callbacks take 0.1 ms of CPU a frame and our GPU 0.01 ms, so the switch compares
  the whole cost. Present mode: Hardware Composed: Independent Flip throughout (4,618 presents).
- The GPU does not hold the frame: busy 77-78% of it with ours, 75-77% with the game's (`MsGPUBusy` 9.26-9.31 ms
  against 8.14-8.16: 1.12-1.17 ms more, our timed GPU work 1.06 plus about 0.1, so the lists' end barriers
  (`ReturnToCommon`) cost little or nothing). It idles 2.6-2.9 ms inside each frame (`MsGPUWait`) and starts each
  frame 0.95 ms later with ours (`MsGPULatency` 4.43-4.49 ms against 3.45-3.53): it waits for work.
- The CPU: the RHI thread is the busiest (77-79%); the render thread 50% with ours against 66% with the game's (it
  waits for the RHI thread), the task threads 21-28%. The waits are the game's own (`WaitForSingleObjectEx`): our lock
  is 0.2% of the RHI thread's samples and 0.5-1.1% of the translate workers' (plus 1-1.5% spinning in `_Mtx_lock`).
- Our code on the RHI thread: 13.2% of its samples with ours on (about 1.2 ms a frame), 2.3% off. Names and lines from
  00eb521 relinked with `/MAP` (its code identical to the installed build's) and built again with `/Z7` (every
  function's instructions at the same offsets): the batch at the sun's draw (`AtSunDraw` → `RecordKeptDraws` →
  `RecordDraws`) 8.1% (about 0.75 ms; the log's "the sun's draw" 0.85-1.0 ms a frame), of it:
  - the BLAS builds and refits, one `BuildRaytracingAccelerationStructure` a section: 2.3%;
  - the geometry passes (`RecordGeometry`: a dispatch a section with its constants and four root views): 1.4%;
  - the instance passes (`RecordCharacterInstance`, `RecordPropInstances`, a dispatch an item): 1.15%;
  - the bookkeeping, about 2.4%: `sections_[key]` 0.6%, the prebuild sizes' map 0.4%, the items' two vectors each
    (`BlasInputs`, the heap) 0.5%, a new occurrence table a frame 0.4%, the taken set 0.25%.
  `AtPresent` 0.9%. On the translate workers 3-5% of each one's samples: the draws' `RecordDraw` 1-2%, the closes'
  `AtClose` 1.2-1.9% (the staging dispatches 0.3-0.9%), the lock 1-1.5%.
- The batch a frame (the log, per batch): about 1,020 records, 336 of them a character's repeat, then about 574
  refits, 101 props kept and 9 builds; each section gets its geometry dispatch, its BLAS call and its instance
  dispatch with their root arguments, about 2,000 commands a frame, all on the game's RHI thread.
- So the frame is held by the game's RHI thread (the GPU waits on its submissions). The batch adds about 0.8 ms to it
  directly; the RHI thread also waits about 0.5 ms longer a frame, on the game's own events (likely the translate
  tasks, which run our draws' and closes' work). Our 1.1 ms of GPU work is not on the frame's path here (it would be
  where the game is GPU-bound). Stage 2's cost line (at most 1.5 ms at 4K with DLSS Performance) is met at this busy
  place, at its edge.
- A fault before the run (19:23:59-19:24:19, while the user went to the chat window and back): our sun's pass took
  2.47 and 3.64 ms a present (0.31 otherwise), 65-70 fps; that window's check (`check_7`) found ours nearer at every
  sample, the sky included (our distances' median 18.5 cm against the game's 15.9 m): its image is a fan of huge
  slivers converging on a point, triangles in our scene that the game does not have. The window before it had 36
  lists processed in themselves (0-0.12 a frame otherwise) and four late lists of frame 7177 (no base pass dispatch:
  the game drew no world that frame); the run's screenshot at 19:24:12 shows the ordinary view; gone by the first
  measured segment (`check_8` 98.2%). Which instances: not known yet (the check records distances only).

## Session 21 (2026-11-15 20:37-20:44, build 3 (5c) with (7), a5e4e5b): the batch halved on the RHI thread

`captures/session21`: the log, the check images, the build's add-on and PDB. FF7RebirthMods'
`captures/perf/2026-11-15-deck-raytracing-5c`. Loaded in, at session 17's place on the deck the perf run as session
20's, then three switches to another window and back (about 10 s each), then quit; a clean exit.
- The user: "the shadows didn't look different".
- Frame rate (standing, no frame generation): ours 90.1-94.5 fps (10.57-11.06 ms), the game's 109.8-110.6 (9.00-9.04
  ms): 1.6-1.8 ms a frame. The game's own frame was much lighter than in session 20 (9.0 ms against 10.7, the GPU busy
  86% of it against 75-77%), so the two sessions' frame rates do not compare: here our ~1.0 ms of GPU work weighs more.
- Our CPU on the game's RHI thread (FF7RebirthMods' `tools/cpu_symbols.py` with the build's PDB): 9.5% of its samples
  (session 20: 13.2%), the batch at the sun's draw 3.9% (8.1%): its BLAS calls 1.9%, its geometry passes 0.6%, its
  instance pass next to nothing. The log, standing: the sun's draw 510-560 us a frame (850-1,000) for about 612
  sections (684): about 0.85 us a section (1.3); the closes 1.06-1.24 ms (0.94-1.08: the slots' placement); our GPU
  0.99-1.01 ms a present (the characters and props 0.47, the scene 0.21, the pass 0.32).
- Guards: none tripped in any window; no check named one; the checks 96-98.6%.
- The spike again in the first minute: 20:38:14-20:38:24, as the deck streamed in after the load (12 new groups,
  19-20 rebuilds a window, 251-487 prefabs rebuilt, 142 lists processed in themselves, fewer character draws), our
  sun's pass averaged 2.74 ms a present (0.32 otherwise); that window's check (`check_4`, the camera looking down at
  the deck, as after a load) found nothing wrong (within 1% everywhere). Session 20's came in its first minute too.
  The three window switches later (about 20:42:50-20:43:20): 73-84 fps and our GPU 1.1-1.3 ms for a while, no spike,
  no guard, the checks as before: losing focus alone is not the trigger.
- Open: whether the spike is a few very slow frames or all of them (the log has window averages only), and whether
  session 20's slivers were the environment's. Its instance pass (`group_instances.hlsl`) makes the rotation from the
  copied control point's quaternion without normalizing it: a garbage one, from a copy caught as the group streams,
  makes a scaled and sheared instance, slivers that build 3 (7)'s guards (characters and props only) do not see.

## Session 22 (2026-11-15 21:03-21:06, build 3 (7b), 360806a): no spike, the deck never streamed further

`captures/session22`: the log, the check images, the build's add-on and PDB. Loaded in on the deck, stood still about
two minutes, then the same save loaded again from the menu (21:05:40-21:05:49) and another minute; quit at 21:06:55.
- No spike: the sun's pass, timed every present (864-1,246 a window), had a median of 0.19-0.21 ms and never took more
  than 0.37 ms; no pass over 1 ms. No guard tripped, the environment's control points included.
- The deck never streamed past its first wave: from the first window in the world to the end 13 groups (7 in use, 6
  building, none of them rebuilds) and 0.71 M triangles; no rebuild started; about 425 character and prop instances in
  the checks; the game at its 119.88 fps limit. Session 21's spike came with the second wave (12 new groups, 14 in
  use, 1.07 M triangles, 104 skinned pipelines against 55, 873 character and prop instances), which came as the party
  went from the load spot to session 17's place: here it stayed where the save loads.
- The checks 96.0-96.2% within 1% but one: `check_15` (21:05:54), the frame after the reload, in which the game drew
  the party in front of a flat backdrop without the environment (its depth: the characters and one uniform distance);
  ours had the deck's arches there, nearer on 57% of the samples, and the log named them (groups 96198eafb328e925 and
  a1e65b08ed4cdc84). A transition frame of the game's; the next check was as before.
- Session 21's spike window read again: the sun's pass averaged 2.74 ms in the second window of the streaming wave
  (20:38:14-20:38:24), with 20 rebuilds started, 487 prefabs rebuilt and 585 meshes cut anew (286 of them coarser:
  mips evicted); the window before had 19 rebuilds and 0.27 ms. What the decode does there: the cut comes from our
  copy of the group's resident mips, the decode reads the game's mesh pool some frames later, and nothing checks that
  the pool still holds what the cut chose. Build 3 (7c) checks it.
- On Kalm, every vertex of the cut's meshlets lies within 1.28 radii of its meshlet's culling sphere (CullData +0,
  mesh space; 1.9 M vertex uses) and within 1.17 radii of its mesh's bounding sphere (MeshInfo +32).

## Session 23 (2026-11-15 21:51-21:54, build 3 (7c), 5984331): stale decodes caught as the deck streamed, no spike

`captures/session23`: the log, the check images, the build's add-on and PDB. Loaded in on the deck (in the world at
21:51:39), walked around the deck for about two minutes, stood still, quit at 21:54:34.
- The walk brought the deck's streaming, heavier than session 21's: 12-21 groups (up to 13 new and 15 dropped a
  window), 15-28 rebuilds a window, up to 698 meshes cut finer and 650 coarser and 952 prefabs rebuilt a window.
- Stale decodes: 8 rebuilds' decodes dropped in six windows (21:52:09-21:53:09), 91,051 triangles of meshlets not what
  their cut and sizes saw: group 34d27b8aa029f20f three times (13,397, 1,822 and 2,470), 59f12968daa5a21b (3,327),
  5df071ceb4e3eff7 (452), 683197498cb8b5a5 (4,084), 96198eafb328e925 (20,981), a1e65b08ed4cdc84 (44,518). All were
  rebuilds, so the generations in use stayed; from 21:53:29 no group waited for a rebuild and none was building one:
  every dropped rebuild was redone or its group left. No decode was taken without its counters.
- No spike: the sun's pass, timed every present (883-1,246 a window), took at most 1.03 ms in the whole session (one
  pass over 1 ms); window medians 0.15-0.34 ms while walking and 0.44-0.49 ms standing at the end (an open part of
  the deck, 31% sky). Session 21's spike window averaged 2.74 ms a present.
- The checks 96.0-100% within 1% while walking (`check_10`, from a window with three drops: the bar, no sliver, the
  masked foliage farther as usual) and 98.4-98.5% standing (`check_15`).
- Frame rate 88-107 fps while walking, about 107 standing (no frame generation; the game's limit 119.88).
- So: as the deck streams, the game's mesh pool changes between our cut and our decode, and before build 3 (7c)
  those decodes went into BLASes, where they stayed until the group's next rebuild. That is the source of sessions 20
  and 21's spikes (and, by the same mechanism, session 20's slivers) as far as one session shows: the same streaming
  with the stale decodes dropped kept the sun's pass at its usual cost.

## Session 24 (2026-11-15 22:38-22:41, build 3 (5f) and (5d), e8b2e46): characters built anew every frame, flicker

`captures/session24`: the log, the check images, the build's add-on and PDB. Loaded in on the deck for a perf run;
before it the user saw "a lot of shadow flickering", so the game was quit and session 23's build (5984331) put back.
- The log at the deck, a 10 s window: characters built 11,687 times and refit 1,783 (one BLAS a character, so built
  nearly every frame), 2,659-2,681 kept and 3,064-3,292 dropped; sections dropped 225,593-232,567 (about every
  character section every frame) and 32,246 kept (68 M triangles, BLASes 417 MB); waiting for the build budget 844-886.
- Why: (5d) keyed a character by its Primitive buffer's address, which the game changes every frame (a uniform buffer
  of the frame's: an address is another character's the next frame). Every character was new every frame, built anew
  with the budget leaving many out (the flicker), its sections new too (the soup and BLAS memory filling up). The
  offline tests' Primitive buffers never moved.
- Fixed: a character's key is its mesh sections and its occurrence among the frame's characters with the same
  sections, as a section's own key counts its occurrences. The manager test now moves the Primitive buffers every
  frame through a pool (each buffer another character's the next frame): before the fix 593 builds and 25 refits in
  30 frames and the check changed (78 character and prop instances against 137); after it 30 builds (the rebuild
  period's) and 1,740 refits, nothing dropped, the check as before.

## Session 25 (2026-11-15 22:48-22:54, build 3 (5f) and (5d) fixed, 30e3ef3): the deck's cost with one BLAS a character

`captures/session25`: the check images, the build's add-on and PDB (its log was not kept: the next game start
wrote ReShade.log anew; the numbers below are from it as it was). FF7RebirthMods'
`captures/perf/2026-11-15-deck-raytracing-5d`. At session 17's place on the deck the perf run as session 21's
(`perf_session.py --only 6 --profile-off`). No flicker.
- The deck was busier than in session 21: 1,640 skinned draws a frame (124 pipelines; session 21: 1,295 and 104),
  the game's own frame 10.1 ms (9.0).
- Frame rate (standing, no frame generation): ours 84.4-86.4 fps (11.51-11.81 ms), the game's 98.1-98.8 (10.11-10.14
  ms): 1.39-1.56 ms a frame (session 21: 1.6-1.8 with fewer characters); its GPU busy 1.19-1.22 ms more.
- The characters: 429-430 in a BLAS each, about 380 refit and 6 built a frame for about 634 sections (1.64 a
  character); the sections' BLAS calls a frame down from about 634 to about 386. Our GPU work 1.09 ms a present (the
  characters and props 0.54, the scene 0.21, the pass 0.34).
- On the RHI thread (`cpu_symbols.py` with the build's PDB) our add-on is 10.4% of its samples (session 21: 9.5%): the
  batch 3.83% (4.20), its BLAS calls 1.58% (1.89); but the present 1.32% (0.73): `DropSections` 0.50% (it walks every
  section and now every character each present), the allocators' `Tick` 0.36%; malloc and free still 0.81%.
- Next for the cost: the present's work (the unseen sections and characters swept once in a while, not every
  present), then (5g) for the GPU.

## Session 26 (2026-11-15 23:18-23:31, build 3 (5g), 2b19887): the deck under 1.5 ms; (5g) flickers and is removed

`captures/session26` (the log, the check images, the build's add-on and PDB) and `captures/session26b` (the same
build with `FarCharacterCm=0`: its log and check images); FF7RebirthMods' `captures/perf/2026-11-15-deck-raytracing-5g`
and `...-5g-off`. At session 17's place on the deck, the perf run as session 25's (`perf_session.py --only 6
--profile-off`), twice.
- With (5g): about 396 characters taken a frame (476-500 in a BLAS each; session 25: 429-430), the game's own frame
  11.26-11.38 ms (session 25: 10.11-10.14). Ours 79.3-81.9 fps (12.16-12.51 ms), the game's 87.3-88.3: 1.07-1.12 ms
  a frame (session 25: 1.39-1.56), GPU busy 1.17-1.18 ms more. Each 10 s about 186,000 character refits, 131,000 kept
  (far ones on one frame in two: about 82% of the characters were past 20 m) and 5,000 builds. Our GPU work 1.04 ms
  a present: the characters and props 0.48 (session 25: 0.54), the scene 0.21, the pass 0.33. The check 98.7% within
  1%, no guard.
- The user: "a few further away shadows on characters are flickering", with ours only ("not the base shadows"). The
  game shades this frame's pose, and a far character's kept BLAS holds the last frame's on every other frame, so its
  shadows, those on itself most of all, change at half the frame rate.
- Session 26b, the same build with `FarCharacterCm=0` (every character refit every frame): "It's fixed now". About
  318 characters a frame then (fewer on the deck than in the first run): ours 81.2-83.0 fps, the game's 88.4-89.4:
  0.78-0.97 ms a frame, GPU busy 1.14-1.15 ms more; our GPU work 1.02 ms a present (the characters and props 0.485,
  the scene 0.21, the pass 0.32).
- So per character taken (5g) cut the characters' GPU time by about a fifth (1.21 against 1.53 us), about 0.12 ms at
  the busier crowd, which leaves ours at about 1.0-1.1 ms a frame there without it. (5g) removed; the cost check of
  stage 2 passes at the deck. Most of the gain since session 25 is the present's work (bbc9866).
- On the RHI thread in session 26b (`cpu_symbols.py`, the build's PDB) our add-on is 6.2% of its samples (session
  25: 10.4%): the batch 3.53% (3.83), its BLAS calls 1.67% (1.58), the present 0.45-0.49% (1.32).

## Session 27 (2026-11-20 18:08-18:20, build 016fb1d): two of the spots, then the first GPU fault

Only the cruise ship can be reached from the user's saves, so stage 2's three spots are on it (docs/plan.md). The
noise runs are FF7RebirthMods' `captures/noise/2026-11-20-raytracing-*` (`noise_session.py --only raytracing --rounds
2`), compared by `tools/shadow_ab.py`; our check images and the log in `captures/session27`.
- The deck by the trees, at sunset (a low sun): the flicker only with ours 0.00085 and 0.00040 against an A/A floor
  of 0.00187; its tiles above the floor are people who walked between the states. Ours against the game's: brighter
  by more than 0.05 PQ on 4.6% of the pixels against the run's own scatter 5.7%, median |difference| 0.0009 PQ against
  0.0010: the same picture but where people moved. Ours is sharper (the rope coil's grooves, the planks' edges, the
  deck chairs' slats); no leak, no acne. The palms' shadows were out of view at that sun.
- The Hold, a bar inside the ship: the flicker only with ours 0.00016 and 0.00012 against a floor of 0.00031. The
  sun reaches nothing there: ours and the game's the same away from people (brighter on 1.5% against a scatter of
  1.3%, all on people moving; the shadow at Cloud's feet is a local light's): no sunlight through the decks above.
- Walking down the stairs onto the busy main deck (18:19:54) the game stopped: DXGI_ERROR_DEVICE_HUNG, and the driver
  logged MMU faults on warps of many SMs at once ("Graphics SM Warp Exception ... MMU Fault", "Multiple Warp
  Errors"): shader code reading memory that is not there. The first device removal in 27 sessions. Our last window
  (`captures/session27/ReShade_crash.log`): 553 characters in a BLAS each, groups new and dropped and rebuilt, 72 copy
  requests, the check 98.6% within 1%, no guard. A dispatch reading a freed buffer through a root view gives the
  driver's very same log (`tests/gpu_crash_test.cpp`). Build 3 (8) for it: a GPU crash report, the alpha test's reads
  checked, our frees read through (docs/plan.md).
- Session 27b, build 3 (8) (677a37f, `GpuCrashReport=1`; `captures/session27b`): the device line read "GPU crash
  report on" (DRED on at ReShade's create_device, before the game's device). At the top of the stairs down to the
  main deck, under a roof's edge: the flicker only with ours 0.00031 and 0.00077 against a floor of 0.00101; the
  tiles above it are Cloud, whose idle fidget moved his whole outline in two of the three states with ours (wide
  bands round his silhouette, none in the game's states). Ours against the game's: brighter on 3.2% against the
  scatter's 3.7%, median |difference| 0.0010 against 0.0011. The palms cast their fronds and leaflets on the deck,
  light between them (the game's a soft blob); the railing and the deck chairs sharp shadows with light through their
  gaps; the roof's edge a sharp line across the stairs. No leak, no acne. No fault in this run. The raw frames of the
  three runs were deleted after the crops (15.9 GB).

## Session 28 (2026-11-21 06:02-06:14, stage 3 build 1, c8657a9): our AO in game; the game's ambient light is baked

Our AO in the game's AO texture (docs/plan.md, stage 3) with NPC Motion e0864bd (Ray Reconstruction model by the card:
"preset F asked (Auto: NVIDIA GeForce RTX 5070 Ti, RTX 50 series, FP8 in hardware)"). Noise runs in FF7RebirthMods'
`captures/noise/2026-11-21-ao-*` (`--only ao --rounds 2`), cost runs in its `captures/perf/2026-11-21-*-ao` (`--only 7`).
- The log's first window: the game's AO resolves 1,088, first readers after them 1,029, our passes 1,029, none
  skipped; pipelines: one resolve, three readers, every layout understood. (59 resolves had no reader after them in
  their list: not looked into yet.)
- The deck by the trees (sunset): the flicker only with ours 0.00016 against an A/A floor of 0.00037 (the game's AO
  state had more, 0.00072). Ours against the game's: brighter on 2.2% against the scatter's 2.0%, darker on 2.1%
  against 2.2%, median |difference| 0.0040 PQ against 0.0003: the shaded deck a little lighter (the game's AO is about
  0.13 lower everywhere). Cost 0.45 ms a frame (GPU busy -0.50 ms with ours off), 85.8 fps. The user, switching by
  Insert: "more shading where there should be and less shading where there shouldn't be".
- The Hold: the flicker only with ours 0.00009 against a floor of 0.00048. Ours darker than the game's by over 0.05
  PQ on 12.4% of the pixels against the scatter's 1.4%: the ceiling's beams and the wall and shelves behind the bar.
  Cost 0.55-0.65 ms a frame (GPU busy -0.9 ms), 62 fps.
- Frame pacing (the user saw VRR flicker): no frame over 1.5x the median at either spot; the interval changes by
  1.1 ms (deck) and 1.7 ms (The Hold) from frame to frame on average, the same with our AO off; present mode "Hardware
  Composed: Independent Flip" as in every run since 2026-11-15, the driver "G-SYNC active". Frame generation is off
  (one present per rendered frame: 62 a second in The Hold), so the panel refreshes at 52-76 Hz there, where an OLED's
  VRR flicker shows most; the user's frame generation setting, not ours.
- Why ours is darker inside, from the ambient composite's shader (Kalm 14568): its ambient diffuse is (the
  `AmbiguousLightB` texture + the probe light) x the AO (combined with the material's) x a multi-bounce factor from
  the albedo (Jimenez's polynomial, at least 1); its reflections x a specular occlusion made from the same AO (Lagarde's
  `saturate(pow(NoV + ao, exp2(-16 roughness - 1)) - 1 + ao)`). `AmbiguousLightA/B` are a 1x1 placeholder in Kalm. The
  probe light is the game's precomputed light environments (SampleGI 14538 writes it per pixel into
  `EnvironmentIrradianceA/B`; the composite blends its own probe evaluation with them by their luminances): 8 probes
  round each pixel, each weighted by a Chebyshev test against its distance cubemap (moments x 100 cm: DDGI's probe
  visibility) and by tests against occluder triangles, so no probe behind a wall lights a room. So a probe in The Hold
  holds The Hold's baked light, its walls and ceiling already in it, and our 500 cm AO counts the enclosure again;
  the game's screen-space AO leaves flat walls and ceilings alone. The user: replace the bake with real-time GI rather
  than fit the AO around it (docs/plan.md, stage 5).

## Session 29 (2026-11-21 08:06-08:08, stage 4, f3f4c87): the albedo in game; a round claimed in one dispatch

Installed at the user's OK (the stage 3 build and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session29`;
the ini with `AlbedoTiles` and `AlbedoSections` 4096). The log names the build "1766ddb+": it was built just before
f3f4c87 was committed, from the same sources (from now on the build comes after the commit). Two and a half minutes
in a busy spot, a clean exit, no error and no GPU fault (`captures\session29\ReShade.log`).
- The environment's albedo barely came in: 151 materials over the run, of up to 17 groups the base pass's surveys
  found, and most windows' rounds claimed nothing (e.g. 56 rounds, 0 claimed). The cause, in `game_survey.hlsl`: a
  round's request was marked done by the first dispatch of the list that drew its group (its status word), and every
  later dispatch skipped it; a group's meshes are drawn by several of the base pass's dispatches, each with only some
  of its materials, so a round only ever claimed the first dispatch's, and once those were in, every round claimed
  nothing and waited 120 frames. The masked prepass's masks run the same way and had the same limit (it may be why
  some foliage stayed solid in session 13). Kalm's offline test had one dispatch, so it could not show it.
- Fixed for both: a round runs in every dispatch that draws its group; each claims its own materials into the
  round's list and copies them (with its own tables: a dispatch's elements and textures are its own), and the list's
  header counts the claims copied so far, which each dispatch's finish moves on. The offline tests now draw the
  masked prepass and the albedo capture as two dispatches (`FakeGame::SplitBatches`); without the fix the masked
  scene test holds 5 of its 6 masks, the albedo test 12 of its 18 materials (the second dispatch draws 6 alone, its
  first an eighth of the batch); with it, all.
- The sections' albedo worked as built: every section had its record and slot (none without room), and 63-87 scenes
  sampled a second. Walking through a busy spot the sections churn (built 4,000-10,000, dropped 1,100-4,400 every
  10 s; up to 2,862 kept, 8.1 M triangles), and up to 2,855 of the 4,096 slots were in use at once: the pool's
  default is 16,384 now (32 bytes a slot, 512 KB).
- Cost: our GPU time 1.8-2.4 ms a present (characters and props 0.4-1.0, scenes 0.22, the sun's pass 0.12-0.46, the
  AO's 0.54-0.99), in the range of session 28's 1.2-2.6 ms at its spots; the scene's build at 0.22 ms as before, with
  the sections' reset and blend in it.

## Session 30 (2026-11-21 08:19-08:26, stage 4 with session 29's fix, 71653f8): rounds tied to one list; glass

Installed at the user's OK (f3f4c87 and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session30`; the ini
with `AlbedoSections` 16384). Five minutes on the cruise ship's deck by the Midship Market, a clean exit, no error and
no GPU fault (`captures\session30`: the log, two screenshots and crops of them).
- The environment's capture still claimed little once the first minute had passed: about 180 albedo tiles and 140
  masks over the run, and from 08:22:51 to the end 84-93 albedo rounds a window, one of them all told claiming (masks
  58-72 a window, two claiming).
  The cause: the game records the base pass in eight parallel command lists ("Which lists draw what" above), and a
  round was planned whole in the first list to close with dispatches of its pass (every due group, 4 a close), so a
  group drawn by another list never had a round where it is drawn; a round that claimed nothing waited 120 frames and
  went to the first list again. Session 29's fix (every dispatch of the round's list claims its own) holds within a
  list only.
- Fixed for both captures: a group's round goes to the list that closes `target`-th in its frame among those with
  dispatches of its pass (modulo the lists the last frame had); after a round that claimed, the same list again in 10
  frames; after one that claimed nothing, the next list in the next frame, until 16 in a row claimed nothing (twice
  round eight lists), then 120 frames. A round's list now records whether a dispatch of it found the group, counted in
  the log ("in a list that drew their group"). Unclaimed pool slots and the round's list go back at its readback (the
  GPU is done with them) instead of after a quarantine: with rounds in quick succession the quarantine held 512
  tiles. Offline: the albedo test draws its two dispatches in two lists (`FakeFrames::split_list`), the masked scene
  test both ways (`masked_scene_lists`); without the fix 12 of 18 materials and 5 of 6 masks, with it all.
- Seven groups stayed "building" (first builds, not rebuilds) from 08:21:21 to the end, beside 14 in use; the log did
  not say what they waited for. By design a group waits while the passes it needs do not come (out of view), so
  these may be scenery the main view never draws (culled, or only in a shadow view). A new line, logged while any wait,
  counts generations in one stage longer than `StuckFrames` by what they wait for (a chain pass's copies, and of
  those, passes that never found the group; the base pass; BLAS builds) and gives the first in detail.
- Memory while walking onto the deck: the triangle soup at 250-256 of its 255 MB and BLAS memory at 464 of 512 MB
  (08:21:21-08:22:31), allocations without room 440-1,710 a window until 08:23:01 (streaming's rebuilds and new groups
  waiting), and the masks' rounds not planned for want of slots up to 1,196 a window (632-811 of 1,024 in use). The
  ini now has `SoupMB` 512, `BlasMB` 1024 (the code's defaults) and `MaskSlots` 2048 (+800 MB of video memory; the
  game used 8.4 of 15.2 GB in capture session 1). Settled, the soup held 108-167 MB.
- Cost on the deck: our GPU time 2.0-2.3 ms a present (characters and props 0.96-1.02, the AO's 0.49-0.70, the
  sun's pass 0.18-0.36, scenes 0.22; the capture's surveys and decodes 0.014). The capture's CPU time under its lock
  1.7-1.8 ms a present (light draws 1.0-1.1 ms, closes 0.62-0.71 ms), mostly the characters' and props' sections
  (742,479 draws staged at the closes in one 10 s window, 1.9 GB).
- The user: from afar the big windows of the ship's superstructure looked "like it's using the old shadows", and a
  few steps closer ours came on; at the far spot M4 (Delete) made no difference. The screenshots (both with ours on)
  show it: the wall beside the window has our sharp strut shadows, while on the glass the same sunlit band is a soft
  smear; nearer, the band on the glass is sharp and lines up with the wall's. The glass is translucent: drawn after
  the depth (as check 18's shop windows, above), lit in the translucency pass from the game's own shadow maps, which
  our pass (the opaque surfaces' `LightAttenuation`) never reaches. Whether the sharp band nearer is ours (the room
  behind the glass, seen through it) or the game's finest cascade is open: M4 near the window tells. The sun's
  distance fade is not it (`DistanceFadeMAD` 10,000 and -1.8e9 in Kalm: no fade nearer than 1.8 km; the shader fades
  `.x * .z` toward 1 and reads G-buffer E as a normal, not as precomputed shadowing).

## Session 31 (2026-11-21 08:59-09:02, stage 4 with session 30's fix, d12d28b): rounds reach every list; groups without the LOD hierarchy

Installed at the user's OK (71653f8 and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session31`; the ini
with `SoupMB` 512, `BlasMB` 1024, `MaskSlots` 2048). Three minutes on the cruise ship's deck, a clean exit, no error or
GPU fault (`captures\session31\ReShade.log`; `tools/session_table.py` now prints the rounds' and waiting groups' columns).
- The rounds reach the lists: while the deck streamed in, 195-349 albedo rounds a window found their group (of 569-1,227)
  and 13-46 claimed, 365 tiles in one window (session 30's best: 122); masks the same (up to 456 found, 29 claimed, 84
  captured). Once everything in view was captured, rounds found their groups and claimed nothing, as they should.
- No allocation without room all session; the soup peaked at 305 MB (session 30's 255 MB pool was too small) and BLAS
  memory at 549 of 1,024 MB. Our GPU time 2.1-2.4 ms a present, as session 30.
- The glass: at a big window up close, M4 (Delete) changed nothing on the glass itself (the log shows the switches,
  09:01:12-09:01:20): the game lights the glass from its own shadow maps at every distance (stage 6, docs/plan.md).
- The new line named the waiting groups: from the first window, groups found by the culling, meshlet and base passes
  but never by the LOD pass, waiting for its copy for minutes (2d3f5df62f1691b8: 10,345 frames); at the end 8 waited,
  4 for the LOD pass's copy, 1 for the meshlet pass's (never found there), 4 for the base pass.
- Why, from the cruise ship's capture 7739 (`tools/rdc_env_passes.py`: every environment pass shader with its
  declarations and events, `captures/envpasses_f7739`; dumps in `captures/culling_f7739` and `captures/flatchain_f7739`):
  the culling pass (shader 1634) branches on the prefab's PrimitiveInfo +12 bit 1. With it, the mesh goes to the LOD
  pass as before (`BatchedLODNodesUAV`). Without it the mesh is flat: the culling pass writes its whole run of meshlets
  straight to the meshlet pass's nodes (`BatchedMeshletNodesUAV`, in chunks of 64: `{0x80000000 | material << 16 |
  control point & 0xFFFF, group << 24 | control point, first | count << 24, 0}`, first and count from MeshInfo +4 and
  +8), and the meshlet pass takes an entry as the meshlet itself when node bit 30 is clear (else through
  `MeshletGroupIndices`). Those meshlets' CullData error is -1, so its LOD test passes them all. Whole groups are made of
  such prefabs (1634's two groups, 3 and 7 prefabs; 1985's group 2d3f5df62f1691b8, 14 prefabs, 74 meshlets, the one the
  log named), their meshes one mip each; the LOD pass never sees them, and the game reads no `CurrentMeshMipIndices` or
  `MeshletGroupIndices` for them (RenderDoc lists no such descriptors).
- Fixed: the cut takes a flat mesh's whole run (`capture_cut.hlsl` reads the prefabs' records; root kFlatRoot, limit
  0), and a group whose prefabs are known to have no LOD hierarchy no longer waits for the LOD pass's copy
  (`Manager::CopiesDone`). Offline: `cut_flat` (the cut on 1634's two flat groups, 10 meshes, 43 meshlets; without the
  prefabs' records the cut takes none) and `flat_group` (group 2d3f5df62f1691b8 made a fake game with no LOD pass,
  `tools/export_survey_reference.py` with "-": built after 14 frames, every copy bit for bit, 14 meshes cut flat, 2,984
  triangles decoded as the CPU decodes them with the game's UVs, each prefab its BLAS; with the old rule it is never
  built and the log names it waiting). The manager test's CPU reference moved to `tests/group_reference.hpp` for both.
- Still open from the waiting groups: the 4 waiting for the base pass are likely scenery only the shadow views draw: the
  capture shows the environment's shadow depth passes (mesh shaders 11010, 11270, 11400, `ShadowDepthPass`) binding the
  same meshlet, index and position arrays our decode reads at the base pass, so such groups could be decoded there
  (scenery out of view casting into it). And the one never found by the meshlet pass is not explained yet.
- Measured after (docs/plan.md, "The environment's casters out of view"): of the meshlets the shadow passes draw,
  groups no base pass draws hold 6.0% in Kalm (one group, 77104: 7,597 meshlets, drawn by the deforming shadow
  variant) and 0.4% on the ship; groups only the shadow views' own chains know, 3 meshlets in either. The deforming
  variant moves vertices by `View_EnvironmentTime` where `DeformContextIndices` is not -1 (wind): `PositionsSRVs` is
  the rest pose. The shadow mesh passes' batches name the element itself (entries 0-3 with
  `MassiveEnvironmentCounts` (6, 4, ...)), their counts at `$Globals` +432, the groups' origins at the culling groups'
  +4096. Decoded there since 2026-11-21.
- Also seen in the capture: compute passes with the LOD pass's names over `View_PrimitiveSceneData` and
  `PrimitiveIdsBufferSRV` (2857, 12368, 15139: `VisibleMeshletIndicesUAV`), the "7 pipelines with an environment
  pass's names but other declarations" of the log: meshlet-LOD meshes of the engine's own primitives, not the
  environment's groups. Whether their draws reach our scene is open.

## Session 32 (2026-11-21 09:54-09:56, 5b2c79a): the shadow mesh passes in game; origins and cost

Installed at the user's OK (d12d28b and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session32`). Two
minutes on the deck, a clean exit, no error or fault (`captures\session32\ReShade.log`).
- The flat groups were built (no group waited for the LOD pass's copy), and the shadow mesh passes were surveyed and
  decoded: twice a group was built UV-less and, found by a pass with UVs, rebuilt once (the log's "rebuilt for their
  UVs 2", then 0 UV-less in use). Left waiting at the end: one group the culling pass alone found (its meshlet copy
  never came) and two whose size waits for a pass that draws them (none did: not drawn anywhere then).
- Three things to fix, found in the log: (1) at the load spot the shadow surveys made five groups the main view's
  chain did not know (found by culling, LOD, meshlet and base passes: 0 0 0 0), which waited for copies until the
  player moved and the main chain found them; (2) two groups were made with their origin at 0 0 0 (09:55:42; never in
  sessions 20-31's 400 new groups): a shadow view's culling groups' origin, not the main view's (the captures' cascades
  give the main pass's, so another kind of shadow view, a local light's perhaps); (3) the base pass and shadow mesh
  surveys cost 0.16-0.23 ms a present against session 31's 0.05-0.10: shadow passes were surveyed whenever any size or
  decode waited (6-9 dispatches a frame while streaming).
- Fixed (docs/plan.md, "The environment's casters out of view", round 2): the origin comes from the main view's
  passes alone, the base pass's rendering groups or now the culling pass's culling groups (+4096; the same origins as
  the base pass's for all 33 groups both hold in captures 7739 and 8775); a shadow survey makes no group;
  a shadow pass gets a size or decode only after 30 frames without a base pass (kShadowAfterFrames) and is surveyed
  for them until twice StuckFrames, then only at the surveys of every dispatch. The Capture line counts the decodes
  done at shadow passes.

## Session 33 (2026-11-21 10:12-10:17, 02cf3d6): origins right; the shadow surveys' cost; the chairs' legs

Installed at the user's OK (5b2c79a and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session33`).
Four minutes standing at the deck's start, then a short walk, a clean exit, no error or fault
(`captures\session33`: the log, three screenshots, crops).
- No group at 0 0 0 (27 new groups), none made by a shadow survey; the shadow passes decoded (3 and 4 in the two
  walking windows) and one group was rebuilt for its UVs. Standing still, no shadow pass was surveyed at all.
- But walking, the shadow passes were surveyed 5,000-7,000 times in 10 s, more than in session 32, and the base and
  shadow surveys took 0.22-0.26 ms a present: while the world streams, some size or decode has nearly always waited 30
  frames, and one group no pass drew (e1fb826af932f0d6, decoding for 311 frames, found by no base pass) kept them on
  for 600. Fixed (round 3): a shadow pass is surveyed for a request only while a shadow pass drew its group lately
  (`Group::shadow_seen_frame`, kShadowSeenFrames 240, from the surveys of every dispatch), else only at those.
  `shadow_group`'s C now also counts the shadow pass's surveys over 120 frames with the surveys of every dispatch every
  60: 2 (round 2's rule: 12).
- The user: "little gaps in the bottom of the legs of these chairs" (the round table's chairs on the deck). Screenshots
  with ours, the game's sun shadows, and the game's sun shadows and AO (10:15:56, 10:16:05, 10:16:13; crops
  `chair_left.png`, `chair_right.png`, `chair_leg_zoom.png`): the same in all three, each leg ending a little above a
  separate dark foot with the floor seen between, so not our sun shadows or AO. Open: the game's own, or our Vegetation
  and Hair Fix (it cuts dithered see-through parts at a threshold; F8 switches it in game).

## Session 34 (2026-11-21 10:34-10:38, fa11de0): the shadow surveys' cost; the chairs are the game's; out of view

Installed at the user's OK (02cf3d6 and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session34`). In
the world from about 10:35:50, two minutes walking on the deck, then the chairs with F8 (screenshots 10:37:36 and
10:37:48), a clean exit at 10:38:06, no error or fault (`captures\session34`: the log, the screenshots, crops).
- Round 3 held: walking, the shadow passes were surveyed 339-4,155 times a 10 s window (session 33: 5,000-7,000) and
  the base pass surveys and decodes took 0.085-0.19 ms a present (session 33: 0.22-0.26; session 31, before the shadow
  passes, 0.05-0.10); standing, 126 a window (the surveys of every dispatch) and 0.034 ms. 38 new groups, none at
  0 0 0 and none made by a shadow survey; 19 decodes at shadow passes; no group left UV-less.
- What those milliseconds are: `survey_test --time` (new) times a survey without requests on the idle GPU: the base
  pass's 0.009 ms alone and 0.004 ms each ten in a row (culling 0.013, LOD 0.011, meshlet 0.015 alone). In game the
  log gives a base pass or shadow survey 0.15-0.19 ms (standing: 12 of them at the surveys of every dispatch, every
  60 frames, for 0.034 ms a present). The timestamps around a survey take in its first barrier's wait for the game's
  own work before it in the list, so the log's survey times are an upper bound, mostly the game's draws finishing; a
  survey itself costs its few microseconds and the drains at its barriers.
- The chairs' legs: with F8 (the Vegetation and Hair Fix off: Cloud's hair dithered again) the gaps are the same
  (`chairs_f8_left.png`, `chairs_f8_right.png`, `hair_f8.png`), and RenderDoc capture 7739, every hook DLL off,
  shows a market chair's leg with the same lighter band above a dark foot (`captures/final_images`, saved by
  `tools/rdc_final_image.py`): the game's own (most likely a shiny metal foot sleeve reflecting the floor), not our
  sun shadows or AO (session 33) nor the Vegetation and Hair Fix.
- Waiting at the end: group 683197498cb8b5a5 (deck, 70 prefabs) "copying for 2,220 frames (a rebuild), found by the
  culling, LOD, meshlet and base passes: 1 1 1 1, last found 0 frames ago". Its rebuild's mips copy waits for a
  culling survey that finds it, and in the last 20 s none of 252 requests did (84 culling surveys, all at the surveys
  of every dispatch, which do survey every dispatch of their frame: 6 culling, 4 LOD, 6 meshlet, 3 base, 9 shadow
  mesh on the ship; 3 waiting groups each). The add-on surveys the main view's chain alone: the shadow views run
  chains of their own (ship capture 7739: culling 10957, 13 dispatches; Kalm 8153), whose culling pass has
  `BatchableCountsParameters` at `$Globals` +432 (the main view's at +400), so `ClassifyPass` leaves them alone (they
  are among the log's "pipelines with an environment pass's names but other declarations"). A group out of the main
  view (behind the camera, hidden) that the shadow mesh passes still draw is found by them alone, so its rebuild waits
  until it is in view again, the generation in use staying in use meanwhile (nothing visible). The line's "last found
  0 frames ago" was the shadow mesh passes, which the line did not name; it now gives per pass how long ago each found
  the group ("last found by the culling, LOD, meshlet, base and shadow mesh passes 2220 2220 2220 - 0 frames ago"):
  one `Group::found_frame` per pass kind replaces the seen flags and `shadow_seen_frame`, and `shadow_group`'s B
  checks it (it fails when the shadow mesh pass's finds are not recorded).
- Stale rebuild decodes: 14 of 177 rebuilds (8%; sessions 23 and 30: 4%), all rebuilds, no first build; that group
  five times in a row (5, 538, 479, 305 and 211 triangles), as once in session 23. Dropped as build 3 (7c) drops
  them, the generation in use staying. A group's meshlet tables are its own and fixed (this one 1,410 meshlets and as
  many cull data, its meshlet pool 4,096), so it is the race session 23 found: the game's mesh pool streams between
  our copy of the resident mips and the decode. Decodes at the shadow passes come at least 30 frames later, which may
  make it likelier (the 8 windows with stale decodes had 19 decodes there). Not urgent; a decode could be skipped when
  the culling pass's mips hash changed since its copy.

## Session 35 (2026-11-21 15:17-15:20, d0d1ea9): stage 5 step 1 in game, the ambient light's path

Installed at the user's OK (fa11de0 and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session35`; the
ini adds `Gi=1`, `GiOn=0`, F2 `GiKey`, `GiMode=1`). The game from 15:17:10, the party standing in the cruise ship's
lounge (an interior, our sun shadows and AO on); the scripted runs, keys pressed by the tools alone:
FF7RebirthMods' `noise_session.py --toggle gi=0x71 --rounds 2` (15:18:20-15:18:40: the game's, ours, the game's,
ours, the game's, 16 HDR frames each) and `perf_session.py --only 8 --profile 0` (15:18:58-15:19:48); the user quit
at 15:20:13, a clean exit, no error and no GPU fault (`captures\session35`: the log, `noise\ab`, `perf`).
- The path: one composite pipeline in the run, patched (none refused), one SampleGI pipeline, SampleGI dispatched
  about 85 times a second (once a frame). With ours on, our pass ran at every SampleGI dispatch and the clone was
  bound as often (339, 336, 46 + 827, 33 + 830 in the 10 s windows), none skipped; each F2 press logged. Our pass
  works in game, and the patched composite takes it: step 1's check passed.
- The picture, ours against the game's (`tools/shadow_ab.py --ours gi-on --theirs base`, means of 2 and 3 states):
  brighter by over 0.05 PQ on 4.7% of the pixels (the scatter's 1.1%), beyond the scatter in 306 of 576 tiles;
  darker on 0.81% (the scatter's 0.80%), the tiles beyond it Cloud's sword swaying; median |difference| 0.020 PQ
  against 0.0005. As luminance ratios over the 47% of the pixels the game lights above 0.8 nits: 1.36 at the median
  (0.98 at the 5th percentile, 1.99 at the 95th), above 1.25 on 67%; the A/A pair 1.00 (0.88 and 1.07). The lounge's
  people, walls, floor and furniture all lighter, the people most; the sea through the window unchanged.
- Why far more than Kalm's open areas offline (-1.7% at the median, composite_test check 6): there the composite's
  AO was the game's screen-space AO outdoors; here it is ours (stage 3, 500 cm), which darkens an enclosed room
  broadly (session 28: ours darker indoors than the game's, counting the enclosure the bake already holds), with the
  material's AO in the same factor, and the marker drops all of it with the steering. So indoors the bake without
  any AO is about a third brighter than the game's picture with ours: what the AO takes from the bake there. Step 2's
  light brings its own visibility (its rays), so neither the bake's double-counted enclosure nor a separate AO factor
  stays; the material's AO is to be kept (docs/plan.md, stage 5).
- No flicker of its own: the flicker only with ours 0.00027 and 0.00015 against an A/A floor of 0.00019.
- Cost: GPU busy +0.02 and +0.05 ms with ours on, fps +0.09 and -1.40 (the second round's CPU busy +0.22 ms; the
  game's own segments 86.6-86.8 fps), present mode Hardware: Independent Flip throughout: our pass and the clone cost
  about nothing.

## Session 36 (2026-11-21 16:48-17:03, be1bc20): stage 5 step 2a in game, our first light

Installed at the user's OK (d0d1ea9 and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session36`; the
ini's `GiMode=2`, `GiRays=1`). The cruise ship at sunset: the sun as read at its light draw 9842 3592 1030 lux, toward
(-0.740, 0.621, 0.259), 15 degrees up; the deck under the open sky, then the lounge (an interior). The game ran twice:
from 16:48:49 to some time between 16:53 and 16:57, its log overwritten by the second run's (its lines below are
from reads during the session), and from 16:57:21 to the user's quit at 17:03:41, a clean exit; no error in the
second run's log, no GPU crash report (DRED was on) and nothing in Windows' event logs or crash dumps, so the first
run's end is not explained. Scripted, keys pressed by the tools alone: `noise_session.py --toggle gi=0x71 --rounds 2`
and `perf_session.py --only 8 --profile 0` on the deck (16:50:02-16:50:13, 16:52:29-16:53:04) and in the lounge
(17:00:14-17:00:26, 17:02:10-17:02:41); `captures\session36`: the second run's log, `noise\deck`, `noise\lounge`,
`perf\deck`, `perf\lounge`. Against the pass marks set before it (docs/plan.md, "Step 2a in game"):
- Runs, PASSED: our pass at every SampleGI dispatch while ours was on, none skipped in any window, the clone bound as
  often (deck 419 of 796 dispatches in a window ours was on for half of; lounge 303 of 522); no error or fault.
- The sky, FAILED as written (blue its largest channel): fitted within 2 s on the deck (126 updates in the first 2 s
  ours was on), at 949 564 491 nits, red the largest. The mark took Kalm's daytime bake for every bake; at sunset the
  game's ambient light is orange. In the deck's still shade (29% of the frame, still in every state and under 40
  nits) the game's colour over its luminance is 2.41 0.65 0.37 and ours 2.43 0.64 0.35 (within 1-5% per channel),
  ours 0.975 of the game's luminance at the median (0.92 and 1.08 at the 10th and 90th percentiles): the fitted sky
  gives the game's ambient colour and level there. In the lounge no update (no sky in view), as designed. But the sky
  follows the view: it went from 949 to 681 nits (red) while the user walked the deck with ours on (16:58-16:59).
  Updated about once a frame by 5% in log2, it is fitted within a second to whatever surfaces are in view, so the
  ambient light would change as the camera turns.
- Flicker on the deck, FAILED as written: the flicker only with ours 0.00290 and 0.00248 against an A/A floor of
  0.00110; but Cloud's idle animation began in both of our states (his outline the brightest in their flicker maps)
  and the passengers move in all. Over the pixels still in every state (57% of the frame, 24 px from any motion)
  ours flickers 1.04x the game's at the median, 1.03x at the 90th percentile and 1.35x at the 99th (the game's states
  among themselves 1.01-1.02x), above the game's by 0.002 PQ in both of ours on 0.32% of them (a few passengers'
  clothes, the sea's far glints). In the lounge PASSED: 0.00062 and 0.00043 against a floor of 0.00119; still pixels
  1.09x the game's at the median, 1.66x at the 99th.
- Cost, FAILED (budget 2 ms): on the deck GPU busy +2.81 and +2.89 ms with ours on (90.6 to 72 fps), our pass's own
  timing 2.9 ms (1.526 ms a present with ours on 419 of 796 frames); in the lounge GPU busy +2.31 and +2.41 ms, the
  frame +1.66 ms (the lounge waits on the CPU in part: GPU idle 3.4 ms a frame), our pass 2.4 ms.
- The user's eye: the deck "I didn't see anything wrong"; the lounge "a bunch of firefly noise on the characters".
  Measured as one-frame spikes (a pixel at least 5x and 3 nits brighter than in both the frame before and after;
  motion makes steps, not one-frame spikes): in the lounge ours 16,350 and 18,462 over 14 frames on 14,293 and 14,115
  pixels, rising 41x and 37x at the median (+14 and +15 nits; +51 at the 90th percentile), the game's 175, 959 and
  63; on the moving characters (a dancing passenger at the left, the bartenders' hands, the people at the sides) and
  swaying leaves, none on still surfaces or on Cloud standing still. On the deck ours 1,884 and 1,322, the game's
  1,225, 934 and 843. Ray Reconstruction averages our one ray a pixel where a surface keeps its history; a moving
  character has none, so a rare bright ray (indoors, one that leaves through a window to the sunlit deck or the sky)
  shows as a firefly.
- The lounge darker with ours: in its still shade (58% of the frame) 0.59x the game's luminance at the median (0.21
  and 0.94 at the 10th and 90th percentiles) and less orange (per channel 0.54 0.63 0.84): the lamps' light, which the
  bake holds and ours does not yet (step 2b); 26.3% of the pixels darker by over 0.05 PQ (the scatter's 1.9%).

## Session 37 (2026-11-21 18:17-18:30, 0260ee3): step 2a build 2 in game; one ray a pixel is too noisy

Installed at the user's OK (be1bc20 and its ini in `Backups\FF7Rebirth\2026-11-21-before-raytracing-session37`; the
ini adds `GiReuse=1`). The cruise ship at the same sunset as session 36 (the sun 9842 3592 1030 lux). On the deck
(`noise\deck`, `perf\deck`), the user's camera turn, then by the user's call the Midship Market under the canopy
(`noise\market`); the lounge was not reached. Against build 2's in-game marks (docs/plan.md):
- Runs: our pass at every SampleGI dispatch while on, nothing skipped, no error or GPU fault.
- Cost, PASSED: GPU busy +1.20 and +1.16 ms with ours on (83.1 to 76 fps); the log's parts a pass: the sky 0.11 ms,
  the rays 0.66, the reuse 0.39 (1.16). Session 36's 2.9 ms was mostly the old calibration.
- A 19-second freeze (18:19:13-18:19:32, 1 frame presented): the present thread sat between the log's check line and
  "Check image written" (check_7.bin, 1 MB), while the manager's lock and our callbacks took their usual times in
  that window; the other 21 check images took 1-2 ms (session 36's 36: at most 4 ms). A file write on the present
  thread waited, most likely behind the noise tool's 1 GB recording to the same disk. It may be what ended session
  36's first run (no crash anywhere). Writing files off the present thread is the fix.
- The sky, FAILED narrowly: still within 0.2% a window with the camera still, but during the user's turn red ranged
  810-911 nits and blue 466-513 in one window (11-12%; 10% asked): no votes came for about 10 s while the camera faced
  the ship's structures, and the next update, weighed by 1 - exp(-t / 10 s) with t the seconds since the last one,
  counted for 63%. A cap on an update's share is the fix.
- The flicker: on the deck (still camera) the clean recording passed (the flicker only with ours 0.00047 against an
  A/A floor of 0.00045; the other overlapped the freeze). The user: "very noisy" turning the camera, then "noisy even
  when the camera isn't moving". At the market, FAILED: the flicker only with ours 0.00101 and 0.00149 against a
  floor of 0.00034; over the pixels still in every state (89% of the frame) ours flickers 1.50x the game's at the
  median, 3.16x at the 90th percentile and 5.86x at the 99th (1.1x and 1.5x asked); one-frame spikes (5x their
  neighbours) 520 and 1,319 against the game's 8-16. The excess covers what the canopy shades: the stall's back wall
  and shelves, the balcony's underside, the stair's railing; light that comes only by bouncing, where one ray a pixel
  (with eight neighbours') finds it seldom. Ray Reconstruction does not settle it even with the camera still, and the
  reuse's samples, shared by neighbours, make the noise blotchy, which a denoiser keeps as if it were detail.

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

## Session 38 (2026-11-22 12:33-12:57, 715731a): the probes in game

Installed at the user's OK (0260ee3 and its ini in `Backups\FF7Rebirth\2026-11-22-before-raytracing-session38`; the
ini's `GiMode=3`, `ProbeRays=64`, `ProbesAoRadius=100`). The cruise ship at the same sunset as sessions 36 and 37 (the
sun 9842 3592 1030 lux). The game from 12:33:30, ours first on at 12:35:52. Scripted, keys pressed by the tools alone:
`perf_session.py --only 8` on the deck (12:35:31-12:37:28), `noise_session.py --toggle gi=0x71 --rounds 2` there
(12:37:28-12:37:52) and, facing the other way, at the Midship Market under its canopy (`--capture-only`,
12:43:54-12:44:15); in the pause menu, F2 pressed for 4 s and back (12:56:20-12:56:28, the scratchpad's `menu_ab.py`).
`captures\session38`: the log as it stood at 12:57 (`ReShade-during.log`), `perf\deck`, `noise\deck`,
`noise\deck-back` (the market), `look-chairs` and `look-menu-ours` (the screen as the user saw it), `menu-ab`. Against
the marks set before it (docs/plan.md, the probes' "In game"):
- Runs: our pass at every SampleGI dispatch while ours was on, none skipped, no error or GPU fault in the log.
- Cost, PASSED: GPU busy +0.56 and +0.67 ms with ours on (83.6-85.0 to 78.8-80.0 fps on the deck). The log's parts in
  the two windows ours ran 90% of: 0.73 and 0.75 ms a present (the sky 0.10, the probes' rays 0.26, their blend 0.21,
  each pixel's light 0.17), so 0.81 ms a frame with ours (Kalm's 0.81); our AO 0.12 ms cheaper at 1 m than at 5 m.
- Flicker on the deck, PASSED: the flicker only with ours 0.00035 and 0.00077 against an A/A floor of 0.00117; over the
  pixels still in every state (82% of the frame) ours 1.05x the game's at the median, 1.11x at the 90th percentile and
  1.00x at the 99th (the game's states among themselves up to 1.09x there); above the game's by 0.002 PQ in both of
  ours on 0.03% of them (passengers' edges, the far palms).
- Flicker at the market, PASSED narrowly: over the pixels still in every state (90%) 1.07x the game's at the median,
  1.18x at the 90th percentile, 1.48x at the 99th (1.5x allowed; build 2 there 1.50x, 3.16x, 5.86x); above the game's
  by 0.002 PQ in both of ours on 0.16% of them, 96% of those in one place: the planter behind the man in the white
  shirt, right of the two sailors, flickers as one block with straight edges, one probe's reach. Each update a probe
  judges itself inside geometry (more than a quarter of its rays meeting back faces) and moves itself (off the nearest
  front face, or out through the nearest back face) from that update's randomly turned rays (`probes.hlsl`, the state
  thread), so a probe near the threshold switches itself off and on, and wanders, from one update to the next, and the
  light of the pixels round it with it. RTXGI decides both from a fixed set of rays that never turn, which a still
  scene answers the same way every time.
- The sky, PASSED: steady with the camera still; during the user's full turn on the open deck one window ranged
  946-1013 red, 558-600 green, 474-515 blue (7%, 8%, 9%; 10% asked), the next 1-4%; over the turn it went from
  946 558 474 to 1022 626 536 nits (8%, 12%, 13%) as more open sky came into view. The first press after the game's
  start lights the first frames with a default sky: the sky stays `first_sky` (4100 4600 6400 nits, gi.hpp) until 32
  votes have come in, and probes take their first update whole, so they start with 4.6-13.8x the fitted sky and settle
  over their hysteresis (the first window's readbacks ranged 890-4100, 564-4600, 464-6400).
- The shade, brighter than the game's: in the deck's still shade (51% of the frame, under 40 nits in the game's) ours
  1.82x the game's luminance at the median (1.06x and 2.19x at the 10th and 90th percentiles; the darker half 1.91x,
  the brighter 1.64x); at the market 1.79x (0.93x, 3.06x; the darker half 2.22x, the brighter 1.22x). Warmer too: per
  channel 1.54 1.38 1.24 on the deck, 1.39 1.23 1.16 at the market. Step 2a's one bounce matched the deck (0.975x,
  session 36). Every bounce (Kalm: 1.22x one bounce's) and our AO at 1 m instead of 5 m are in it; the user, switching
  our AO (M1, Insert) under the deck's roof with the game's light, saw it "doesn't change the overall brightness much.
  Just makes a few areas look better shaded".
- The pause menu, FAILED: our light runs in the menu's scene too and gives it almost nothing; Cloud is nearly black but
  for his rim light with ours, lit as designed with the game's (`menu-ab`). The user: "The pause menu looks really
  dumb. Cloud is so dark he looks black". The add-on's depth check says why: in the menu (12:54:43-12:56:53) our scene
  is nearer than the game's depth on 56% of the samples and within 1% on 44% (the menu's stage stands inside the
  ship's geometry, which our scene holds and the menu does not draw); in play it is within 1% on 97.2-100% (nearer at
  most 0.55%), and in the first check after loading 32% (no hit on 66%: the scene still building).
- The user's eye: under the deck's roof by the deck chairs the ceiling's grid lamps light nothing round them. That was
  the game's light (the log: our passes 0 from 12:44 to 12:53), and the base game is that dark there; ours has no light
  from glowing surfaces either. The user: "I feel like it's not going to look right until we fix the local lights",
  and, not sure which light was on, "Maybe we should add a mode that shows that". The lounge was not reached.

## Session 39 (2026-11-22 13:41-13:51, 0caada6): the probes' build 2 in game

Installed at the user's OK (715731a and its ini in `Backups\FF7Rebirth\2026-11-22-before-raytracing-session39`; the
ini adds `ShowState=1`). The cruise ship at the same sunset. The game from 13:41:12. `captures\session39`: the log
(`ReShade-during.log`), `look-start` and `look-feet` (the screen as the user saw it), `spikes-ab` (the scratchpad's
`switch_ab.py`: 16 frames with everything ours, then with each of Delete, Insert and F2 pressed and pressed back),
`noise\market` (ours was on when it began, so its base states are ours and its gi-on states the game's), `menu-ab`,
`screenshot-corner.png` and `screenshot-small.png` (the user's ReShade screenshot). Against the marks set before it
(docs/plan.md, "Build 2 of the probes"):
- The label, PASSED: drawn every frame with ReShade's overlay closed ("Ray tracing", each switch ours or the game's
  with its key; in the pause menu "This view: the game's (our scene does not fit it)"), and absent from the user's
  ReShade screenshot (13:50:53). Its key column runs into "ours (the probes)".
- The verdict, PASSED: while the game loaded the scene was judged not to fit (983 judgements; 216 of 675 points
  within), then to fit; in play all but 2 of about 24,000 judgements fit (the 2 just after the load), 97-99% of the
  points within; in the pause menu none (1,197 and 1,186 judgements in its windows: 45% within, 55% ours nearer).
- The pause menu, PASSED: with ours on Cloud is lit as the game lights him (his mean level 50.3 against 49.8 with F2
  off; what differs is his idle motion: 18.9 between two of our own frames 5 s apart).
- The market, PASSED at the median, just over at the 99th percentile: on the still pixels (90%) ours flickers 1.07x
  the game's at the median, 1.15x at the 90th percentile and 1.33x at the 99th (1.1x and 1.3x asked; session 38
  1.07x, 1.18x, 1.48x); above the game's by 0.002 PQ in both of ours on 309 pixels (0.00%; session 38 12,047, 96% of
  them the planter's block): the planter's block is gone.
- The first press, no default sky but slow: the user pressed F2 at 13:41:44 and the sky's first update came about
  25 s later (the view held 3% sky, so its votes came slowly); the probes lit nothing until then, and from it the sky
  read 991 588 511 nits, within 5% of where it settled. Indoors the first update would wait for the open sky. Yet the
  user: "I feel like there was a noticeable difference as soon as I pressed F2": F2 switched our AO from 5 m to 1 m at
  once (on the CPU, ProbesLight() knows nothing of the sky's first update).
- The cost, PASSED: our ambient light 0.86 ms a present at the market (the sky 0.11, the probes' rays 0.32, their
  blend 0.21, each pixel's light 0.23).
- New, the user's eye on the deck: "these little spiky shadows that keep pulsing to the right of Cloud's feet on this
  white line": in the tower's shade, four dark wedges across the white painted line, lined up with the deck planks'
  seams, flickering. `spikes-ab`: there with everything ours, with our sun shadows off and with our AO off; gone with
  the game's ambient light (F2), back with ours. The probes' light, then: most likely probes under the planks reaching
  the surface through the gaps between them (a probe behind a surface keeps 0.2 of its weight, and through a gap its
  Chebyshev test passes), flickering as they update and the camera sways; the white paint shows what the dark planks
  hide.

## Session 40 (2026-11-22 14:14-14:21, 0f5fc78): the probes' build 3 in game, the deck's wedges explained

Installed at the user's OK (0caada6 and its ini in `Backups\FF7Rebirth\2026-11-22-before-raytracing-session40`; the
ini adds `ProbesTestKey=127` (F16) and `LastSky=950.0 559.0 476.0`, session 39's fitted sunset sky). `captures\session40`:
the log (`ReShade-during.log`), `modes` (the scratchpad's `switch_modes.py` at the white line right of Cloud: 16
frames each with DDGI's sampling, those behind the surface left out, their share shown, DDGI's again, the game's
ambient light, DDGI's last; F16 and F2 pressed by the tool and back).
- The sky carried over, PASSED: the log at the start: "the sky carried over from LastSky (950 559 476 nits)"; the user
  pressed F2 at 14:15:16 and the next window was ours on every dispatch with the AO's radius 100 cm (500 before: the
  AO now follows the probes' light), the sky moving 950 to 928 red over it (2.4%); the add-on wrote LastSky=928.3
  543.1 462.5 back. The user: "it loaded in right away and took a second to stabilize maybe": the probes take their
  first update whole and then blend 3% an update, so the later bounces come over about a second.
- The wedges, explained: with DDGI's sampling the saw-tooth is on the white line; the share view draws the same
  saw-tooth where the probes behind the surface (below the planks) carry the weight; with them left out the line is
  clean, as with the game's ambient light. But leaving them out (judged by the G-buffer's normal) put dark blotches on
  the planks beside the line, in neither DDGI's nor the game's: the wood's normal map tilts the normal enough (a probe
  20 cm below the floor and 70 cm aside flips at 16 degrees) that a probe below the floor counts as in front on some
  pixels and behind on the next. The test wants the surface's flat normal (the depth's geometric one).
- The cost: our ambient light 0.81 ms a present on the deck.

## Session 41 (2026-11-22 16:05-16:25, 3867a82): the probes' builds 4 and 5 in game; the indoor waves

Installed at the user's OK (0f5fc78 and its ini in `Backups\FF7Rebirth\2026-11-22-before-raytracing-session41`; the
ini as session 40's with `ProbesAoSpacing=1.0` in place of `ProbesAoRadius`). The cruise ship at sunset.
`captures\session41`: the log, `modes` (the white line: the scratchpad's `switch_modes.py`, build 4's order), and
`waves_bar` and `waves_market` (the scratchpad's `slow_waves.py`: per state 32 frames a quarter of a second apart,
the temporal std of each pixel's PQ luminance over those 8 s).
- The first F2, PASSED by the user's eye: "a fast settling of the light".
- The white line: with the default the planks' seams are lighter than with DDGI's every probe (the difference's short
  bright strokes along the seams, where the probes below the planks are left out), and the planks carry no blotches.
  The flicker there (16 frames): the default 0.0010 at the mean and 0.0055 at the 99th percentile, DDGI's 0.0012 and
  0.0053, the game's 0.0012 and 0.0113. But two recordings of the default differ almost as much as the default and
  DDGI's do (0.067 against 0.090 at the 99th percentile: the probes drift between recordings), so the user's eye
  decides whether the wedges are gone (asked).
- The bar (indoors, The Hold), the user: "the GI looks too noisy... It's not firefly noise it's like a gradual wave
  almost". Measured: over 8 s the median pixel's PQ std is 0.0059 with ours (three recordings 0.0058-0.0059), 0.00055
  with the game's light (static: its bake), 0.0061 with ours and the game's AO: the probes' own light drifts, over the
  whole interior (walls, floor, the counter, the ceiling), not the AO. Ours darker than the game's there (mean PQ 0.193
  against 0.226: the bar's lamps, which ours has not yet).
- The market (outdoors), the user: "I don't notice it here": ours 0.0014-0.0016, DDGI's 0.0014, the game's 0.0004:
  a quarter of the bar's, and the default and DDGI's alike (build 4's sampling adds no drift). Ours brighter than the
  game's there (0.192 against 0.165).
- Build 5 in game: "radius now 1.00 x the probes' spacing" on every AO pass, none skipped; groups left out for want of
  room 0 (17,998 environment instances of room for 262,144); the scene fits every judgement; no GPU fault.
- The cost: our work 3.67 ms a present at the market (characters and props 1.20, the sun's pass 0.50, the AO 0.78, the
  ambient light 0.91); session 40's white line 2.5 ms (characters and props 0.59, the AO 0.46): a busier place, so the
  AO's share of build 5 in game is not known from these (offline +0.10 ms).
- Not judged: the covered places' level (the user went to the bar and found the waves first).

## Kalm's whole view in the tests, and the probes' leak (2026-11-22, capture 8775)

Prompted by the user ("It seems like we are guessing about a lot of stuff"; decompiling more welcome) after probes
build 4's check failed on Kalm only where the tests' scene lacked the game's surfaces.
- What the tests' scene held: the depth our scene gives within 1% of the game's on 33% of the pixels. The main view
  draws its environment in 15 culling chains (2295-4053) and 11 base pass dispatches (11435-11682, nine with work);
  the fake game replayed one chain (2531, groups 12-13, drawn at 11450). Pixel histories at missing points
  (`tools/rdc_pixel_history.py`, now also on G-buffer A with `RDC_TARGET=color0`; `captures/pixel_history_f8775*`):
  the road and the market stall's roof are chain 2642's (prepass 4443, base pass 11482), and the plaza floor by the
  steps is 11450's, a group the tests did build.
- Every chain with base pass work replayed (`tools/export_chains_f8775.sh`: chains 2642, 2764, 2875, 3006, 3129, 3251,
  3466 dumped and exported, 3720 from the masks' reference; `KalmScene::more_surveys`, `probes_test --more-chains`):
  31 groups surveyed, 20 decoded, 192 materials' albedo, the masked chain's 6 masks, and still 23% of the pixels hit
  nothing. The cause: the scene builder (`capture_scene.cpp`) leaves out any group whose control points pass
  `Settings::max_instances`, without a word; the tests' cap was 65,536 and the whole view needs 138,273. With the
  add-on's own cap (262,144) the scene holds the view: 97.7% of its pixels within 1% of the game's depth (2,257 of the
  verdict's 2,304 points; 43 ours nearer). The add-on now counts and logs such groups ("environment groups left out
  for want of room"). The chains whose groups only the depth prepass drew (2394, 3362, 3834, 3956: their base pass
  batches empty) are hidden in this view.
- The faces the camera sees on the whole view: 3.2% are back faces by DXR's flag (1.9 M pixels, 0.0% on the partial
  scene): foliage cards seen from behind (the plants' leaves, the hanging herbs, the tree at the right edge, the vines
  on the arch), two-sided in the game. The probes count a ray meeting a back face as being in geometry.
- The sky's calibration found no votes in 64 frames on the whole view: a vote needs a pixel with 80% of its rays to
  the open sky, and the complete plaza, ringed by buildings, has none (the partial scene's votes came through its
  missing facades and roofs). In an enclosed place the sky never refits; only LastSky carries it. The test now seeds
  the sky as LastSky does when no vote comes (the probes and the references share it).
- The probes on the whole view (`probes_test --more-chains`, build 4's default): ours over the reference of every
  bounce -3.4%, +4.6%, +64.6% at the 10th, 50th and 90th percentiles of the tiles, the darkest tenth 1.845x (DDGI's
  every probe 1.734x; the limit 1.5x), one bounce against one bounce already 1.88x there, so it is the pixels' reading
  of the probes, not the bounces; scrolling steps 8.9% a frame at the 99th percentile (limit 5%); steady 0.23% RMS,
  3.7% at the 99.9th. Where (the ratio of ours to the reference per pixel): the ground open to the sky matches; the
  market stall's interior under its roof, the arcade under the arches and the upper facades are up to 2x and more.
  Session 38's "shade 1.8x the game's", put down then to every bounce counting, fits this.
- Not the probes switched off in geometry (their share of a pixel's trilinear weight, the tests' sampling mode 3):
  they sit under the ground (35-48% of the road's weight), none round the stall or the facades.
- The cascades: the finest (1 m) reaches 14 m across and 6 m up from the camera; the stall and the arcade are farther
  or higher, read from the 4 m probes, too coarse for a covered place a few metres deep. With 1, 2 and 8 m cascades
  the darkest tenth is 1.64x (one bounce 1.35x): part of it, not all.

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

## Session 42 (2026-11-22 20:21-20:29, 92dc246): the wedges blind, the bar's waves, the lamps logged

Installed at the user's OK ("you can swap in whatever you want": build 7's add-on in
`Backups\FF7Rebirth\2026-11-22-before-raytracing-build8`): 92dc246, probes build 7 (each texel's own hysteresis) with
the lamps logged; the ini as session 41's (`Gi=1`, `GiMode=3`, `ShowState=1`, `ProbesTestKey=127`, `GpuCrashReport=1`,
`DumpFolder` this session's; the add-on wrote `LastSky=951.6 558.8 476.8`). The deck under the black tower at sunset, then The Hold.
`captures\session42`: the log, `wedges` (the scratchpad's `wedge_ab.py` at the white line right of Cloud, in the tower's
shade: part 1 DDGI's sampling, part 2 the default, 16 frames each, the user not told which) and `waves_bar`.
- The wedges, not gone: the user: "They all showed spikes", then sent a crop of them, found in part 1 (DDGI's) at
  0.997 correlation. The 16-frame means show them in both parts at that spot: four dark saw-tooth triangles about 13
  pixels apart (4K) along the white line's right edge, a little fainter with the default (the window's mean 72.3
  against 66.9 of 255); the flicker maps light their edges (the "pulsing"). So session 41's "no wedges with the default"
  (measured, not seen by the user) did not hold here.
- The bar's slow waves, gone: over 8 s the median pixel's PQ std 0.00080 with ours, 0.00068 again, 0.00047 with the
  game's (session 41: 0.0059 against 0.00055; probes builds 6 and 7). The user: "I don't see any waves anymore. I
  think it looks believable but I don't really know if I would trust what I think".
- The lamps (logged only): none on that deck at sunset. In The Hold up to 263 local-light draws in a view, the
  kept list at its cap of 64 every window (about 80,000 drops a window past the most), 256 lamps logged (the log's
  cap): spots of 40-130 cm radius and points of 75-250 cm. The bar needs more than 64 lamps, or a choice by what each
  gives, not by distance alone.
- The cost: our work 2.4 ms a present at the white line (our ambient light 0.86: the sky 0.10, the rays 0.34), 3.9 ms
  in The Hold (its crowd's characters and props 1.49 ms). The check within 1% on 98.5-99.5% throughout.

## The deck's teeth offline (2026-11-22, the market capture 7739)

Session 42's spot is not in our captures, so the market's (by the Midship Market, sunset, the same deck and its white
lines) became a whole view for the offline tests: `tools/export_chains_f7739.sh` (its six culling chains, from
`tools/rdc_group_map.py`'s `captures/group_map_f7739.json`: chain 1735 drawn at 16350; 1866, the flat 1985 and 2086
together at 16382; 2226 at 16419; 1634 only by the depth prepass), the scene depth at 16382, SampleGI 23834, the
composite 23865, the sun's draw 23712, the base pass's characters and props (17625-23198), 238 materials' albedo.
`probes_test` runs on it as on Kalm (its depth found by `tests/textures.hpp`'s SceneDepthStem; 96.4% of the view's
pixels within 1% of the game's depth); `--light-only <prefix>` writes the converged probes' light and buffers (state,
distance, irradiance, the last update's fixed rays), and `--above` traces our environment on a world grid straight down
or up (`tests/gi_reference.hlsl`, Above: the hit's height and normal or its faces). `tools/probes_cpu.py` samples the
probes on the CPU from such a dump, every probe's terms kept: on 115,000 deck pixels it gives the GPU's light to 1e-7
at the median (`tools/probes_validate.py`); `tools/probes_surface_map.py` maps the light on an `--above` grid's real
surfaces and takes a point apart (`--pick`), and `tools/probes_pick.py` takes a view pixel apart the same way, cascade
by cascade (its reach and share, each of its 8 probes' terms).
- The deck's top is at z = -700.0 cm, the painted bands 1.5 cm higher; -700 is a plane of the 1 m lattice, so the whole
  layer of the finest probes there sits on the floor. Relocation lifts most of them 19-21 or 39-40 cm (its 20 cm steps).
- The solar panels south of the camera (their tops at -692.8, 8 cm over the deck) hold their layer in the gap: the
  probe of cell (-70, 31, -7) is on the deck (its downward fixed rays meet it at 0.001 cm), a panel 2.6 cm over it, its
  farthest face 81 cm off sideways; the move toward that face is refused because the direction leans 0.16 toward the
  nearest face (RTXGI's rule against moving through it). It stays on, unmoved. On the panels' tops four such probes
  7.2 cm below a point take a third of its weight through Chebyshev tests the gap's mixed distances leave half open
  (visibility 0.05-0.53), their light 103 56 25 against the layer above's 1950 2128 2926: spiky dark stars round each
  probe, the light's 1st percentile over the panels' tops 0.365 of its median. 136 of the 10,979 finest probes on (61
  and 16 of the coarser) have a front face within 0.05 spacings.
- The default sampling counts such probes in front: kBehindMargin (0.1 spacings) takes in a probe up to 10 cm below a
  surface. And relocation can push a probe through a gap between planks to below the deck (cell (-62, 48, -7): 9.3 cm
  under, the planks' underside 10 cm over it), where it too is within the margin.
- Not found offline: teeth on the white line itself (the band and its bevelled edge by the capture's camera read clean
  light; the session's stretch of line is elsewhere on the deck). A whole grid in one dispatch once removed the device:
  Above checked its columns, not its rows, and a grid of 700 rows wrote 4 rows past its buffer (fixed by padding the
  buffer to the thread groups).

## Session 43 (2026-11-22 21:58-22:01, 0564d06): probes build 8 at the white line

Installed under the user's standing OK to swap test builds (build 8's add-on and the ini in
`Backups\FF7Rebirth\2026-11-22-before-raytracing-build9`): 0564d06, probes build 8, the ini as session 42's but its
`DumpFolder` (`captures\session43`). Set up first as a blind A/B with the label off; the user: "You don't need to do a
blind test, I'm not going to lie about it", so the label went back on and the comparison ran in the open
(`captures\session43\teeth`: the scratchpad's `teeth_compare.py`, at session 42's spot on the deck under the black
tower at sunset, 16 frames with the default, then 16 with build 7's rules by the tests' key, then the default back).
- The teeth, gone: the user, before the recording: "Yeah the spikes are gone now". In the recording, at the same spot
  in the same minute, build 7's rules bring back the four dark teeth along the line's edge with their flickering
  edges, and wedges on the spiral band beside it; the default shows the line clean. Of the paint in the teeth's window,
  21% darker than 0.8 of its median with build 7's rules, 2.4% with the default.
- The cost as session 42's at that spot: our work 2.35-2.38 ms a present, our ambient light 0.845 (the sky 0.11, the
  rays 0.33, the blend 0.21, each pixel's light 0.20). The check within 1% on 99.4%.

## Session 44 (2026-11-23 08:53-09:16, 99bbedf, then d77a184): the lamps at a bar; a palm the game hides

Two open A/Bs of the lamps in the probes at a lamp-lit bar at night the user chose (its results and lamps build 5,
which the first run's log led to, are in the plan, stage 5, "Session 44"). What the game showed there:
- Lamps: 236-237 local lights drawn every frame (the most yet; Kalm's view 7, the market's 18), 115,000-124,000 light
  draws in a 10 s window at 48 fps. The 64 nearest lit the probes for 0.074 ms (the rays 0.465 ms against 0.393).
- The check named one prop in every window, nearer than the game's depth on 10% of its samples: a potted palm about
  1.8 m from the camera, in the corner of the view (`check_37.png`: ours shows its fronds over the floor, the game's
  depth the floor behind them). The game takes props this near the camera out of its view and still draws them into
  its sun's shadow passes, where our batch takes them, so the palm is in our scene (its shadow and occlusion as in the
  game's world: the game's own shadow keeps it too). Not a capture fault; a check naming a prop within a couple of
  metres of the camera is this.

## Session 45 (2026-11-23 12:45-12:48, 485ed24): the screen probes in game

Build 13, GiMode 4, at the ship's deck by the Midship Market at sunset (the user's spot), an open A/B by F1 (the screen
probes or the probes alone, the label naming which); its measures are in the plan (stage 5, "Session 45"). What the
game showed:
- The screen probes were made at the first SampleGI's dispatch after F2, for a view rect of 1920 x 1080 (DLSS
  Performance at 4K), and ran every frame (512 of 512 dispatches in a window at about 51 fps). The composite took
  each clone as the light switched (kOurs for the screen probes, kProbes for the probes alone).
- Their passes cost 2.07 ms there against the probes' own pixels' light 0.25 ms; offline the same settings took
  1.03 ms on the market's capture and 1.64 ms on Kalm's: the deck's view costs more a ray.

## The plan's first designs, as they were (2026-11-08 to 2026-11-21)

Moved here verbatim from `docs/plan.md` on 2026-11-15 when superseded (the plan keeps the designs as built), and on
2026-11-21 stage 4's first header.

### The first stage 1 design and its progress notes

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

### The first environment capture design (draft)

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

### The capture's in-game design: its old header, TLAS and check lines, and its status notes

**Stage 1 in game: the capture (design, 2026-11-08).** Replaces steps 1-2 of the draft above. The facts it rests on
- *TLAS:* for the check, at a base pass close: the instance pass over every captured group's control points (prefab to
  BLAS through a table; prefabs without a BLAS inactive; the offset from the base pass's own $Globals and View), then
  the TLAS build. Every frame once stage 2 needs it.
- *The check* (`src/depth_check.hlsl`): once per log window at a base pass close. The scene depth is D32S8 and the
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

### Characters and props: the old header, props and characters lines, the check's old place and status notes

**Stage 1 in game: characters and props (design, 2026-11-08).** The facts are in `docs/recon.md` ("Characters and
- *Props:* the geometry pass and one BLAS per section when the section is new (and again when its fingerprint,
  checked at the surveys of every dispatch, changes); BLASes kept while drawn and dropped least recently used past
  their budget. Instances every frame: a dispatch per prop draw reads each instance's primitive ID and `LocalToWorld`
  (GPU scene rows 0-3 of 28) and `View_PreViewTranslation`, as the vertex shader does, and writes its instance.
- *Characters:* every frame the geometry pass skins each drawn section into the soup and writes its instance
  (`Primitive_LocalToWorld` plus `View_PreViewTranslation`); a BLAS per section is built when the section is new
  (allow update) and refit every frame after, rebuilt now and then. Sections not drawn for a while are dropped.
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

### The stage checklists as they were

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

### The stage 2 design draft (its live parts are in the plan)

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

### Stage 2 in game: its old header and session 14's pass

**Stage 2 in game (built 2026-11-14, stage 2 build 1).** The facts (Kalm, `tools/rdc_lighting_state.py`,
- *Session 14 pass:* the log shows our pass on every sun draw in the open world (sun draws = our passes, skips with
  understood reasons only), no character lists late and no sections waiting for an unsubmitted list in steady play,
  the views' frame index read, no pipeline left alone for its View layout, the checks against the sun's scene (none
  dropped) and within 1% as in session 13 (97-99.7%); the user sees ray-traced shadows
  (Delete switches): contact shadows under feet and props, leaf-shaped palm shadows, no acne or light leaks, hair not
  speckled, characters' shadows moving with them; the GPU time of the scene and pass in the log, and the frame rate
  with ours against the game's at the same spot; no hang, no flicker between ours and the game's, a clean exit.

### Stage 4's first header (moved 2026-11-21, when stage 4 was built)

**Stage 4: materials at hit points** (needed for GI and reflections). Decide from stage 0 and 1 facts between:
(a) baking each mesh's material into UV-space textures with the game's own pixel shaders (our mesh shader puts the
mesh in UV space and feeds the game's pixel shader, which writes its G-buffer into our textures); (b) a world-space
cache filled from the G-buffer where surfaces were seen; (c) a constant per material. Check: base colour returned at
hits against the G-buffer for primary rays (P3R's check: median difference below 0.02).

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
