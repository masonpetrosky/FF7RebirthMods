// Our pass at one of the game's environment passes (game_passes.hpp; docs/plan.md, "Stage 1 in game: the capture"):
// reads that dispatch's work list and per-group arrays through the game's own descriptors, declared exactly as the
// game's shader declares them (same registers, view types and strides; the classifier checked the game's side).
// Compiled once per pass kind (KIND). Our own resources live in register space 99.
//   Clear:    zeroes this dispatch's survey record.
//   Mark:     the dispatch's work list, read exactly as the game's shader reads it, marks the array elements (rendering
//             groups) it references, and all the elements the game says the batch has (held_groups), drawn or not: a
//             group out of view or hidden is a wall to our rays all the same (docs/recon.md, "The level at once").
//             Only marked elements are ever read below: one past the batch's count may be a stale descriptor, and
//             reading one can hang the GPU. Elements past 63 are counted, never marked.
//   Describe: per marked element its fingerprint (a hash of its control points: their count, stride and first 64
//             records; the same in every pass of the group) and its arrays' sizes (GetDimensions).
//   Copy:     for each copy request (a fingerprint and destinations in our arena), the arrays of the marked element
//             with that fingerprint, if its sizes are the requested ones and the request is not done yet.
//   Finish:   marks the requests copied here as done (their status words in the arena), so later dispatches skip them.
// The masked prepass (KIND_MASKED) has its own requests: ClaimMasks and CopyMasks capture the masks its batch reads
// (see "Masks" near the end). At a base pass dispatch whose pixel shader binds the materials, KIND_ALBEDO's
// ClaimAlbedo and CopyAlbedo capture the base colour and metallic of the materials its batch draws (see "Albedo" at
// the end; stage 4). At the environment's shadow depth mesh passes (KIND_SHADOW_MESH) the base pass's survey and decode
// run as they are, but for the batch (from entry 0; an entry's group its element as it is), the counts' place
// ($Globals +432) and the groups' origins (MassiveEnvironmentCullingGroups +4096); the texture coordinates are read
// only when the dispatch has a verified UV layout (else the UVs are zero).
// A status word is done for a request when it holds that request's ticket (+60 in the request; never 0), so the CPU can
// give a word to a new request, with a new ticket, without clearing it first.
// Reads through the game's descriptors are bounds-checked by the views; our own buffers are root descriptors, so
// every write into them is checked here against the sizes the CPU gave.
// SPDX-License-Identifier: MIT

#ifndef KIND
#define KIND 1
#endif
#define KIND_CULLING 1
#define KIND_LOD 2
#define KIND_MESHLET 3
#define KIND_BASE 4
#define KIND_MASKED 5
#define KIND_ALBEDO 6
#define KIND_SHADOW_MESH 7

struct ControlPoint { uint w[8]; };     // 32 bytes
struct PrimitiveInfo { uint w[36]; };   // 144
struct MeshInfo { uint w[28]; };        // 112
struct LodGroup { uint w[16]; };        // 64
struct LodNode { uint w[104]; };        // 416
struct CullData { uint w[17]; };        // 68
struct GroupIndex { uint w[1]; };       // 4
struct Meshlet { uint w[4]; };          // 16

#if KIND == KIND_CULLING
Buffer<uint> NumCulledControlPointsSRV : register(t0, space0);
Buffer<uint> CulledControlPointsSRV : register(t1, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space2);
StructuredBuffer<PrimitiveInfo> PrimitiveInfosSRVs[] : register(t0, space3);
StructuredBuffer<MeshInfo> MeshInfosSRVs[] : register(t0, space4);
Buffer<uint> CurrentMeshMipIndicesSRVs[] : register(t0, space6);
cbuffer MassiveEnvironmentCullingGroups : register(b2, space0) {  // the main view's: the groups' origins
  uint4 CullingGroupsPadding[256];
  float4 RenderDataPositions[128];  // +4096: float3 each, 16 bytes apart
};
cbuffer Globals : register(b0, space0) {
  uint4 GlobalsPadding[8];
  float4 ScreenSizeCullingParameters;  // +128: w the least size on screen the pass keeps, where z is 1
  uint4 GlobalsPadding2[16];
  uint4 BatchableCountsParameters;  // +400
  uint4 LodPadding[3];
  float4 LODParameters;  // +464: projection scale in pixels for the meshlet error comparison
};
#define ARRAYS 3  // after the control points: PrimitiveInfos, MeshInfos, CurrentMeshMipIndices
#elif KIND == KIND_LOD
Buffer<uint> RearrangedIndirectDispatchInstanceCountSRV : register(t0, space0);
StructuredBuffer<uint4> BatchedNodesSRV : register(t1, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space2);
StructuredBuffer<LodGroup> MeshletLODGroupsSRVs[] : register(t0, space8);
StructuredBuffer<LodNode> MeshletLODHierarchyNodesSRVs[] : register(t0, space10);
cbuffer Globals : register(b0, space0) {
  uint4 GlobalsPadding[25];
  uint4 BatchableCountsParameters;  // +400
};
#define ARRAYS 2  // LOD groups, hierarchy nodes
#elif KIND == KIND_MESHLET
Buffer<uint> RearrangedIndirectDispatchInstanceCountSRV : register(t1, space0);
StructuredBuffer<uint4> BatchedNodesSRV : register(t2, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space2);
StructuredBuffer<CullData> CullDataSRVs[] : register(t0, space7);
StructuredBuffer<GroupIndex> MeshletGroupIndicesSRVs[] : register(t0, space9);
cbuffer Globals : register(b0, space0) {
  uint4 GlobalsPadding[26];
  uint4 BatchableCountsParameters;  // +416 in this pass
};
#define ARRAYS 2  // cull data, group indices
#elif KIND == KIND_MASKED
Buffer<uint2> BatchedMeshletsSRV : register(t0, space0);
Buffer<uint> BatchedMeshletsOffset0 : register(t1, space0);
Buffer<uint> RearrangedIndirectDispatchMeshInstanceCountSRV : register(t2, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space1);
Texture2D<float4> MaterialTextures[] : register(t0, space21);  // the pixel shader's: one mask per material slot
cbuffer Globals : register(b0, space0) {
  float4 MassiveEnvironmentOrigin;  // +0
  uint4 GlobalsPadding[24];
  uint4 MassiveEnvironmentCounts;  // +400: x the first group's number, y the batch
};
cbuffer MassiveEnvironmentCullingGroups : register(b2, space0) {
  uint4 RenderDataCounters[128];  // per element: z the group's first mask slot
};
cbuffer PixelGlobals : register(b3, space0) {  // the pixel shader's own $Globals
  float4 PixelOrigin;
  uint4 PixelCounts;  // +16: x the slots the game's pixel shader clamps a mask index to
};
#define ARRAYS 0  // the control points alone (fingerprints)
#elif KIND == KIND_ALBEDO
Buffer<uint2> BatchedMeshletsSRV : register(t0, space0);
Buffer<uint> BatchedMeshletsOffset0 : register(t1, space0);
Buffer<uint> RearrangedIndirectDispatchMeshInstanceCountSRV : register(t2, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space1);
Texture2D<float4> MaterialTextures[] : register(t0, space21);  // the pixel shader's: this dispatch's own table
StructuredBuffer<MeshInfo> MaterialInfosSRVs[] : register(t0, space22);  // the pixel shader's: 112 bytes a material
cbuffer Globals : register(b0, space0) {  // the mesh shader's $Globals
  float4 MassiveEnvironmentOrigin;  // +0
  uint4 GlobalsPadding[24];
  uint4 MassiveEnvironmentCounts;  // +400: x the first group's number, y the batch
};
cbuffer MassiveEnvironmentRenderingGroups : register(b2, space0) {
  float4 RenderDataPositions[128];  // float3 each, 16 bytes apart
  uint4 RenderDataOffsets[128];     // +2048: x the group's first texture (the mesh shader passes 12 bits of it)
};
cbuffer PixelGlobals : register(b3, space0) {  // the pixel shader's own $Globals
  uint4 PixelPadding[2];
  uint4 BatchedCounterLimits;  // +32: x the groups, z the first textures: the pixel shader's clamps
};
#define ARRAYS 0  // the control points alone (fingerprints)
#elif KIND == KIND_SHADOW_MESH
Buffer<uint2> BatchedMeshletsSRV : register(t0, space0);
Buffer<uint> RearrangedIndirectDispatchMeshInstanceCountSRV : register(t1, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space1);
StructuredBuffer<Meshlet> MeshletsSRVs[] : register(t0, space3);
Buffer<uint> UniqueVertexIndicesSRVs[] : register(t0, space4);
Buffer<uint> PrimitiveIndicesSRVs[] : register(t0, space5);
Buffer<float> PositionsSRVs[] : register(t0, space6);
Buffer<float2> TexcoordsSRVs[] : register(t0, space7);  // only in variants with a known UV layout
cbuffer Globals : register(b0, space0) {
  float4 MassiveEnvironmentOrigin;  // +0
  uint4 GlobalsPadding[26];         // MeshShaderUtilsShadowParams at +16, ...
  uint4 MassiveEnvironmentCounts;   // +432: y the batch
};
cbuffer MassiveEnvironmentCullingGroups : register(b2, space0) {  // the game's b2, or b3 in the deforming variant
  uint4 CullingGroupsPadding[256];
  float4 RenderDataPositions[128];  // +4096: float3 each, 16 bytes apart
};
#define ARRAYS 4  // meshlets, unique vertex indices, primitive indices, positions
#else
Buffer<uint2> BatchedMeshletsSRV : register(t0, space0);
Buffer<uint> BatchedMeshletsOffset0 : register(t1, space0);
Buffer<uint> RearrangedIndirectDispatchMeshInstanceCountSRV : register(t2, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space1);
StructuredBuffer<Meshlet> MeshletsSRVs[] : register(t0, space3);
Buffer<uint> UniqueVertexIndicesSRVs[] : register(t0, space4);
Buffer<uint> PrimitiveIndicesSRVs[] : register(t0, space5);
Buffer<float> PositionsSRVs[] : register(t0, space6);
Buffer<float2> TexcoordsSRVs[] : register(t0, space7);  // R16G16_FLOAT, one or two pairs per vertex
cbuffer Globals : register(b0, space0) {
  float4 MassiveEnvironmentOrigin;  // +0
  uint4 GlobalsPadding[24];
  uint4 MassiveEnvironmentCounts;  // +400
};
cbuffer MassiveEnvironmentRenderingGroups : register(b2, space0) {
  float4 RenderDataPositions[128];  // float3 each, 16 bytes apart
};
#define ARRAYS 4  // meshlets, unique vertex indices, primitive indices, positions
#endif

RWByteAddressBuffer Survey : register(u0, space99);
RWByteAddressBuffer Arena : register(u1, space99);
ByteAddressBuffer Requests : register(t0, space99);

cbuffer Ours : register(b0, space99) {
  uint survey_offset;   // this dispatch's survey record in Survey
  uint request_count;
  uint arena_bytes;     // the arena's size: every write is checked against it
  uint list_capacity;   // most work entries scanned
  uint soup_total;      // base pass: the soup buffer's size in triangles: every write is checked against it
  uint copies_bytes;    // base pass decode: our copies' size (Copies): every read is checked against it
  uint uv_sets;         // half2 entries per vertex in this draw, zero when unavailable
  uint decode_request;  // zero-based slot in the mixed batch (Mark: the groups the batch holds, held_groups)
  uint groups_x;        // groups per row of this request's decode dispatch
  uint residency_offset, residency_bytes, watch_count;
};

static const uint kElements = 64;
static const uint kHeader = 64;              // bytes: see the layout below
static const uint kElementRecord = 64;       // bytes per element
static const uint kRequestStatus = 32;       // bytes per request
static const uint kRequestSlots = 32;
static const uint kRequestRecord = 64;       // bytes per request in Requests
static const uint kNotFound = 0xFFFFFFFFu;

// Survey record (survey_offset + ...):
//   header  +0 kind, +4 work count as the game reads it, +8 entries scanned, +12 entries past element 63,
//           +16 marked mask (two words), +24 the dispatch's group base (base pass: Counts.x; meshlet pass:
//           BatchableCountsParameters.y; global group = base + element; culling, LOD: 0), +28 Counts.y (base pass)
//           or BatchableCountsParameters' count index (chains), +32 least size and +36 LOD scale (culling),
//           +40 the mask of those the work list references alone
//   element e at +64 + 64 e: fingerprint (two words), control point count and stride, then per array its element
//           count and stride (structured; typed buffers: stride 0); culling pass: +40 a hash of the resident mips;
//           culling, base and shadow mesh passes: +48 the group's origin (three floats; the CPU takes the culling
//           and base passes' alone: a shadow view's may differ)
//   request r at +64 + 64 * 64 + 32 r: element found (or ~0), status (0 not here, 1 copied or done, 2 sizes differ,
//           3 already done, 4 destination out of the arena, 5 resident mips changed), then (base pass decode requests) +8 six counters
//   inspection at kRangesAt + 20 r: inverted minimum, exclusive end of tile zero, exclusive
//   end across all tiles and an order-sensitive checksum of the first tile's indices, then verified owned UVs.
uint ElementAt(uint e) { return survey_offset + kHeader + e * kElementRecord; }
uint RequestStatusAt(uint r) { return survey_offset + kHeader + kElements * kElementRecord + r * kRequestStatus; }

uint Hash(uint x) {  // lowbias32
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

static const uint kRangesAt = kHeader + kElements * kElementRecord + kRequestSlots * kRequestStatus;
static const uint kSurveyBytes = kRangesAt + kRequestSlots * 20;

// ---------------------------------------------------------------------------------------------------------------
// Clear (one thread per dword), then Mark (dispatched as (64, 1, 1)): every thread scans every 4096th entry.

[numthreads(64, 1, 1)] void Clear(uint3 thread : SV_DispatchThreadID) {
  if (thread.x * 4 < kSurveyBytes) Survey.Store(survey_offset + thread.x * 4, 0);
}

void MarkElement(uint element) {
  uint previous;
  if (element < kElements) {
    Survey.InterlockedOr(survey_offset + 16 + (element / 32) * 4, 1u << (element % 32), previous);
    Survey.InterlockedOr(survey_offset + 40 + (element / 32) * 4, 1u << (element % 32), previous);
  } else
    Survey.InterlockedAdd(survey_offset + 12, 1, previous);
}

#if KIND == KIND_BASE || KIND == KIND_MASKED || KIND == KIND_ALBEDO
// The batch's first entry: the prepass keeps four offsets per batch, the base pass one.
uint BatchFirst() {
#if KIND == KIND_MASKED
  return BatchedMeshletsOffset0[MassiveEnvironmentCounts.y * 4];
#else
  return BatchedMeshletsOffset0[MassiveEnvironmentCounts.y];
#endif
}
#endif

// The work list as the game's shader reads it: count, then entry i -> element.
uint WorkCount() {
  uint available = 0;
#if KIND == KIND_CULLING
  CulledControlPointsSRV.GetDimensions(available);
  const uint count = NumCulledControlPointsSRV[BatchableCountsParameters.w * 4];
#elif KIND == KIND_LOD
  uint stride;
  BatchedNodesSRV.GetDimensions(available, stride);
  const uint count = RearrangedIndirectDispatchInstanceCountSRV[BatchableCountsParameters.w];
#elif KIND == KIND_MESHLET
  uint stride;
  BatchedNodesSRV.GetDimensions(available, stride);
  const uint count = RearrangedIndirectDispatchInstanceCountSRV[BatchableCountsParameters.x];
#elif KIND == KIND_SHADOW_MESH
  BatchedMeshletsSRV.GetDimensions(available);
  const uint count = RearrangedIndirectDispatchMeshInstanceCountSRV[MassiveEnvironmentCounts.y];
#else
  BatchedMeshletsSRV.GetDimensions(available);
  const uint start = BatchFirst();
  const uint count = RearrangedIndirectDispatchMeshInstanceCountSRV[MassiveEnvironmentCounts.y];
  available = start <= available ? available - start : 0;
#endif
  return min(count, available);
}

// The element entry i references, or ~0 when it references none.
uint EntryElement(uint i) {
#if KIND == KIND_CULLING
  return CulledControlPointsSRV[i] >> 24;
#elif KIND == KIND_LOD || KIND == KIND_MESHLET
  return BatchedNodesSRV[i].y >> 24;
#elif KIND == KIND_SHADOW_MESH
  return BatchedMeshletsSRV[i].x >> 24;  // as the game's shadow mesh shader: the element itself
#else
  const uint global = BatchedMeshletsSRV[BatchFirst() + i].x >> 24;
  return global >= MassiveEnvironmentCounts.x ? global - MassiveEnvironmentCounts.x : kNotFound;
#endif
}

[numthreads(64, 1, 1)] void Mark(uint3 thread : SV_DispatchThreadID) {
  const uint count = WorkCount();
  const uint scanned = min(count, list_capacity);
  // (A thread an element: the dispatch is 64 groups of 64.)
  const uint held_groups = decode_request;  // the game's own count of the batch's groups (survey.hpp, held)
  if (thread.x < min(held_groups, kElements)) {
    uint previous;
    Survey.InterlockedOr(survey_offset + 16 + (thread.x / 32) * 4, 1u << (thread.x % 32), previous);
  }
  if (thread.x == 0) {
#if KIND == KIND_CULLING
    const uint raw = NumCulledControlPointsSRV[BatchableCountsParameters.w * 4], index = BatchableCountsParameters.w;
#elif KIND == KIND_LOD
    const uint raw = RearrangedIndirectDispatchInstanceCountSRV[BatchableCountsParameters.w],
               index = BatchableCountsParameters.w;
#elif KIND == KIND_MESHLET
    const uint raw = RearrangedIndirectDispatchInstanceCountSRV[BatchableCountsParameters.x],
               index = BatchableCountsParameters.x;
#else
    const uint raw = RearrangedIndirectDispatchMeshInstanceCountSRV[MassiveEnvironmentCounts.y],
               index = MassiveEnvironmentCounts.y;
#endif
    Survey.Store(survey_offset, KIND);
    Survey.Store2(survey_offset + 4, uint2(raw, scanned));
#if KIND == KIND_BASE || KIND == KIND_MASKED || KIND == KIND_ALBEDO || KIND == KIND_SHADOW_MESH
    Survey.Store2(survey_offset + 24, uint2(MassiveEnvironmentCounts.x, index));
#elif KIND == KIND_MESHLET
    Survey.Store2(survey_offset + 24, uint2(BatchableCountsParameters.y, index));  // added to the local group
#elif KIND == KIND_CULLING
    const bool primary = ScreenSizeCullingParameters.z == 1;
    Survey.Store4(survey_offset + 24, uint4(0, index, primary ? asuint(ScreenSizeCullingParameters.w) : 0,
                                          primary ? asuint(LODParameters.x) : 0));
#else
    Survey.Store2(survey_offset + 24, uint2(0, index));
#endif
  }
  for (uint i = thread.x; i < scanned; i += 64 * 64) {
    const uint element = EntryElement(i);
    if (element != kNotFound) MarkElement(element);
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Describe: one group of 64 threads per element.

groupshared uint g_sum;
groupshared uint g_xor;
#if KIND == KIND_CULLING
groupshared uint g_mips_sum;  // the resident mips' hash
groupshared uint g_mips_xor;
groupshared uint g_watch;  // the watch on the group (survey.hpp, ResidencyWatch), kNotFound: none
groupshared uint g_lost;   // the meshes whose finest resident mip is coarser than in the watched copy

uint WatchAt(uint w) { return kRequestSlots * kRequestRecord + w * 24; }
#endif

bool Marked(uint element) {
  const uint mask = Survey.Load(survey_offset + 16 + (element / 32) * 4);
  return element < kElements && (mask & (1u << (element % 32))) != 0;
}

uint2 StructuredSize(uint which, uint element) {
  uint count = 0, stride = 0;
#if KIND == KIND_CULLING
  if (which == 0) PrimitiveInfosSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
  if (which == 1) MeshInfosSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
  if (which == 2) CurrentMeshMipIndicesSRVs[NonUniformResourceIndex(element)].GetDimensions(count);
#elif KIND == KIND_LOD
  if (which == 0) MeshletLODGroupsSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
  if (which == 1) MeshletLODHierarchyNodesSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
#elif KIND == KIND_MESHLET
  if (which == 0) CullDataSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
  if (which == 1) MeshletGroupIndicesSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
#elif KIND == KIND_MASKED || KIND == KIND_ALBEDO
#else
  if (which == 0) MeshletsSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
  if (which == 1) UniqueVertexIndicesSRVs[NonUniformResourceIndex(element)].GetDimensions(count);
  if (which == 2) PrimitiveIndicesSRVs[NonUniformResourceIndex(element)].GetDimensions(count);
  if (which == 3) PositionsSRVs[NonUniformResourceIndex(element)].GetDimensions(count);
#endif
  return uint2(count, stride);
}

[numthreads(64, 1, 1)] void Describe(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint element = group.x;
  if (!Marked(element)) return;  // uniform per group
  uint count, stride;
  ControlPointsSRVs[NonUniformResourceIndex(element)].GetDimensions(count, stride);
  if (thread.x == 0) {
    g_sum = 0;
    g_xor = 0;
#if KIND == KIND_CULLING
    g_mips_sum = 0;
    g_mips_xor = 0;
    g_watch = kNotFound;
    g_lost = 0;
#endif
  }
  GroupMemoryBarrierWithGroupSync();
  if (thread.x < min(count, 64u)) {
    const ControlPoint cp = ControlPointsSRVs[NonUniformResourceIndex(element)][thread.x];
    uint h = Hash(thread.x * 0x9E3779B9u + 1);
    [unroll] for (uint k = 0; k < 8; ++k) h = Hash(h ^ cp.w[k]);
    uint previous;
    InterlockedAdd(g_sum, h, previous);
    InterlockedXor(g_xor, Hash(h + 0x632BE5ABu), previous);
  }
  GroupMemoryBarrierWithGroupSync();
  const uint2 fingerprint = uint2(Hash(g_sum ^ Hash(count)), Hash(g_xor ^ Hash(stride + 0x85EBCA6Bu)));
#if KIND == KIND_CULLING
  // The resident mips change as streaming refines or coarsens a group: their hash tells the CPU to copy and cut again.
  // A generation being built was cut from an older copy of them. A mesh whose mips became finer since changes nothing
  // it takes from the game's mesh pool; one that lost the mip it was cut from may already have given its place there
  // to another. The meshes so lost are counted, and a decode of this frame is refused by its ticket: the CPU's word
  // can come a frame too late. (Seen twice the ticket is only refused again, never offered anew.)
  uint previous;
  for (uint w = thread.x; w < watch_count; w += 64)
    if (all(Requests.Load2(WatchAt(w)) == fingerprint)) InterlockedMin(g_watch, w, previous);
  GroupMemoryBarrierWithGroupSync();
  const uint mips = StructuredSize(2, element).x;
  const bool watched = g_watch != kNotFound;
  const uint4 watch = watched ? Requests.Load4(WatchAt(g_watch) + 8) : uint4(0, 0, 0, 0);
  const bool alike = watched && watch.y == mips && watch.x <= arena_bytes && mips <= (arena_bytes - watch.x) / 4;
  for (uint i = thread.x; i < mips; i += 64) {
    const uint mip = CurrentMeshMipIndicesSRVs[NonUniformResourceIndex(element)][i];
    const uint h = Hash(Hash(i + 0x27D4EB2Fu) ^ mip);
    InterlockedAdd(g_mips_sum, h, previous);
    InterlockedXor(g_mips_xor, Hash(h + 0x165667B1u), previous);
    if (alike && mip > Arena.Load(watch.x + i * 4)) InterlockedAdd(g_lost, 1, previous);
  }
  GroupMemoryBarrierWithGroupSync();
#endif
  if (thread.x == 0) {
    const uint at = ElementAt(element);
    Survey.Store4(at, uint4(fingerprint, count, stride));
    [unroll] for (uint a = 0; a < ARRAYS; ++a) Survey.Store2(at + 16 + a * 8, StructuredSize(a, element));
#if KIND == KIND_CULLING
    const uint lost = alike ? g_lost : max(mips, 1);  // (a table of another size: all of it)
    if (watched && lost != 0 && watch.z < residency_bytes)
      Survey.InterlockedExchange(residency_offset + watch.z, watch.w, previous);
    Survey.Store2(at + 40, uint2(g_mips_sum, g_mips_xor));
    Survey.Store4(at + 48, uint4(asuint(RenderDataPositions[element].xyz),  // the culling groups' +4096 + 16 element
                                 watched ? 0x80000000u | lost : 0));
#elif KIND == KIND_BASE || KIND == KIND_SHADOW_MESH
    // As the mesh shader: the rendering groups' +16 element (base pass), the culling groups' +4096 + 16 element.
    Survey.Store3(at + 48, asuint(RenderDataPositions[element].xyz));
#elif KIND == KIND_MASKED
    Survey.Store(at + 16, RenderDataCounters[element].z);  // the group's first mask slot
#endif
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Copy: dispatched as (256, requests * (ARRAYS + 1)); group.y = request * (ARRAYS + 1) + array (0 the control points).

// Request record r in Requests (+r * 64): fingerprint (two words), array mask (bit a), status word offset in the
// arena; then per array (control points first) its destination offset in the arena (+16 + 4 a) and its expected
// element count (+40 + 4 a); +60 the ticket.
uint FindElement(uint2 fingerprint) {
  for (uint e = 0; e < kElements; ++e)
    if (Marked(e) && all(Survey.Load2(ElementAt(e)) == fingerprint)) return e;
  return kNotFound;
}

uint2 ArraySize(uint a, uint element) {  // a = 0: the control points
  if (a == 0) return Survey.Load2(ElementAt(element) + 8);
  return Survey.Load2(ElementAt(element) + 16 + (a - 1) * 8);
}

uint ArrayDwords(uint a, uint2 size) {
#if KIND == KIND_CULLING
  const uint per[4] = {8, 36, 28, 1};
#elif KIND == KIND_LOD
  const uint per[3] = {8, 16, 104};
#elif KIND == KIND_MESHLET
  const uint per[3] = {8, 17, 1};
#elif KIND == KIND_MASKED || KIND == KIND_ALBEDO
  const uint per[1] = {8};
#else
  const uint per[5] = {8, 4, 1, 1, 1};
#endif
  return size.x * per[a];
}

uint LoadDword(uint a, uint element, uint dword) {
  const uint e = NonUniformResourceIndex(element);
#if KIND == KIND_CULLING
  if (a == 0) return ControlPointsSRVs[e][dword / 8].w[dword % 8];
  if (a == 1) return PrimitiveInfosSRVs[e][dword / 36].w[dword % 36];
  if (a == 2) return MeshInfosSRVs[e][dword / 28].w[dword % 28];
  return CurrentMeshMipIndicesSRVs[e][dword];
#elif KIND == KIND_LOD
  if (a == 0) return ControlPointsSRVs[e][dword / 8].w[dword % 8];
  if (a == 1) return MeshletLODGroupsSRVs[e][dword / 16].w[dword % 16];
  return MeshletLODHierarchyNodesSRVs[e][dword / 104].w[dword % 104];
#elif KIND == KIND_MESHLET
  if (a == 0) return ControlPointsSRVs[e][dword / 8].w[dword % 8];
  if (a == 1) return CullDataSRVs[e][dword / 17].w[dword % 17];
  return MeshletGroupIndicesSRVs[e][dword].w[0];
#elif KIND == KIND_MASKED || KIND == KIND_ALBEDO
  return ControlPointsSRVs[e][dword / 8].w[dword % 8];
#else
  if (a == 0) return ControlPointsSRVs[e][dword / 8].w[dword % 8];
  if (a == 1) return MeshletsSRVs[e][dword / 4].w[dword % 4];
  if (a == 2) return UniqueVertexIndicesSRVs[e][dword];
  if (a == 3) return PrimitiveIndicesSRVs[e][dword];
  return asuint(PositionsSRVs[e][dword]);
#endif
}

// The request's state here: the element to copy from, or why not (status codes above).
uint2 RequestState(uint r) {
  const uint at = r * kRequestRecord;
  const uint status_word = Requests.Load(at + 12);
  if (status_word > arena_bytes - 4) return uint2(kNotFound, 4);
  if (Arena.Load(status_word) == Requests.Load(at + 60)) return uint2(kNotFound, 3);
  const uint element = FindElement(Requests.Load2(at));
  if (element == kNotFound) return uint2(kNotFound, 0);
  const uint mask = Requests.Load(at + 8);
  for (uint a = 0; a <= ARRAYS; ++a) {
    if ((mask & (1u << a)) == 0) continue;
    const uint2 size = ArraySize(a, element);
    if (size.x != Requests.Load(at + 40 + 4 * a)) return uint2(element, 2);
    const uint destination = Requests.Load(at + 16 + 4 * a), bytes = ArrayDwords(a, size) * 4;
    if (destination > arena_bytes || bytes > arena_bytes - destination) return uint2(element, 4);
  }
  return uint2(element, 1);
}

[numthreads(64, 1, 1)] void Copy(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint r = group.y / (ARRAYS + 1), a = group.y % (ARRAYS + 1);
  if (r >= request_count) return;
  const uint at = r * kRequestRecord;
  if ((Requests.Load(at + 8) & (1u << a)) == 0) return;
  const uint2 state = RequestState(r);
  if (state.y != 1) return;
  const uint dwords = ArrayDwords(a, ArraySize(a, state.x));
  const uint destination = Requests.Load(at + 16 + 4 * a);
  for (uint d = group.x * 64 + thread.x; d < dwords; d += 256 * 64)
    Arena.Store(destination + d * 4, LoadDword(a, state.x, d));
}

[numthreads(64, 1, 1)] void Finish(uint3 thread : SV_DispatchThreadID) {
  const uint r = thread.x;
  if (r >= request_count) return;
  const uint2 state = RequestState(r);
  Survey.Store2(RequestStatusAt(r), state);
  if (state.y == 1) Arena.Store(Requests.Load(r * kRequestRecord + 12), Requests.Load(r * kRequestRecord + 60));
}

// ---------------------------------------------------------------------------------------------------------------
// Base pass only: the decode through the game's own tables (decode_core.hlsli), for the groups this dispatch
// references. Decode requests (Requests, 64 bytes each): fingerprint (two words), mode (1 size, 2 decode), status word
// (in the arena: done when it holds the ticket, +60), then arena offsets: runs (16 bytes a mesh), entries (8 an entry),
// mesh triangles (4 a mesh), entry offsets (4 an entry), mesh bases (4 a mesh); the group's first triangle in the soup
// and its triangle count there; mesh count; entry count; then (+52) our copy of the group's cull data in Copies and
// its meshlet count (0: no bounds; build 3 (7c)). The counters go to the request's status block (+8).
//   SizeFromGame   (meshes / 64, requests): Size for mode 1 requests.
//   PlaceFromGame  (requests): mode 2: each mesh's first triangle within the group's soup (the sizes' prefix sum).
//   DecodeFromGame (groups_x, rows, 1): one mode 2 request, one group per entry.
//   DecodeFinish   (1): per request its outcome, and the status word of every request done here.
#if KIND == KIND_BASE || KIND == KIND_SHADOW_MESH
Buffer<float2> OwnedUvSRVs[] : register(t0, space100);  // only kOwned, in a private heap
RWByteAddressBuffer Soup : register(u2, space99);
RWByteAddressBuffer UvSoup : register(u3, space99);  // 12 bytes per soup slot: three half2 UVs
ByteAddressBuffer Copies : register(t1, space99);    // our copies: the requests' cull data (68 bytes a meshlet)

static uint s_element, s_runs, s_entries, s_mesh_triangles, s_entry_offsets, s_mesh_base, s_counters;
static uint s_cull, s_cull_count;

#include "capture/soup_map.hlsli"

// The map of the request's `total` triangles, behind the request records. False when they do not all lie in the soup.
bool LoadSoupMap(uint r, uint total) {
  bool ok = true;
  uint end = total;
  [unroll] for (uint n = 0; n < kSoupPieces; ++n) {
    const uint i = kSoupPieces - 1 - n;
    const uint2 piece = Requests.Load2(kRequestSlots * kRequestRecord + (r * kSoupPieces + i) * 8);
    s_soup_map[i] = piece;
    if (piece.x != kNotFound) {
      ok = ok && piece.x <= end && piece.y <= soup_total && end - piece.x <= soup_total - piece.y;
      end = piece.x;
    }
  }
  return ok && end == 0;
}

struct DecodeSizes {
  uint entry_count, meshlet_count, uvi_count, prim_count, vertex_count, mesh_count, soup_triangles, texcoord_count;
};

uint4 LoadMeshlet(uint meshlet) {
  const Meshlet m = MeshletsSRVs[NonUniformResourceIndex(s_element)][meshlet];
  return uint4(m.w[0], m.w[1], m.w[2], m.w[3]);
}
uint LoadUvi(uint index) { return UniqueVertexIndicesSRVs[NonUniformResourceIndex(s_element)][index]; }
uint LoadPrim(uint index) { return PrimitiveIndicesSRVs[NonUniformResourceIndex(s_element)][index]; }
uint3 LoadPosition(uint vertex) {
  const uint e = NonUniformResourceIndex(s_element);
  return uint3(asuint(PositionsSRVs[e][vertex * 3]), asuint(PositionsSRVs[e][vertex * 3 + 1]),
               asuint(PositionsSRVs[e][vertex * 3 + 2]));
}
// The view counts half2 entries. Check the vertex against complete records before
// forming the address of UV0, even when just the first pair of the last record fits.
bool HasUvs() { return uv_sets == 1 || uv_sets == 2; }
uint UvVertices(uint elements) { return uv_sets == 2 ? elements >> 1 : elements; }
uint Uv0Index(uint vertex) { return vertex * uv_sets; }
uint UvVertexCount(uint element) {
  uint elements;
  TexcoordsSRVs[NonUniformResourceIndex(element)].GetDimensions(elements);
  return UvVertices(elements);
}
uint LoadTexcoord(uint vertex) {
  // The view converts the game's halves to floats; converting back gives the same bits (a NaN stays a NaN).
  const float2 uv = TexcoordsSRVs[NonUniformResourceIndex(s_element)][Uv0Index(vertex)];
  return f32tof16(uv.x) | (f32tof16(uv.y) << 16);
}
uint2 LoadEntry(uint entry) { return Arena.Load2(s_entries + entry * 8); }
uint2 LoadRun(uint mesh) { return Arena.Load2(s_runs + mesh * 16); }
uint LoadEntryOffset(uint entry) { return Arena.Load(s_entry_offsets + entry * 4); }
void StoreEntryOffset(uint entry, uint value) { Arena.Store(s_entry_offsets + entry * 4, value); }
uint LoadMeshBase(uint mesh) { return Arena.Load(s_mesh_base + mesh * 4); }
void StoreMeshTriangles(uint mesh, uint value) { Arena.Store(s_mesh_triangles + mesh * 4, value); }
uint LoadMeshTriangles(uint mesh) { return Arena.Load(s_mesh_triangles + mesh * 4); }
float4 LoadMeshletBounds(uint meshlet) {
  return meshlet < s_cull_count ? asfloat(Copies.Load4(s_cull + meshlet * 68)) : float4(0, 0, 0, -1);
}
void StoreTriangle(uint slot, uint3 a, uint3 b, uint3 c) {
  const uint at = SoupSlot(slot) * 36;
  Soup.Store3(at, a);
  Soup.Store3(at + 12, b);
  Soup.Store3(at + 24, c);
}
void StoreTriangleUvs(uint slot, uint3 uvs) { UvSoup.Store3(SoupSlot(slot) * 12, uvs); }
uint3 LoadTriangleIndices(uint slot) { return UvSoup.Load3(SoupSlot(slot) * 12); }
void AddCounter(uint which, uint value) {
  uint previous;
  Survey.InterlockedAdd(s_counters + which * 4, value, previous);
}

#include "capture/decode_core.hlsli"

#ifndef DECODE_STEP
#define DECODE_STEP kTogether
#endif

// Whether `count` items of `size` bytes fit in the arena from `offset` (no overflow).
bool Fits(uint offset, uint count, uint size) { return offset <= arena_bytes && count <= (arena_bytes - offset) / size; }

// The request's state: 1 when it runs here (its group is referenced by this dispatch, it is not done yet and every range
// fits), else the status code (0 not here, 3 done before, 4 a range outside the arena or the soup, 5 changed residency). Sets the loads'
// statics and `s` when it runs.
uint SetUpRequest(uint r, uint mode, out DecodeSizes s, bool placed = false) {
  s = (DecodeSizes)0;
  const uint at = r * kRequestRecord;
  if (r >= request_count || Requests.Load(at + 8) != mode) return 0;
  const uint status_word = Requests.Load(at + 12);
  if (status_word > arena_bytes - 4) return 4;
  if (Arena.Load(status_word) == Requests.Load(at + 60)) return 3;
  uint element;
  if (placed) {
    const uint2 match = Survey.Load2(RequestStatusAt(r));
    if (match.y != 1) return match.y;
    element = match.x;
  } else {
    element = FindElement(Requests.Load2(at));
    if (element == kNotFound) return 0;
    // Place publishes this verdict to every dispatch (including the separate indices, positions and UVs).
    // Never touch a rejected mesh's streams or mark its ticket complete.
    if (mode == 2 && status_word < residency_bytes) {
      if (Survey.Load(residency_offset + status_word) == Requests.Load(at + 60)) return 5;
    }
  }
  const uint4 offsets = Requests.Load4(at + 16);  // runs, entries, mesh triangles, entry offsets
  const uint mesh_base = Requests.Load(at + 32);
  const uint3 rest = Requests.Load3(at + 40);  // soup triangles, mesh count, entry count
  const uint2 cull = Requests.Load2(at + 52);  // our copy of the cull data, its meshlet count
  if (!Fits(offsets.x, rest.y, 16) || !Fits(offsets.y, rest.z, 8) || !Fits(offsets.z, rest.y, 4) ||
      !Fits(offsets.w, rest.z, 4) || !Fits(mesh_base, rest.y, 4) ||
      (cull.y != 0 && (cull.x > copies_bytes || cull.y > (copies_bytes - cull.x) / 68)))
    return 4;
  if (mode == 2 && !LoadSoupMap(r, rest.x)) return 4;
  s_element = element;
  s_runs = offsets.x;
  s_entries = offsets.y;
  s_mesh_triangles = offsets.z;
  s_entry_offsets = offsets.w;
  s_mesh_base = mesh_base;
  s_cull = cull.x;
  s_cull_count = cull.y;
  s_counters = RequestStatusAt(r) + 8;
  s.entry_count = rest.z;
  s.meshlet_count = ArraySize(1, element).x;
  s.uvi_count = ArraySize(2, element).x;
  s.prim_count = ArraySize(3, element).x;
  s.vertex_count = ArraySize(4, element).x / 3;
  s.mesh_count = rest.y;
  s.soup_triangles = rest.x;
  s.texcoord_count = 0;  // none bound: the decode stores zero UVs
  [branch] if (placed && DECODE_STEP == kTogether && HasUvs()) s.texcoord_count = UvVertexCount(element);
  return 1;
}

[numthreads(64, 1, 1)] void SizeFromGame(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  DecodeSizes s;
  if (SetUpRequest(group.y, 1, s) != 1) return;
  const uint mesh = group.x * 64 + thread.x;
  if (mesh < s.mesh_count) SizeMesh(s, mesh);
}

[numthreads(1, 1, 1)] void PlaceFromGame(uint3 group : SV_GroupID) {
  DecodeSizes s;
  if (Requests.Load(group.x * kRequestRecord + 8) != 2) return;
  const uint state = SetUpRequest(group.x, 2, s);
  Survey.Store2(RequestStatusAt(group.x), uint2(state == 1 ? s_element : kNotFound, state));
  if (state != 1) return;
  uint total = 0;
  for (uint m = 0; m < s.mesh_count; ++m) {
    Arena.Store(s_mesh_base + m * 4, total);
    total += Arena.Load(s_mesh_triangles + m * 4);
  }
}

[numthreads(64, 1, 1)] void DecodeFromGame(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  DecodeSizes s;
  // After the position barrier, visit the group's triangles linearly. No meshlet walk, no in-place
  // index/UV alias. Only the gather reads the game's UV view. The publish reads our tile alone.
  if (DECODE_STEP == kUvs || DECODE_STEP == kPublish || DECODE_STEP == kInspect || DECODE_STEP == kOwned) {
    const uint at = decode_request * kRequestRecord;
    const uint status = RequestStatusAt(decode_request);
    const uint2 match = Survey.Load2(status);
    if (match.y != 1 || match.x >= kElements) return;
    const uint total = Requests.Load(at + 40);
    const uint local = group.x * 64 + thread.x;
    const uint first = groups_x, stage = watch_count;  // step-specific root constants 8 and 11
    if (!LoadSoupMap(decode_request, total) || first >= total || local >= total - first ||
        !Fits(stage, local + 1, 12)) return;
    const uint slot = SoupSlot(first + local) * 12;
    const uint scratch = stage + local * 12;
    const uint2 counts = Survey.Load2(status + 12);  // inactive and stored
    const bool stale = Survey.Load(status + 24) != 0;
    if (!stale && (counts.x > total || counts.y != total - counts.x)) return;
    if (DECODE_STEP == kPublish) {
      UvSoup.Store3(slot, Arena.Load3(scratch));
      return;
    }
    // Neither control may use a game SRV, even to query a dimension. Check the compiled DXIL.
    if (DECODE_STEP == kInspect || DECODE_STEP == kOwned) {
      uint3 sample_uv = 0;
      if (!stale && counts.y != 0) {
        const uint3 v = UvSoup.Load3(slot);
        if (all(v != kSkippedEntry)) {
          const uint dst = survey_offset + kRangesAt + decode_request * 20;
          if (DECODE_STEP == kOwned && HasUvs()) {
            const uint e = NonUniformResourceIndex(match.x);
            uint size;
            OwnedUvSRVs[e].GetDimensions(size);
            uint verified = 0;
            [unroll] for (uint k = 0; k < 3; ++k) {
              [branch] if (v[k] < UvVertices(size)) {
                const uint index = Uv0Index(v[k]);
                const float2 value = OwnedUvSRVs[e][index];
                sample_uv[k] = f32tof16(value.x) | (f32tof16(value.y) << 16);
                // Reassemble the element number from two normal, exactly representable halves.
                verified += uint(sample_uv[k] == (0x30002000u | (index & 4095u) | ((index >> 12) << 16)));
              }
            }
            const uint correct = WaveActiveSum(verified);
            if (WaveIsFirstLane()) Survey.InterlockedAdd(dst + 16, correct);
          }
          const uint end = WaveActiveMax(max(v.x, max(v.y, v.z))) + 1;
          if (WaveIsFirstLane()) Survey.InterlockedMax(dst + 8, end);
          if (first == 0) {
            const uint low = WaveActiveMin(min(v.x, min(v.y, v.z)));
            const uint hash = WaveActiveSum((v.x * 73856093u ^ v.y * 19349663u ^ v.z * 83492791u) * (local * 2 + 1));
            if (WaveIsFirstLane()) {
              Survey.InterlockedMax(dst, ~low);
              Survey.InterlockedMax(dst + 4, end);
              Survey.InterlockedAdd(dst + 12, hash);
            }
          }
        }
      }
      Arena.Store3(scratch, sample_uv);
      return;
    }
    uint3 uv = 0;
    // A stale generation is discarded. Never dereference even its good indices.
    [branch] if (HasUvs() && !stale && counts.y != 0) {
      s_element = match.x;
      const uint count = UvVertexCount(s_element);
      const uint3 indices = UvSoup.Load3(slot);
      [unroll] for (uint k = 0; k < 3; ++k) {
        [branch] if (indices[k] < count) uv[k] = LoadTexcoord(indices[k]);
      }
    }
    Arena.Store3(scratch, uv);
    return;
  }
  if (SetUpRequest(decode_request, 2, s, true) != 1) return;
  const uint e = group.y * groups_x + group.x;
  if (e < s.entry_count) DecodeEntry(s, e, thread.x, DECODE_STEP);
}

// Mode 8. Positions validated the vertex triples in UvSoup. Capture them in the
// exact primitive order of this generation before the UV pass replaces them.
// Keep deformation indices only for verified full-detail cuts in the matched generation.
[numthreads(64, 1, 1)] void WindMap(uint3 thread : SV_DispatchThreadID) {
  const uint i = thread.x, r = decode_request;
  if (i >= 59935 || r >= request_count || r >= kRequestSlots) return;
  const uint at = r * kRequestRecord;
  const uint status = RequestStatusAt(r);
  // Gongaga tree, prefab 15. Verify both material sections in the order used by this BLAS.
  if (all(Requests.Load2(at) == uint2(0x5471e927, 0x8d592a03))) {
    if (i >= 39522 || Survey.Load(status + 4) != 1 || Survey.Load(status + 24) != 0 ||
        Requests.Load(at + 8) != 2) return;
    const uint bases = Requests.Load(at + 32), dst = Requests.Load(at + 36), total = Requests.Load(at + 40);
    if (Requests.Load(at + 44) != 38 || !Fits(bases, 38, 4) || !dst || !Fits(dst, 39522, 12) ||
        !LoadSoupMap(r, total)) return;
    const uint3 run = Arena.Load3(bases + 30 * 4);
    if (run.x > total || total - run.x < 39522 || run.y != run.x + 22458 || run.z != run.x + 39522) return;
    const uint3 v = LoadTriangleIndices(run.x + i);
    const bool leaves = i >= 22458;
    const uint start = leaves ? 1271391 : 1244059;
    if (any(v < start) || any(v >= (leaves ? 1289967 : 1257527))) return;
    Arena.Store3(dst + i * 12, v - start + (leaves ? 13468 : 0));
    const uint h = Hash(Hash(Hash(v.x) ^ v.y) ^ v.z);
    const uint report = survey_offset + kRangesAt + r * 20;
    Survey.InterlockedAdd(report, 1);
    Survey.InterlockedAdd(report + (leaves ? 12 : 4), h);
    Survey.InterlockedXor(report + (leaves ? 16 : 8), h);
    return;
  }
  if (all(Requests.Load2(at) == uint2(0x038b8541, 0x4f0fe1a4))) {
    if (i >= 12753 || Survey.Load(status + 4) != 1 || Survey.Load(status + 24) != 0 ||
        Requests.Load(at + 8) != 2) return;
    const uint bases = Requests.Load(at + 32), dst = Requests.Load(at + 36), total = Requests.Load(at + 40);
    const uint meshes = Requests.Load(at + 44);
    if ((meshes != 27 && meshes != 30) || !Fits(bases, 27, 4) || !dst || !Fits(dst, 12753, 12) ||
        !LoadSoupMap(r, total)) return;
    const uint part = i < 3007 ? 0 : i < 11287 ? 1 : 2;
    const uint2 run = Arena.Load2(bases + 4 * uint3(7, 12, 13)[part]);
    if (run.x >= run.y || run.y > total || run.y - run.x != uint3(3007, 8280, 1466)[part]) return;
    const uint3 v = LoadTriangleIndices(run.x + i - uint3(0, 3007, 11287)[part]);
    const uint first = uint3(60724, 100083, 122585)[part];
    const uint report = survey_offset + kRangesAt + r * 20;
    if (any(v < first) || any(v >= first + uint3(1995, 11264, 1620)[part])) {
      Survey.InterlockedOr(report + 12, 1u << part);
      return;
    }
    Arena.Store3(dst + i * 12, v - first);
    Survey.InterlockedAdd(report + 4 * part, Hash(Hash(Hash(v.x) ^ v.y) ^ v.z));
    return;
  }
  if (Survey.Load(status + 4) != 1 || Survey.Load(status + 24) != 0 ||
      any(Requests.Load2(at) != uint2(0xfd778f3e, 0xa5196a80)) || Requests.Load(at + 8) != 2) return;
  const uint bases = Requests.Load(at + 32), dst = Requests.Load(at + 36), total = Requests.Load(at + 40);
  if (Requests.Load(at + 44) != 12 || !Fits(bases, 12, 4) || !dst || !Fits(dst, 59935, 12) ||
      !LoadSoupMap(r, total)) return;
  const uint3 run = Arena.Load3(bases + 8);
  if (run.x > total || total - run.x < 59935 || run.y != run.x + 50344 || run.z != run.x + 59935) return;
  const uint3 v = LoadTriangleIndices(run.x + i);
  const bool second = i >= 50344;
  const uint start = second ? 177560 : 93731;
  if (any(v < start) || any(v >= (second ? 182942 : 142833))) return;
  Arena.Store3(dst + i * 12, (v - start) + (second ? 49102 : 0));
  const uint h = Hash(Hash(Hash(v.x) ^ v.y) ^ v.z);
  const uint report = survey_offset + kRangesAt + r * 20;
  Survey.InterlockedAdd(report, 1);
  Survey.InterlockedAdd(report + (second ? 12 : 4), h);
  Survey.InterlockedXor(report + (second ? 16 : 8), h);
}

[numthreads(64, 1, 1)] void DecodeFinish(uint3 thread : SV_DispatchThreadID) {
  const uint r = thread.x;
  if (r >= request_count) return;
  // Only Finish publishes the ticket. Place already wrote the result for each decode.
  uint state;
  if (Requests.Load(r * kRequestRecord + 8) == 2) {
    const uint status = RequestStatusAt(r);
    state = Survey.Load(status + 4);
    if (state == 1 && Survey.Load(status + 24) == 0) {
      const uint2 counts = Survey.Load2(status + 12);
      const uint total = Requests.Load(r * kRequestRecord + 40);
      // Never publish a hole in the soup as usable geometry, on either path.
      if (counts.x > total || counts.y != total - counts.x)
        Survey.Store(status + 24, counts.x <= total && counts.y < total - counts.x ? total - counts.x - counts.y : 1);
    }
  } else {
    DecodeSizes s;
    state = SetUpRequest(r, 1, s);
    Survey.Store2(RequestStatusAt(r), uint2(state == 1 ? s_element : kNotFound, state));
  }
  if (state == 1) Arena.Store(Requests.Load(r * kRequestRecord + 12), Requests.Load(r * kRequestRecord + 60));
}
#endif

// ---------------------------------------------------------------------------------------------------------------
// Masks (KIND_MASKED; docs/plan.md, stage 0 "Foliage and other masked materials", design 2). Only the masks this
// dispatch's own batch reads are read: its entries name (element, material); the game reads mask slot
// RenderDataCounters[element].z + material, clamped to PixelCounts.x - 1, and so do we.
// Mask requests (64 bytes each in Requests, one per group a round): fingerprint (two words), +8 mode (3), +12 status
// word (the ticket once a dispatch found the group), +16 the group's records then sizes in the arena, +20 this
// round's claim list in the arena (kListBytes: count, the claims copied so far, 1 once a dispatch found the group, a
// word unused, kClaims (element, material) pairs, kClaims final records, kClaims previous records), +24 first slot,
// +28 the pool's slot count, +32 the reserved count (1..kClaims), +60 the ticket. A round runs in every dispatch of the list that draws its group
// (each draws only some of a group's materials, through tables of its own): each adds its own claims, copies them
// and moves the copied count on (2026-11-21: a round ran in the first such dispatch alone, so the others' materials
// were never claimed).
//   ClaimMasks (64): each entry of the batch whose group is requested claims its material when the table has no
//                    record yet or a sharper mip is now resident. Keep the previous record on overflow.
//   CopyMasks (kClaims, requests): each claim this dispatch made (past the copied count), its mask at the first mip no
//                    larger than kMaskSide, one bit a texel (at least 0.5: the game's shadow pass's test), into slot
//                    first + claim; its record into the table.
//   MasksFinish (1): per request its element (or not here); for every request found here its status word, its
//                    list marked found (the CPU moves a round that found nothing to another list), and its
//                    copied count moved to its claims.
// A record: 0 not captured (rays take it as opaque), kOpaque (every texel kept: the game's placeholder), kTransparent
// (none kept), kClaimed (in this list's round), or kMasked | (height - 1) << 21 | (width - 1) << 12 | slot.
#if KIND == KIND_MASKED || KIND == KIND_ALBEDO
static const uint kMaterials = 4096;  // material indices have 12 bits in the batched meshlets
static const uint kClaims = 64;
uint ReservedClaims(uint r) { return Requests.Load(r * kRequestRecord + 32); }
static const bool kMaskCapture = KIND == KIND_MASKED;
static const uint kListBytes = 16 + kClaims * (kMaskCapture ? 16 : 12);
static const uint kRecordClaimed = 0x80000000u;

#if KIND == KIND_MASKED
RWByteAddressBuffer Masks : register(u2, space99);
static const uint kSlotBytes = 32768;  // kMaskSide * kMaskSide bits
static const uint kMaskSide = 512;
static const uint kRecordOpaque = 0x40000000u;
static const uint kRecordTransparent = 0x40000001u;
static const uint kRecordMasked = 0xC0000000u;
#endif

// Whether `count` items of `size` bytes fit in the arena from `offset` (no overflow).
bool Fits(uint offset, uint count, uint size) { return offset <= arena_bytes && count <= (arena_bytes - offset) / size; }

// The request's table and list when they and its status word lie in the arena, and its round fits the pool.
bool MaterialRequest(uint r, out uint table, out uint list, out uint first_slot) {
  const uint at = r * kRequestRecord;
  table = Requests.Load(at + 16);
  list = Requests.Load(at + 20);
  first_slot = Requests.Load(at + 24);
  const uint slots = Requests.Load(at + 28);
  const uint reserved = ReservedClaims(r);
  return reserved != 0 && reserved <= kClaims && Requests.Load(at + 8) == (kMaskCapture ? 3 : 4) &&
         Fits(table, kMaterials, kMaskCapture ? 8 : 4) && Fits(list, 1, kListBytes) &&
         Fits(Requests.Load(at + 12), 1, 4) && first_slot <= slots && reserved <= slots - first_slot && slots <= (kMaskCapture ? 4096u : 65536u);
}

#if KIND == KIND_MASKED
// A material often first arrives at 64x64. Only grow the copy, including when the coarse level was
// completely opaque or transparent. The second half of the table remembers the extent of all three sorts.
uint3 MaskLevel(Texture2D<float4> mask) {
  uint width, height, levels;
  mask.GetDimensions(0, width, height, levels);
  uint mip = 0;
  while (mip + 1 < levels && max(width >> mip, height >> mip) > kMaskSide) ++mip;
  return uint3(clamp(uint2(width, height) >> mip, 1u, kMaskSide), mip);
}

uint MaskIndex(uint element, uint material) {
  return min(RenderDataCounters[element].z + material, max(PixelCounts.x, 1u) - 1);
}

#endif

void ClaimMaterials(uint3 thread) {
  const uint scanned = min(WorkCount(), list_capacity);
  const uint first = BatchFirst();
  for (uint i = thread.x; i < scanned; i += 64 * 64) {
    const uint2 entry = BatchedMeshletsSRV[first + i];
    const uint global = entry.x >> 24;
    if (global < MassiveEnvironmentCounts.x) continue;
    const uint element = global - MassiveEnvironmentCounts.x;
    if (element >= kElements || !Marked(element)) continue;
    const uint material = entry.y >> 20;
    const uint2 fingerprint = Survey.Load2(ElementAt(element));
    for (uint r = 0; r < request_count; ++r) {
      uint table, list, first_slot;
      if (!MaterialRequest(r, table, list, first_slot) || any(Requests.Load2(r * kRequestRecord) != fingerprint)) continue;
      uint previous;
      const uint at = table + material * 4;
      Arena.InterlockedCompareExchange(at, 0, kRecordClaimed, previous);
#if KIND == KIND_MASKED
      if (previous == kRecordClaimed) break;
      if (previous != 0) {
        const uint saved = Arena.Load(at + 4 * kMaterials);
        const uint2 old = uint2(saved & 65535, saved >> 16);
        if (max(old.x, old.y) >= kMaskSide) break;
        const uint slot = MaskIndex(element, material);
        const uint2 size = MaskLevel(MaterialTextures[NonUniformResourceIndex(slot)]).xy;
        if (all(size == old) || any(size < old)) break;
        uint found;
        Arena.InterlockedCompareExchange(at, previous, kRecordClaimed, found);
        if (found != previous) break;
      }
#else
      if (previous != 0) break;
#endif
      uint index;
      Arena.InterlockedAdd(list, 1, index);
      if (index < ReservedClaims(r)) {
        Arena.Store2(list + 16 + index * 8, uint2(element, material));
        if (kMaskCapture) Arena.Store(list + 16 + 12 * kClaims + index * 4, previous);
      } else {
        uint ignored;
        Arena.InterlockedExchange(at, previous, ignored);
      }
      break;
    }
  }
}

// Only consume this dispatch's claims. The decision must be uniform across the group.
bool ReadClaim(uint r, uint i, out uint table, out uint list, out uint slot, out uint2 claim) {
  table = list = slot = 0;
  claim = 0;
  uint first_slot;
  if (r >= request_count || !MaterialRequest(r, table, list, first_slot)) return false;
  if (i < Arena.Load(list + 4) || i >= min(Arena.Load(list), ReservedClaims(r))) return false;
  claim = Arena.Load2(list + 16 + i * 8);
  slot = first_slot + i;
  return true;
}

void FinishMaterials(uint r) {
  if (r >= request_count) return;
  uint table, list, first_slot;
  const uint element = MaterialRequest(r, table, list, first_slot) ? FindElement(Requests.Load2(r * kRequestRecord))
                                                                : kNotFound;
  Survey.Store2(RequestStatusAt(r), uint2(element, element != kNotFound ? 1 : 0));
  if (element == kNotFound) return;
  Arena.Store(Requests.Load(r * kRequestRecord + 12), Requests.Load(r * kRequestRecord + 60));
  Arena.Store(list + 4, min(Arena.Load(list), ReservedClaims(r)));  // the next dispatch copies only its own claims
  Arena.Store(list + 8, 1);
}
#endif

#if KIND == KIND_MASKED
[numthreads(64, 1, 1)] void ClaimMasks(uint3 thread : SV_DispatchThreadID) { ClaimMaterials(thread); }

groupshared uint g_all;  // AND of the mask's bits
groupshared uint g_any;  // OR
#include "capture/leaf_copy.hlsli"

[numthreads(256, 1, 1)] void CopyMasks(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint r = group.y, i = group.x;
  uint table, list, slot;
  uint2 claim;
  if (!ReadClaim(r, i, table, list, slot, claim)) return;
  const uint index = MaskIndex(claim.x, claim.y);
  Texture2D<float4> mask = MaterialTextures[NonUniformResourceIndex(index)];
  const uint3 level = MaskLevel(mask);
  const uint w = level.x, h = level.y, mip = level.z;
  if (Requests.Load(r * kRequestRecord + 36) != 0) {
    LeafCopy(mask, slot, Requests.Load(r * kRequestRecord + 28), level, thread.x);
    if (thread.x == 0 && g_leafWrites)
      Arena.InterlockedOr(list + 12, g_leafWrites << ((g_leafTag & 0x200u) != 0 ? 16u : 0u));
  }
  if (thread.x == 0) {
    g_all = 0xFFFFFFFFu;
    g_any = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  const uint texels = w * h, words = (texels + 31) / 32;
  uint all = 0xFFFFFFFFu, any_set = 0;
  for (uint word = thread.x; word < words; word += 256) {
    uint bits = 0, used = 0;
    for (uint b = 0; b < 32; ++b) {
      const uint t = word * 32 + b;
      if (t >= texels) break;
      used |= 1u << b;
      if (mask.Load(int3(t % w, t / w, mip)).x >= 0.5) bits |= 1u << b;
    }
    Masks.Store(slot * kSlotBytes + word * 4, bits);
    all &= bits | ~used;
    any_set |= bits;
  }
  uint previous;
  InterlockedAnd(g_all, all, previous);
  InterlockedOr(g_any, any_set, previous);
  GroupMemoryBarrierWithGroupSync();
  if (thread.x == 0) {
    const uint record = g_all == 0xFFFFFFFFu ? kRecordOpaque
                        : g_any == 0         ? kRecordTransparent
                                             : kRecordMasked | ((h - 1) << 21) | ((w - 1) << 12) | slot;
    Arena.Store(table + claim.y * 4, record);
    Arena.Store(table + (kMaterials + claim.y) * 4, w | (h << 16));
    Arena.Store(list + 16 + kClaims * 8 + i * 4, record);
  }
}

[numthreads(64, 1, 1)] void MasksFinish(uint3 thread : SV_DispatchThreadID) { FinishMaterials(thread.x); }
#endif

// ---------------------------------------------------------------------------------------------------------------
// Albedo (KIND_ALBEDO, stage 4; docs/plan.md "Stage 4", docs/recon.md "Session 28"), as the masks: only the materials
// this dispatch's own batch draws are read, through its own tables, as its pixel shader reads them: the material's
// record MaterialInfosSRVs[min(element, BatchedCounterLimits.x)][material] holds texture indices (+0 the base colour,
// +4 metallic) added to the group's first texture min(RenderDataOffsets[element].x & 4095, BatchedCounterLimits.z).
// Albedo requests (64 bytes each in Requests, one per group a round), laid out as the mask requests with mode 4: +16
// the group's table in the arena (kMaterials records), +20 the round's claim list (kListBytes), +24 the round's first
// tile in the pool, +28 the pool's tile count, +32 the reserved count.
//   ClaimAlbedo (64):           as ClaimMasks (the round in every dispatch that draws its group, as the masks').
//   CopyAlbedo (kClaims, requests): each claim this dispatch made (past the copied count), its base colour and
//                               metallic at the first mip no larger than kTileSide,
//                               read texel by texel at the tile's texel centres (a smaller mip: its nearest texel),
//                               into tile first + claim: per texel the base colour sRGB-encoded in 8 bits a channel
//                               (as the game's texture) and metallic in the top 8 bits; its record into the table.
//   AlbedoFinish (1):           as MasksFinish.
// A record: 0 not captured, kRecordClaimed (in this list's round), kRecordNone (no usable colour tile,
// learn from the G-buffer), or kRecordTile | tile.
#if KIND == KIND_ALBEDO
RWByteAddressBuffer Albedo : register(u2, space99);  // the tile pool: kTileBytes a tile

static const uint kTileSide = 64;
static const uint kTileBytes = kTileSide * kTileSide * 4;
static const uint kRecordTile = 0xC0000000u;
static const uint kRecordNone = 0x40000000u;  // captured: missing or uniformly white non-metal tile

[numthreads(64, 1, 1)] void ClaimAlbedo(uint3 thread : SV_DispatchThreadID) { ClaimMaterials(thread); }

// A texture's level no larger than kTileSide (its last when every one is larger) and that level's size.
uint3 TileLevel(Texture2D<float4> texture) {
  uint width, height, levels;
  texture.GetDimensions(0, width, height, levels);
  uint mip = 0;
  while (mip + 1 < levels && max(width >> mip, height >> mip) > kTileSide) ++mip;
  return uint3(mip, max(width >> mip, 1u), max(height >> mip, 1u));
}

float3 ToSrgb(float3 c) {
  c = saturate(c);
  return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1 / 2.4) - 0.055);
}

groupshared uint has_colour_data;

[numthreads(256, 1, 1)] void CopyAlbedo(uint3 group : SV_GroupID, uint3 thread : SV_GroupThreadID) {
  const uint r = group.y, i = group.x;
  uint table, list, tile;
  uint2 claim;
  if (!ReadClaim(r, i, table, list, tile, claim)) return;
  // The material's record as the pixel shader reads it: the group clamped, then the record at the material.
  const uint group_index = min(claim.x, BatchedCounterLimits.x);
  const MeshInfo info = MaterialInfosSRVs[NonUniformResourceIndex(group_index)][claim.y];
  const uint first_texture = min(RenderDataOffsets[claim.x].x & 4095u, BatchedCounterLimits.z);
  // A record without a base colour (-1, as its unused fields): learn without a tile. One
  // without metallic: metallic 0.
  const bool has_base = int(info.w[0]) >= 0, has_metallic = int(info.w[1]) >= 0;
  // A uniform white, non-metal tile cannot tell us the material tint. Let the same mesh
  // learn it from the G-buffer as when its base texture is absent. Keep every other tile.
  if (thread.x == 0) has_colour_data = 0;
  GroupMemoryBarrierWithGroupSync();
  uint different = 0;
  if (has_base) {
    Texture2D<float4> base = MaterialTextures[NonUniformResourceIndex(info.w[0] + first_texture)];
    Texture2D<float4> metallic = MaterialTextures[NonUniformResourceIndex((has_metallic ? info.w[1] : info.w[0]) +
                                                                         first_texture)];
    const uint3 bl = TileLevel(base), ml = TileLevel(metallic);
    for (uint t = thread.x; t < kTileSide * kTileSide; t += 256) {
      const float2 uv = (float2(t % kTileSide, t / kTileSide) + 0.5) / kTileSide;
      const float3 c = ToSrgb(base.Load(int3(min(uint2(uv * bl.yz), bl.yz - 1), bl.x)).rgb);
      const float m = has_metallic ? saturate(metallic.Load(int3(min(uint2(uv * ml.yz), ml.yz - 1), ml.x)).x) : 0;
      const uint4 q = uint4(round(float4(c, m) * 255));
      const uint packed = q.x | q.y << 8 | q.z << 16 | q.w << 24;
      different |= packed ^ 0x00ffffffu;
      Albedo.Store(tile * kTileBytes + t * 4, packed);
    }
  }
  if (different != 0) InterlockedOr(has_colour_data, different);
  GroupMemoryBarrierWithGroupSync();
  if (thread.x == 0) {
    const uint record = has_colour_data != 0 ? kRecordTile | tile : kRecordNone;
    Arena.Store(table + claim.y * 4, record);
    Arena.Store(list + 16 + kClaims * 8 + i * 4, record);
  }
}

[numthreads(64, 1, 1)] void AlbedoFinish(uint3 thread : SV_DispatchThreadID) { FinishMaterials(thread.x); }
#endif
