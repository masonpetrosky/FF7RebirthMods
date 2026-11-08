// GPU read test (stage 1, probe build 3): our compute pass reads the environment's meshlets through the game's own
// descriptor tables and root constant buffers of one environment mesh dispatch (src/read_test.hlsl) and writes a
// vertex count and a world-space bounding box, read back a window later. Native Direct3D 12; the caller restores the
// game's compute root signature, its root arguments and the pipeline state afterwards.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::read_test {

// The game's tables (GPU descriptor handles, already offset to the array's first descriptor) and root constant
// buffers (GPU addresses) of one environment mesh dispatch.
struct Inputs {
  uint64_t space0 = 0;  // BatchedMeshletsSRV t0, BatchedMeshletsOffset0 t1, the instance counts t2 (space 0)
  uint64_t control_points = 0;
  uint64_t meshlets = 0;
  uint64_t unique_vertex_indices = 0;
  uint64_t positions = 0;
  D3D12_GPU_VIRTUAL_ADDRESS globals = 0;  // $Globals (b0): MassiveEnvironmentOrigin, MassiveEnvironmentCounts
  D3D12_GPU_VIRTUAL_ADDRESS view = 0;     // View (b1)
  D3D12_GPU_VIRTUAL_ADDRESS groups = 0;   // MassiveEnvironmentRenderingGroups (b2)
};

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();

// Records the pass into the game's command list; leaves our root signature and pipeline state bound.
void Record(ID3D12GraphicsCommandList* list, const Inputs& inputs, uint64_t window);

// The result recorded in `window`, as text for the log (call one window later, when the GPU is long done).
std::string Read(uint64_t window);

// The same result as raw words (see read_test.hlsl's Output layout); false when nothing was recorded in `window`.
bool ReadWords(uint64_t window, uint32_t words[64]);

void Shutdown();

}  // namespace ff7rt::read_test
