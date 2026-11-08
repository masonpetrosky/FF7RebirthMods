// Which environment mesh shader variants the GPU read test (read_test.hlsl) can read through: the base pass's
// (MainInBasePass) binds what it declares; the depth prepass's (MainInPrePass) binds MassiveEnvironmentCullingGroups at
// b2 (group origins at another offset) and the shadow depth pass's (MainInShadowDepthBatched) has the instance counts
// at t1 and ShadowDepthPass at b1. Decided by reflection, down to the constant buffer offsets.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <string>

#include "shader_reflection.hpp"

namespace ff7rt {

struct EnvRegisters {
  Binding batched, offset0, instance_count, control_points, meshlets, unique_vertex_indices, positions;
};

// True when the mesh shader's resources sit where read_test.hlsl expects them: BatchedMeshletsSRV,
// BatchedMeshletsOffset0 and the instance counts at t0-t2 (space 0); the four arrays (registers returned in `regs`);
// $Globals at b0 with MassiveEnvironmentOrigin at 0 and MassiveEnvironmentCounts at 400; View at b1 with
// View_WorldCameraOrigin at 1200; MassiveEnvironmentRenderingGroups at b2 with its positions at 0. `why` says what
// differs otherwise.
bool ReadTestCompatible(const ShaderReflection& reflection, const void* code, size_t size, EnvRegisters* regs,
                        std::string* why);

}  // namespace ff7rt
