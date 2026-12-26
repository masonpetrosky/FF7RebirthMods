// Acceleration structure build inputs (docs/plan.md, stage 1): a BLAS over triangle soup (the environment's decode,
// the characters' and props' geometry passes) and a TLAS over instance descriptions. The offline tests' own instance
// and ray passes are in tests/ray_passes.hpp.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <vector>

namespace ff7rt::accel {

// One BLAS geometry: `triangles` triangles of the soup from `soup` on (36 bytes each: three float3 positions).
struct SoupGeometry {
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;
  uint32_t triangles = 0;
};

// How the BLAS of a character is built, which is refit in place every frame and built anew now and then: for its rays,
// not for the build. The bounced light in the cabin of Chapter 12 takes a tenth less by it, the refits of a street's
// people 0.1 ms more, building all of them, as at a cut, 0.2 ms more.
constexpr D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS kCharacterBlas =
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

// The inputs of a BLAS over soup geometries (no index buffer), one geometry each (GeometryIndex = its place in
// `geometries`), opaque unless `geometry_flags` says otherwise. The inputs point into `descs`: keep it alive and
// unchanged until the build is recorded.
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BlasInputs(
    const std::vector<SoupGeometry>& geometries, std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>* descs,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags =
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
    D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE);
// The same for one geometry, its description in `desc` (which the inputs point at: keep it in place until the build
// is recorded), with no allocation.
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BlasInput(
    const SoupGeometry& geometry, D3D12_RAYTRACING_GEOMETRY_DESC* desc,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags =
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
    D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE);

// The inputs of a TLAS over `count` instance descriptions at `instance_descs` (16-byte aligned).
D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS TlasInputs(D3D12_GPU_VIRTUAL_ADDRESS instance_descs,
                                                                uint32_t count);

}  // namespace ff7rt::accel
