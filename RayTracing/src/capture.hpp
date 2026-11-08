// Environment capture passes (docs/plan.md, stage 1 environment capture design). Native Direct3D 12 compute passes
// over our own copies of a rendering group's data:
// - the cut (capture_cut.hlsl): every mesh's meshlets at its finest streamed-in LOD.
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
  uint32_t mesh_count = 0, mip_count = 0, node_count = 0, lod_group_count = 0, index_count = 0, meshlet_count = 0;
};

// Where the cut goes: per mesh 16 bytes (meshlet count, first entry, root, limit), the meshlet entries (uint each,
// `capacity` of them) and 16 bytes of counters (entries taken, meshes that did not fit, meshes with an out-of-range
// reference, deepest stack). All in UNORDERED_ACCESS state.
struct CutOutputs {
  D3D12_GPU_VIRTUAL_ADDRESS meshes = 0;
  D3D12_GPU_VIRTUAL_ADDRESS meshlets = 0;
  D3D12_GPU_VIRTUAL_ADDRESS counters = 0;
  uint32_t capacity = 0;
};

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();

// Records the cut of one group (clears the counters first). Leaves our root signature and pipeline state bound.
void RecordCut(ID3D12GraphicsCommandList* list, const CutInputs& in, const CutOutputs& out);

void Shutdown();

}  // namespace ff7rt::capture
