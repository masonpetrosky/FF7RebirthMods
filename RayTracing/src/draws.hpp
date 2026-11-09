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
};

// Where the section's triangles and its counters go (counters: 16 bytes at `counters` + offset: fingerprint (two
// words), triangles stored inactive, bone rows out of range).
struct Outputs {
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;  // 36 bytes a triangle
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
};

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();
void Shutdown();

// Each sets our root signature and pipeline. The descriptor heap holding `bones` or `scene` must be bound.
// Clears `dwords` counters from `counters` + `offset` (a UAV barrier must follow before the geometry passes).
void RecordClearCounters(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS counters, uint32_t offset,
                         uint32_t dwords);
void RecordGeometry(ID3D12GraphicsCommandList* list, const Geometry& g, const Outputs& out);
void RecordCharacterInstance(ID3D12GraphicsCommandList* list, const Instances& in);
void RecordPropInstances(ID3D12GraphicsCommandList* list, const Instances& in);

}  // namespace ff7rt::draws
