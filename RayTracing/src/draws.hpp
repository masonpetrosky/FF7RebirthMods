// Characters and props (docs/plan.md, "Stage 1 in game: characters and props"): the geometry pass of one section of
// a skinned or GPU scene draw, reading the game's own buffers, and its TLAS instances (draw_geometry.hlsl).
// The game's buffers are bound as root views, which have no bounds checks, so every size here is the bytes readable
// from the address given, and the shader checks every read against it.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::draws {

// InstanceMask bits of our TLAS instances. Rays that are the sun's (or a light's) ask for kCasters; the depth check
// asks for everything. A section the game never draws into its shadow maps (faces, eyes, lashes, its lamp posts:
// docs/recon.md, "What casts the game's shadows") is in the TLAS without kCasters. kStatic: the environment's alone
// (characters and props move): stage 5's probes trace it, so what walks past a probe does not make it flicker.
// kDynamic: characters and props alone (cleared on environment instances) so camera character checks skip static BVHs.
// kBodies: what casts of the people and creatures alone, on whom the lamps' scan finds none (lamp_scan.hlsl). A skinned
// mesh without skin, hair, fur or eyes is part of the set, as an aircraft's hull is (capture_internal.hpp, bodies_).
constexpr uint32_t kCasters = 0x01, kStatic = 0x02, kDynamic = 0x04, kBodies = 0x08, kOneSided = 0x80,
                   kAllInstances = 0xFF;

// A masked section's mask in the mask pool: the material's mask texture resampled to kMaskGrid x kMaskGrid bits
// (a slot of survey::kMaskSlotBytes), so its record is known without reading the texture's size.
constexpr uint32_t kMaskGrid = 512;

// Hair keeps its one-bit mask for all ordinary queries. Four more slots hold the same samples at four bits each
// for sunlight on skin and eyes (alpha.hlsli). All five are allocated and retired together.
constexpr uint32_t kHairMaskSlots = 5;

// A section with strands (draw_pipelines.hpp, DrawLayout::strands) has three such slots one after the other: its mask,
// where its strands are, and the atlas they are in (alpha.hlsli). kNoStrands: one cut out by its mask alone.
constexpr uint32_t kNoStrands = 0xFFFFFFFFu, kStrandsSlots = 3;

// One section's geometry: its indices and positions (and, for a character, its skin and bones).
struct Geometry {
  D3D12_GPU_VIRTUAL_ADDRESS indices = 0;  // 4-byte aligned, at or before the section's first index
  uint32_t index_byte_offset = 0;         // the first index's offset from `indices`
  uint32_t index_bytes = 0;               // bytes readable from `indices`
  uint32_t index_count = 0, index_size = 2;
  int32_t base_vertex = 0;
  D3D12_GPU_VIRTUAL_ADDRESS positions = 0;  // vertex buffer 0's view: float3, 12 bytes a vertex
  uint32_t vertex_count = 0;
  // Characters: vertex buffer 3's view and the byte offsets in it of the bone indices and weights (four uint8 and
  // four unorm8 each), the extra ones of eight influences 0xFF when there are none; BoneMatrices' descriptor.
  D3D12_GPU_VIRTUAL_ADDRESS skin = 0;
  uint32_t skin_stride = 0, skin_bytes = 0;
  uint32_t index_at = 0, weight_at = 4, extra_index_at = 0xFF, extra_weight_at = 0xFF;
  D3D12_GPU_DESCRIPTOR_HANDLE bones = {};
  // Masked sections: the first UV channel (R16G16_FLOAT, `uv_stride` bytes a vertex, from its offset in the vertex),
  // whose three values per triangle go to the UV soup beside its positions. 0: none.
  D3D12_GPU_VIRTUAL_ADDRESS uvs = 0;
  uint32_t uv_stride = 0, uv_bytes = 0;
};

// Where the section's triangles and its counters go (counters: kCounterBytes at `counters` + offset: fingerprint (two
// words), triangles stored inactive for a vertex out of range, bone rows out of range, the rows its bones' view holds,
// triangles stored inactive as none of the mesh's (build 3 (7): skinned far from their bind pose, or a prop's beyond
// any size), 1 when a prop's staged UVs were not there, and of a section judged here its triangles without a hole and
// those looked at).
constexpr uint32_t kCounterBytes = 36;
// A batch's guard list (build 3 (7)), cleared with its counters: how many instances had a transform far from a rigid
// one (placed nowhere), then the draw ring indices of the first kGuardEntries of them.
constexpr uint32_t kGuardEntries = 15, kGuardBytes = 4 + 4 * kGuardEntries;
struct Outputs {
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;     // 36 bytes a triangle
  D3D12_GPU_VIRTUAL_ADDRESS soup_uv = 0;  // 12 bytes a triangle (three half2), when the geometry has UVs
  // ... and of a section with strands, how far behind a vertex's first UVs those for its strands are: then the triangle
  // has two such pieces, the first UVs and the strands', and the section twice as many slots of the soup as triangles.
  uint32_t strands_at = kNoStrands;
  uint32_t soup_first = 0, soup_triangles = 0;
  D3D12_GPU_VIRTUAL_ADDRESS counters = 0;
  uint32_t counters_offset = 0;
  // Of a character's cut-out section (draw_geometry.hlsl, NoHole): the mask pool (a UAV) and its first slot there, and
  // whether to count the triangles without a hole (`judge`), or to part them from the others: those in the first half
  // of twice as many slots of the soup as triangles, the others in the second (`split`).
  D3D12_GPU_VIRTUAL_ADDRESS masks = 0;
  uint32_t mask_slot = 0;
  bool judge = false, split = false;
};

// What a prop's staging reads (RecordStageScene): its instances' primitive IDs (uint32, `id_stride` apart) and
// View_PrimitiveSceneData's descriptor, and its View for the translation.
struct SceneDraw {
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;
  D3D12_GPU_VIRTUAL_ADDRESS ids = 0;
  uint32_t id_stride = 4, id_bytes = 0, count = 0;
  D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
};

// A draw's staging slot (build 3 (5b)): what the game's descriptors and constant buffers held at its list's close,
// copied there by RecordStageBones or RecordStageScene and read from there by the batch, wherever it runs: `buffer`
// our staging ring, `offset` the slot (16-byte aligned), `rows` the bone rows it holds, `stamp` its list's. A slot:
// a header {stamp, the rows or instances there, 0, 0}, the draw's View_PreViewTranslation (float4), then a
// character's Primitive LocalToWorld (four rows) and its bone rows, or a prop's instances' LocalToWorld (four rows
// each). Build 3 (5c) put the translation and the LocalToWorld there: the game's constant buffers are read only in
// their own lists too.
struct Stage {
  D3D12_GPU_VIRTUAL_ADDRESS buffer = 0;
  uint32_t offset = 0, rows = 0, stamp = 0;
  bool uvs = false;  // for a prop's geometry pass: the slot is RecordStageUvsBatched's and holds its UVs
};
constexpr uint32_t kSlotTranslation = 16, kSlotLocalToWorld = 32, kSlotBones = 96, kSlotPropRows = 32;
constexpr uint32_t CharacterSlotBytes(uint32_t rows) {
  return kSlotBones + 16 * rows;
}
constexpr uint32_t PropSlotBytes(uint32_t instances) {
  return kSlotPropRows + 64 * instances;
}
// A cut-out prop's UVs have a slot of their own (RecordStageUvsBatched): a header {stamp, triangles, 0, 0}, then three
// half2 a triangle.
constexpr uint32_t kSlotUvs = 16;
constexpr uint32_t UvSlotBytes(uint32_t triangles) {
  return kSlotUvs + 12 * triangles;
}
// The bone rows a character's slot can need: an 8-bit bone index reaches row 4 * 255 + 3.
constexpr uint32_t kMaxBoneRows = 1024;

// What a cut-out prop's UVs are fetched by, as its vertex shader fetches them (draw_pipelines.hpp, uv_fetch): the
// buffer's descriptor and the draw's LocalVF constants.
struct UvFetch {
  D3D12_GPU_DESCRIPTOR_HANDLE buffer = {};
  D3D12_GPU_VIRTUAL_ADDRESS factory = 0;
};

// One indirect LocalVF mesh dispatch, in the opaque prepass. Keep these bindings only
// through the close of the command list. Its argument buffer stays INDIRECT_ARGUMENT.
struct MeshletDispatch {
  ID3D12Resource* arguments = nullptr;
  uint64_t offset = 0;
  D3D12_GPU_DESCRIPTOR_HANDLE table = {};  // t0-t6 in the mesh shader, contiguous
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_GPU_VIRTUAL_ADDRESS globals = 0, view = 0;
  uint64_t view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
};
// A single view's scratch buffer, a frozen copy of the completed BLAS table, and this list's
// flag written at submission (first on the queue clears the counters regardless of recording order).
struct MeshletView {
  D3D12_GPU_VIRTUAL_ADDRESS frame = 0, table = 0, first = 0;
};
void PlaceMeshlets(ID3D12GraphicsCommandList* list, const MeshletDispatch* sections, uint32_t count,
                   const MeshletView& view);
void GatherMeshlets(ID3D12GraphicsCommandList* list, const MeshletView& view, D3D12_GPU_VIRTUAL_ADDRESS instances,
                    uint32_t capacity);

// Standalone decode to compare vertex positions against captured draws.
constexpr uint32_t kMeshletHeader = PropSlotBytes(1);
static_assert(kMeshletHeader == 96);
void RecordMeshlets(ID3D12GraphicsCommandList* list, const MeshletDispatch* sections, uint32_t count,
                    const Stage& stage, D3D12_GPU_VIRTUAL_ADDRESS vertices, uint32_t triangles);

// A batch's item for RecordInstances (draw_geometry.hlsl BatchInstances): `count` instances (a character's one, a
// prop's instances) from `first` in the batch's block, of the BLAS `blas`, InstanceID `id` and InstanceMask `mask`,
// placed from the staging slot `stage_offset` (stamp `stage_stamp`); with kItemRecord, a section's mesh record
// (alpha.hlsli: its first UV soup triangle `soup_first` and `mask_record`, 0 when opaque) and its albedo record
// (stage 4: survey.hpp kAlbedoSection | slot, or 0) written at its InstanceID. The items' `first`s rise.
struct InstanceItem {
  uint32_t first = 0, count = 0;
  uint32_t blas_low = 0, blas_high = 0;
  uint32_t id_mask = 0;  // InstanceID (bits 0-23), InstanceMask (bits 24-31)
  uint32_t stage_offset = 0, stage_stamp = 0;
  uint32_t flags = 0;  // kItemCharacter, kItemRecord
  uint32_t mask_record = 0, soup_first = 0;
  // Build 3 (5d): a character's mesh records, a geometry each from its InstanceID on: record_count (soup first, mask
  // record, albedo record) triples at byte record_table of the items' buffer.
  uint32_t record_table = 0, record_count = 0;
  uint32_t albedo_record = 0;
  // A prop section's triangles, in its instances' contribution to the hit group index over bit 0 (no pass reads it).
  uint32_t triangles = 0;
  // Of a cut-out prop whose mesh the batch has drawn solid too (kItemLayer): the first item of those + 1; of a solid
  // one the next of its section + 1. 0: none. An instance of the layer where one of them stands is left out.
  uint32_t solid = 0;
  uint32_t unused = 0;
};
static_assert(sizeof(InstanceItem) == 64, "draw_geometry.hlsl kItemBytes");
constexpr uint32_t kItemCharacter = 1, kItemRecord = 2, kItemLayer = 4, kItemOneSided = 8;
constexpr uint32_t kCharacterRecordBytes = 12;  // a character's record table entry

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();
void Shutdown();

// Each sets our root signature and pipeline. Only the stage passes and CopyMask read the game's descriptors and
// constant buffers: the descriptor heap holding `bones`, `scene`, `mask` or a UvFetch's buffer must be bound for them,
// at the close of the list that drew it.
// Clears `dwords` counters from `counters` + `offset` (a UAV barrier must follow before the geometry passes).
void RecordClearCounters(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS counters, uint32_t offset,
                         uint32_t dwords);
// Staging batch state shared across consecutive RecordStage*Batched calls in one command list (sets root signature,
// StageOut UAV, pipeline state, View CBV and Primitive CBV only when they change).
struct StageBatch {
  ID3D12PipelineState* pso = nullptr;
  D3D12_GPU_VIRTUAL_ADDRESS stage_out = 0;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;
  D3D12_GPU_VIRTUAL_ADDRESS primitive = 0;
  bool root_set = false;
};
void RecordStageBonesBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, D3D12_GPU_DESCRIPTOR_HANDLE bones,
                             D3D12_GPU_VIRTUAL_ADDRESS primitive, D3D12_GPU_VIRTUAL_ADDRESS view, const Stage& stage);
// The whole of the game's table of its props, by the descriptor that one of its draws has for it (SceneDraw::scene),
// into `places` (scene_places.h, FF7RT_PLACES_BYTES, writable).
void RecordScenePlacesBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, D3D12_GPU_DESCRIPTOR_HANDLE scene,
                              D3D12_GPU_VIRTUAL_ADDRESS places);
void RecordStageSceneBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, const SceneDraw& draw,
                             const Stage& stage);
// A cut-out prop's first UVs, a triangle at a time by the indices of `g`, into a slot of UvSlotBytes.
void RecordStageUvsBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, const UvFetch& fetch, const Geometry& g,
                           const Stage& stage);
uint32_t RecordCopyMaskBatched(ID3D12GraphicsCommandList* list, StageBatch* batch, D3D12_GPU_DESCRIPTOR_HANDLE mask,
                               D3D12_GPU_VIRTUAL_ADDRESS masks, uint32_t slot, bool hair = false);

// A character's slot: its bones (BoneMatrices' descriptor), as many rows as its view holds up to `stage.rows`, its
// Primitive's LocalToWorld (0: none, NaN rows: never hit) and its View's translation.
void RecordStageBones(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE bones,
                      D3D12_GPU_VIRTUAL_ADDRESS primitive, D3D12_GPU_VIRTUAL_ADDRESS view, const Stage& stage);
// A prop's slot: its instances' LocalToWorld rows and its View's translation.
void RecordStageScene(ID3D12GraphicsCommandList* list, const SceneDraw& draw, const Stage& stage);
// A section's triangles, a character's skinned with its staged bones (`fresh`: its BLAS is built from them, not
// refit, so a slot whose list has not run gives the bind pose instead of leaving the soup as it was); a prop's need no
// slot, but its UVs are taken from one when `staged` is theirs (Stage::uvs).
void RecordGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out, const Stage& staged,
                    bool fresh);
// A batch's geometry passes (build 3 (5c)), with what they share set once: BeginGeometryBatch binds our root signature
// and the views every pass of the batch writes or reads (`shared`'s soup, UV soup and counters, all three set, its
// masks where a section is judged or split, and the staging ring `staged`); then for each kind in turn SetGeometryKind
// (`skinned`: the characters' pipeline, else the props') and RecordBatchGeometry for each of its sections (`out` as for
// RecordGeometry, its views the shared ones). One pass a section still: one ExecuteIndirect for all costs the GPU about
// 0.25 us more a section (draws_test
// --timing), the passes no longer overlapping.
void BeginGeometryBatch(ID3D12GraphicsCommandList* list, const Outputs& shared, D3D12_GPU_VIRTUAL_ADDRESS staged);
void SetGeometryKind(ID3D12GraphicsCommandList* list, bool skinned);
void RecordBatchGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out, const Stage& staged,
                         bool fresh);
// Copies a masked section's mask (the game's descriptor of its Material_Texture2D_5) into pool slot `slot` of
// `masks`: kMaskGrid x kMaskGrid bits, a texel kept where the texture's red, sampled bilinearly at the mip nearest
// kMaskGrid texels across, is at least one half (the game's shadow pass's test). Returns the slot's mask record.
uint32_t RecordCopyMask(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE mask,
                        D3D12_GPU_VIRTUAL_ADDRESS masks, uint32_t slot);
// A batch's `instance_count` instances at `first` in `instances` (64 bytes each) from its `item_count` items at
// `items` (InstanceItem, readable), placed from their slots in the staging ring `staged`; the sections' mesh records
// into `records` and their albedo records into `albedo_records` (both 0 when no item has one); the guard list at
// `counters` + `guard_offset` (kGuardBytes, cleared).
void RecordInstances(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS items, uint32_t item_count,
                     D3D12_GPU_VIRTUAL_ADDRESS instances, uint32_t first, uint32_t instance_count,
                     D3D12_GPU_VIRTUAL_ADDRESS staged, D3D12_GPU_VIRTUAL_ADDRESS records,
                     D3D12_GPU_VIRTUAL_ADDRESS albedo_records, D3D12_GPU_VIRTUAL_ADDRESS counters,
                     uint32_t guard_offset);

}  // namespace ff7rt::draws
