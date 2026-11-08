// Our pass at one of the game's environment passes (game_passes.hpp; docs/plan.md, "Stage 1 in game: the capture"):
// reads that dispatch's work list and per-group arrays through the game's own descriptors, declared exactly as the
// game's shader declares them (same registers, view types and strides; the classifier checked the game's side).
// Compiled once per pass kind (KIND). Our own resources live in register space 99.
//   Clear:    zeroes this dispatch's survey record.
//   Mark:     the dispatch's work list, read exactly as the game's shader reads it, marks the array elements (rendering
//             groups) it references. Only marked elements are ever read below: an element the dispatch does not
//             reference may be a stale descriptor, and reading one can hang the GPU. Elements past 63 are counted,
//             never marked.
//   Describe: per marked element its fingerprint (a hash of its control points: their count, stride and first 64
//             records; the same in every pass of the group) and its arrays' sizes (GetDimensions).
//   Copy:     for each copy request (a fingerprint and destinations in our arena), the arrays of the marked element
//             with that fingerprint, if its sizes are the requested ones and the request is not done yet.
//   Finish:   marks the requests copied here as done (their status words in the arena), so later dispatches skip them.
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
cbuffer Globals : register(b0, space0) {
  uint4 GlobalsPadding[25];
  uint4 BatchableCountsParameters;  // +400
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
#else
Buffer<uint2> BatchedMeshletsSRV : register(t0, space0);
Buffer<uint> BatchedMeshletsOffset0 : register(t1, space0);
Buffer<uint> RearrangedIndirectDispatchMeshInstanceCountSRV : register(t2, space0);
StructuredBuffer<ControlPoint> ControlPointsSRVs[] : register(t0, space1);
StructuredBuffer<Meshlet> MeshletsSRVs[] : register(t0, space3);
Buffer<uint> UniqueVertexIndicesSRVs[] : register(t0, space4);
Buffer<uint> PrimitiveIndicesSRVs[] : register(t0, space5);
Buffer<float> PositionsSRVs[] : register(t0, space6);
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
};

static const uint kElements = 64;
static const uint kHeader = 64;              // bytes: see the layout below
static const uint kElementRecord = 64;       // bytes per element
static const uint kRequestStatus = 32;       // bytes per request
static const uint kRequestRecord = 64;       // bytes per request in Requests
static const uint kNotFound = 0xFFFFFFFFu;

// Survey record (survey_offset + ...):
//   header  +0 kind, +4 work count as the game reads it, +8 entries scanned, +12 entries past element 63,
//           +16 referenced mask (two words), +24 the dispatch's group base (base pass: Counts.x; chains: 0),
//           +28 Counts.y (base pass) or BatchableCountsParameters' count index (chains)
//   element e at +64 + 64 e: fingerprint (two words), control point count and stride, then per array its element
//           count and stride (structured; typed buffers: stride 0); base pass: +48 the group's origin (three floats)
//   request r at +64 + 64 * 64 + 32 r: element found (or ~0), status (0 not here, 1 copied, 2 sizes differ,
//           3 already done, 4 destination out of the arena)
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

static const uint kSurveyBytes = kHeader + kElements * kElementRecord + 32 * kRequestStatus;

// ---------------------------------------------------------------------------------------------------------------
// Clear (dispatched as (21, 1, 1)), then Mark (dispatched as (64, 1, 1)): every thread scans every 4096th entry.

[numthreads(64, 1, 1)] void Clear(uint3 thread : SV_DispatchThreadID) {
  if (thread.x * 4 < kSurveyBytes) Survey.Store(survey_offset + thread.x * 4, 0);
}

void MarkElement(uint element) {
  uint previous;
  if (element < kElements)
    Survey.InterlockedOr(survey_offset + 16 + (element / 32) * 4, 1u << (element % 32), previous);
  else
    Survey.InterlockedAdd(survey_offset + 12, 1, previous);
}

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
#else
  BatchedMeshletsSRV.GetDimensions(available);
  const uint start = BatchedMeshletsOffset0[MassiveEnvironmentCounts.y];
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
#else
  const uint global = BatchedMeshletsSRV[BatchedMeshletsOffset0[MassiveEnvironmentCounts.y] + i].x >> 24;
  return global >= MassiveEnvironmentCounts.x ? global - MassiveEnvironmentCounts.x : kNotFound;
#endif
}

[numthreads(64, 1, 1)] void Mark(uint3 thread : SV_DispatchThreadID) {
  const uint count = WorkCount();
  const uint scanned = min(count, list_capacity);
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
#if KIND == KIND_BASE
    Survey.Store2(survey_offset + 24, uint2(MassiveEnvironmentCounts.x, index));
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
  if (thread.x == 0) {
    const uint at = ElementAt(element);
    Survey.Store4(at, uint4(Hash(g_sum ^ Hash(count)), Hash(g_xor ^ Hash(stride + 0x85EBCA6Bu)), count, stride));
    [unroll] for (uint a = 0; a < ARRAYS; ++a) Survey.Store2(at + 16 + a * 8, StructuredSize(a, element));
#if KIND == KIND_BASE
    Survey.Store3(at + 48, asuint(RenderDataPositions[element].xyz));  // as the mesh shader: b2 + 16 element
#endif
  }
}

// ---------------------------------------------------------------------------------------------------------------
// Copy: dispatched as (256, requests * (ARRAYS + 1)); group.y = request * (ARRAYS + 1) + array (0 the control points).

// Request record r in Requests (+r * 64): fingerprint (two words), array mask (bit a), status word offset in the
// arena; then per array (control points first) its destination offset in the arena (+16 + 4 a) and its expected
// element count (+40 + 4 a).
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
  if (status_word + 4 > arena_bytes || Arena.Load(status_word) != 0) return uint2(kNotFound, 3);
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
  if (state.y == 1) Arena.Store(Requests.Load(r * kRequestRecord + 12), 1);
}
