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
// docs/recon.md, "What casts the game's shadows") is in the TLAS without kCasters.
constexpr uint32_t kCasters = 0x01, kAllInstances = 0xFF;

// A masked section's mask in the mask pool: the material's mask texture resampled to kMaskGrid x kMaskGrid bits
// (a slot of survey::kMaskSlotBytes), so its record is known without reading the texture's size.
constexpr uint32_t kMaskGrid = 512;

// One section's geometry: its indices and positions (and, for a character, its skin and bones).
struct Geometry {
  D3D12_GPU_VIRTUAL_ADDRESS indices = 0;   // 4-byte aligned, at or before the section's first index
  uint32_t index_byte_offset = 0;          // the first index's offset from `indices`
  uint32_t index_bytes = 0;                // bytes readable from `indices`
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
// words), triangles stored inactive, bone rows out of range, the rows its bones' view holds, three words unused).
constexpr uint32_t kCounterBytes = 32;
struct Outputs {
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;     // 36 bytes a triangle
  D3D12_GPU_VIRTUAL_ADDRESS soup_uv = 0;  // 12 bytes a triangle (three half2), when the geometry has UVs
  uint32_t soup_first = 0, soup_triangles = 0;
  D3D12_GPU_VIRTUAL_ADDRESS counters = 0;
  uint32_t counters_offset = 0;
};

// A section's TLAS instances, written at `first` in `instances` (64 bytes each).
struct Instances {
  D3D12_GPU_VIRTUAL_ADDRESS instances = 0;
  uint32_t first = 0;
  uint64_t blas = 0;
  uint32_t id = 0;                          // InstanceID (24 bits)
  uint32_t mask = kAllInstances;            // InstanceMask
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;       // the draw's View constant buffer
  D3D12_GPU_VIRTUAL_ADDRESS primitive = 0;  // characters: its Primitive constant buffer
  // Props: the instances' primitive IDs (uint32, `id_stride` apart) and View_PrimitiveSceneData's descriptor.
  D3D12_GPU_VIRTUAL_ADDRESS ids = 0;
  uint32_t id_stride = 4, id_bytes = 0, count = 0;
  D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
  // A masked section: its mesh record (alpha.hlsli: its first triangle's UV soup slot and its mask record), written
  // at `records` + 8 `id` by the same pass; its BLAS's geometry is not opaque, so rays test the mask.
  D3D12_GPU_VIRTUAL_ADDRESS records = 0;
  uint32_t soup_first = 0, mask_record = 0;
};

// A draw's staging slot (build 3 (5b)): what the game's descriptors held at its list's close, copied there by
// RecordStageBones or RecordStageScene and read from there by the batch, wherever it runs: `buffer` our staging ring,
// `offset` the slot (16-byte aligned: a header {stamp, the rows or instances there}, then 16-byte rows), `rows` the
// bone rows it holds, `stamp` its list's.
struct Stage {
  D3D12_GPU_VIRTUAL_ADDRESS buffer = 0;
  uint32_t offset = 0, rows = 0, stamp = 0;
};
// The bone rows a character's slot can need: an 8-bit bone index reaches row 4 * 255 + 3.
constexpr uint32_t kMaxBoneRows = 1024;

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();
void Shutdown();

// Each sets our root signature and pipeline. Only the stage passes and CopyMask read the game's descriptors: the
// descriptor heap holding `bones`, `scene` or `mask` must be bound for them, at the close of the list that drew it.
// Clears `dwords` counters from `counters` + `offset` (a UAV barrier must follow before the geometry passes).
void RecordClearCounters(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS counters, uint32_t offset,
                         uint32_t dwords);
// A character's bones (BoneMatrices' descriptor), as many rows as its view holds up to `stage.rows`, into its slot.
void RecordStageBones(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE bones, const Stage& stage);
// A prop's instances' LocalToWorld rows (by `in`'s ids, id_stride, id_bytes, count and scene), into its slot.
void RecordStageScene(ID3D12GraphicsCommandList* list, const Instances& in, const Stage& stage);
// A section's triangles, a character's skinned with its staged bones (`fresh`: its BLAS is built from them, not
// refit, so a slot whose list has not run gives the bind pose instead of leaving the soup as it was).
void RecordGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out, const Stage& staged,
                    bool fresh);
// Copies a masked section's mask (the game's descriptor of its Material_Texture2D_5) into pool slot `slot` of
// `masks`: kMaskGrid x kMaskGrid bits, a texel kept where the texture's red, sampled bilinearly at the mip nearest
// kMaskGrid texels across, is at least one half (the game's shadow pass's test). Returns the slot's mask record.
uint32_t RecordCopyMask(ID3D12GraphicsCommandList* list, D3D12_GPU_DESCRIPTOR_HANDLE mask,
                        D3D12_GPU_VIRTUAL_ADDRESS masks, uint32_t slot);
void RecordCharacterInstance(ID3D12GraphicsCommandList* list, const Instances& in);
// A prop's instances, from its staged LocalToWorld rows (an instance whose slot lacks its stamp is never hit).
void RecordPropInstances(ID3D12GraphicsCommandList* list, const Instances& in, const Stage& staged);

}  // namespace ff7rt::draws
