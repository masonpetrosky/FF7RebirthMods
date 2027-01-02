// Environment capture passes (docs/plan.md, stage 1 environment capture design). Native Direct3D 12 compute passes
// over our own copies of a rendering group's data:
// - the cut (capture_cut.hlsl): every mesh's meshlets at its finest streamed-in LOD, as (mesh, meshlet) entries;
// - the decode (capture_decode.hlsl): those meshlets' triangles as a triangle soup (three mesh-space float3s each),
//   sized first so the CPU can place the meshes and size their BLASes.
// The passes read root descriptors, which have no bounds checks: every size given here must be the real size of the
// copy behind the address, and the shaders check every index against them.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::capture {

// Raw copies of one rendering group's culling data (GPU addresses) and their sizes in entries.
struct CutInputs {
  D3D12_GPU_VIRTUAL_ADDRESS mesh_infos = 0;     // 112 bytes per mesh
  D3D12_GPU_VIRTUAL_ADDRESS current_mips = 0;   // uint per mesh
  D3D12_GPU_VIRTUAL_ADDRESS nodes = 0;          // 416 bytes per hierarchy node
  D3D12_GPU_VIRTUAL_ADDRESS lod_groups = 0;     // 64 bytes per LOD group
  D3D12_GPU_VIRTUAL_ADDRESS group_indices = 0;  // uint per entry
  D3D12_GPU_VIRTUAL_ADDRESS cull_data = 0;      // 68 bytes per meshlet
  // 144 bytes per prefab: which meshes are flat (no LOD hierarchy: capture_cut.hlsl); 0 or no prefabs: none.
  D3D12_GPU_VIRTUAL_ADDRESS primitive_infos = 0;
  uint32_t mesh_count = 0, mip_count = 0, node_count = 0, lod_group_count = 0, index_count = 0, meshlet_count = 0;
  uint32_t prefab_count = 0;
  // Optional Gongaga grass source mesh. Reserve three more output runs for the coarser resident cuts.
  uint32_t detail_mesh = 0xFFFFFFFFu;
  uint32_t Runs() const { return mesh_count + (detail_mesh < mesh_count ? 3u : 0u); }
};

// Where the cut goes: per mesh 16 bytes (its run: entry count, first entry; then root, limit), the entries (uint2 mesh,
// meshlet each, `capacity` of them) and 20 bytes of counters (entries taken, meshes that did not fit, meshes with an
// out-of-range reference, deepest stack, then `marker`, written first so a readback can tell they arrived). All in
// UNORDERED_ACCESS state.
struct CutOutputs {
  D3D12_GPU_VIRTUAL_ADDRESS meshes = 0;
  D3D12_GPU_VIRTUAL_ADDRESS meshlets = 0;
  D3D12_GPU_VIRTUAL_ADDRESS counters = 0;
  uint32_t capacity = 0;
  uint32_t marker = 0;
};

// Raw copies of one rendering group's mesh data, the cut's output for it, and their sizes in entries.
struct DecodeInputs {
  D3D12_GPU_VIRTUAL_ADDRESS meshlets = 0;               // 16 bytes per meshlet
  D3D12_GPU_VIRTUAL_ADDRESS unique_vertex_indices = 0;  // uint each
  D3D12_GPU_VIRTUAL_ADDRESS primitive_indices = 0;      // uint per triangle
  D3D12_GPU_VIRTUAL_ADDRESS positions = 0;              // float3 per vertex
  D3D12_GPU_VIRTUAL_ADDRESS entries = 0;                // the cut's entries
  D3D12_GPU_VIRTUAL_ADDRESS runs = 0;                   // the cut's 16 bytes per mesh
  D3D12_GPU_VIRTUAL_ADDRESS mesh_base = 0;              // RecordDecode: uint per mesh, its first triangle in the soup
  D3D12_GPU_VIRTUAL_ADDRESS cull_data = 0;  // 68 bytes per meshlet, +0 its culling sphere (build 3 (7c); 0: none)
  uint32_t meshlet_count = 0, uvi_count = 0, prim_count = 0;
  uint32_t vertex_count = 0;  // whole float3s in the positions copy
  uint32_t entry_count = 0, mesh_count = 0;
  uint32_t cull_count = 0;  // meshlets with a record in cull_data
};

// Where the decode goes, all in UNORDERED_ACCESS state: per mesh its triangle count (uint), per entry its first
// triangle within its mesh (uint, ~0 when skipped), the soup (36 bytes per triangle, `soup_triangles` of them) and 32
// bytes of counters (entries skipped, triangles stored inactive or dropped for want of room, triangles stored, meshes
// skipped, triangles stale: decode_core.hlsli).
struct DecodeOutputs {
  D3D12_GPU_VIRTUAL_ADDRESS mesh_triangles = 0;
  D3D12_GPU_VIRTUAL_ADDRESS entry_offsets = 0;
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;
  D3D12_GPU_VIRTUAL_ADDRESS counters = 0;
  uint32_t soup_triangles = 0;
};

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();

// Records the cut of one group (clears the counters first). Leaves our root signature and pipeline state bound.
void RecordCut(ID3D12GraphicsCommandList* list, const CutInputs& in, const CutOutputs& out);

// Records the decode's sizing (clears the decode counters first): mesh_triangles and entry_offsets. The soup and
// mesh_base are not used yet.
void RecordSize(ID3D12GraphicsCommandList* list, const DecodeInputs& in, const DecodeOutputs& out);

// Records the decode proper, after RecordSize and with the meshes placed (in.mesh_base): the soup. Counters add up.
void RecordDecode(ID3D12GraphicsCommandList* list, const DecodeInputs& in, const DecodeOutputs& out);

void Shutdown();

}  // namespace ff7rt::capture
