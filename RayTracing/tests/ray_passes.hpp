// The offline tests' own passes over acceleration structures: TLAS instances from a list of control points
// (tests/accel_instances.hlsl, an implementation of the game's transform of its own, independent of the add-on's
// src/capture/group_instances.hlsl) and closest-hit rays (tests/ray_test.hlsl), for tests/rt_test.cpp and
// tests/draws_test.cpp. SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

namespace ff7rt::test {

// Our copies and tables for the instance pass, all GPU addresses of buffers in a shader-readable state.
struct InstancePassInputs {
  D3D12_GPU_VIRTUAL_ADDRESS control_points = 0;  // 32 bytes each, the game's records
  D3D12_GPU_VIRTUAL_ADDRESS instances = 0;       // uint4 per instance: control point, group slot, BLAS, 0
  D3D12_GPU_VIRTUAL_ADDRESS groups = 0;          // float4 per group slot: the group's origin (RenderDataPositions)
  D3D12_GPU_VIRTUAL_ADDRESS blases = 0;          // uint64 per BLAS: its address (0: not built, instance inactive)
  uint32_t instance_count = 0, control_point_count = 0, group_count = 0, blas_count = 0;
  float environment_origin[3] = {};    // $Globals.MassiveEnvironmentOrigin
  float pre_view_translation[3] = {};  // View_PreViewTranslation
};

bool InitializeRayPasses(ID3D12Device* device, std::string* error);
void ShutdownRayPasses();

// Writes one D3D12_RAYTRACING_INSTANCE_DESC (64 bytes) per instance to `descs` (UNORDERED_ACCESS state).
void RecordInstances(ID3D12GraphicsCommandList* list, const InstancePassInputs& in, D3D12_GPU_VIRTUAL_ADDRESS descs);

// Traces `ray_count` rays (32 bytes each: origin, tmin, direction, tmax) against the TLAS; per ray 16 bytes to `hits`
// (UNORDERED_ACCESS state): t (-1 for a miss), instance index, primitive index, geometry index | front face << 31.
void RecordRayTest(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS tlas, D3D12_GPU_VIRTUAL_ADDRESS rays,
                   uint32_t ray_count, D3D12_GPU_VIRTUAL_ADDRESS hits);

// The same through what the masks cut out, as the add-on's own rays go (alpha.hlsli): the mesh records, UVs and masks
// of the scene and their limits (Manager::SceneView). A hit's second word is the instance's InstanceID, not its index.
struct CutOutScene {
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;
  uint32_t limits[3] = {};
};
// `asks`: the instance mask bits a ray asks for.
void RecordCutOutRays(ID3D12GraphicsCommandList* list, const CutOutScene& scene, D3D12_GPU_VIRTUAL_ADDRESS rays,
                      uint32_t ray_count, D3D12_GPU_VIRTUAL_ADDRESS hits, uint32_t asks = 0xFF);

}  // namespace ff7rt::test
