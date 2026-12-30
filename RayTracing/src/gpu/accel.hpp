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
// people 0.1 ms more, building all of them, as at a cut, 0.2 ms more. (A refit then wants scratch too: ScratchTurns.)
constexpr D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS kCharacterBlas =
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;

// The scratch of the characters' and props' BLAS builds: one piece that every batch uses, in the order the queue runs
// them. A build takes the next bytes of it, and one that would pass its end starts at its front again (a turn); a
// barrier comes before each turn and before a batch's first build. A refit of a character built for its rays takes 40
// bytes a triangle where it has several geometries, 76 MB for the people of a frame in Chapter 12: with a range for
// each batch, the frames under way left the next one no room, and its people were missing from our scene.
struct ScratchTurns {
  uint32_t room = 0, at = 0;
  // The piece of a pool of `pool` bytes: enough for the largest character many times over.
  static uint32_t Room(uint64_t pool) {
    const uint64_t half = (pool / 2) & ~uint64_t{255};
    return static_cast<uint32_t>(half < (32u << 20) ? half : (32u << 20));
  }
  // Where a build of `bytes` (256-byte aligned, `room` at most) has its scratch; `*turn`: a barrier comes before it.
  uint32_t Take(uint32_t bytes, bool* turn) {
    *turn = at + uint64_t{bytes} > room;
    if (*turn) at = 0;
    const uint32_t offset = at;
    at += bytes;
    return offset;
  }
};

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
