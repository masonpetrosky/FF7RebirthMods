// Acceleration structures over the environment capture (docs/plan.md, stage 1): BLAS build inputs over the decode's
// triangle soup, TLAS instances from control points (accel_instances.hlsl), and inline ray queries against the TLAS
// (ray_test.hlsl) for the primary-ray checks.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ff7rt::accel {

// One BLAS geometry: `triangles` triangles of the soup from `soup` on (36 bytes each: three float3 positions).
struct SoupGeometry {
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;
  uint32_t triangles = 0;
};

// The inputs of a BLAS over soup geometries (no index buffer), one geometry each (GeometryIndex = its place in
// `geometries`), opaque unless `geometry_flags` says otherwise. The inputs point into `descs`: keep it alive and
// unchanged until the build is recorded.
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BlasInputs(
    const std::vector<SoupGeometry>& geometries, std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>* descs,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags =
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
    D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE);

// The inputs of a TLAS over `count` instance descriptions at `instance_descs` (16-byte aligned).
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS TlasInputs(D3D12_GPU_VIRTUAL_ADDRESS instance_descs,
                                                                uint32_t count);

// Our copies and tables for the instance pass, all GPU addresses of buffers in a shader-readable state.
struct InstanceInputs {
  D3D12_GPU_VIRTUAL_ADDRESS control_points = 0;  // 32 bytes each, the game's records
  D3D12_GPU_VIRTUAL_ADDRESS instances = 0;       // uint4 per instance: control point, group slot, BLAS, 0
  D3D12_GPU_VIRTUAL_ADDRESS groups = 0;          // float4 per group slot: the group's origin (RenderDataPositions)
  D3D12_GPU_VIRTUAL_ADDRESS blases = 0;          // uint64 per BLAS: its address (0: not built, instance inactive)
  uint32_t instance_count = 0, control_point_count = 0, group_count = 0, blas_count = 0;
  float environment_origin[3] = {};    // $Globals.MassiveEnvironmentOrigin
  float pre_view_translation[3] = {};  // View_PreViewTranslation
};

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();

// Writes one D3D12_RAYTRACING_INSTANCE_DESC (64 bytes) per instance to `descs` (UNORDERED_ACCESS state).
void RecordInstances(ID3D12GraphicsCommandList* list, const InstanceInputs& in, D3D12_GPU_VIRTUAL_ADDRESS descs);

// Traces `ray_count` rays (32 bytes each: origin, tmin, direction, tmax) against the TLAS; per ray 16 bytes to `hits`
// (UNORDERED_ACCESS state): t (-1 for a miss), instance index, primitive index, geometry index | front face << 31.
void RecordRayTest(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS tlas, D3D12_GPU_VIRTUAL_ADDRESS rays,
                   uint32_t ray_count, D3D12_GPU_VIRTUAL_ADDRESS hits);

void Shutdown();

}  // namespace ff7rt::accel
