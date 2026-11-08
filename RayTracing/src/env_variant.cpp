// SPDX-License-Identifier: MIT

#include "env_variant.hpp"

namespace ff7rt {
namespace {

bool Is(const Binding& b, uint32_t reg, uint32_t space) { return b.reg == reg && b.space == space; }

}  // namespace

bool ReadTestCompatible(const ShaderReflection& reflection, const void* code, size_t size, EnvRegisters* regs,
                        std::string* why) {
  Binding unused;
  if (!reflection.FindPair(code, size, "BatchedMeshletsSRV", "BatchedMeshletsOffset0", &regs->batched, &regs->offset0) ||
      !reflection.FindPair(code, size, "RearrangedIndirectDispatchMeshInstanceCountSRV", "ControlPointsSRVs",
                           &regs->instance_count, &regs->control_points) ||
      !reflection.FindPair(code, size, "MeshletsSRVs", "UniqueVertexIndicesSRVs", &regs->meshlets,
                           &regs->unique_vertex_indices) ||
      !reflection.FindPair(code, size, "PositionsSRVs", "MeshletsSRVs", &regs->positions, &unused)) {
    *why = "a resource is missing (no BatchedMeshletsOffset0: the shadow variant)";
    return false;
  }
  if (!Is(regs->batched, 0, 0) || !Is(regs->offset0, 1, 0) || !Is(regs->instance_count, 2, 0)) {
    *why = "the space-0 buffers are not at t0-t2";
    return false;
  }
  const char* const globals[] = {"MassiveEnvironmentOrigin", "MassiveEnvironmentCounts"};
  Binding cb;
  uint32_t offsets[2] = {};
  if (!reflection.FindConstants(code, size, "$Globals", globals, 2, &cb, offsets) || !Is(cb, 0, 0) || offsets[0] != 0 ||
      offsets[1] != 400) {
    *why = "$Globals differs";
    return false;
  }
  if (!reflection.FindConstant(code, size, "View", "View_WorldCameraOrigin", &cb, offsets) || !Is(cb, 1, 0) ||
      offsets[0] != 1200) {
    *why = "no View at b1 with the camera at 1200";
    return false;
  }
  if (!reflection.FindConstant(code, size, "MassiveEnvironmentRenderingGroups",
                               "MassiveEnvironmentRenderingGroups_RenderDataPositions", &cb, offsets) ||
      !Is(cb, 2, 0) || offsets[0] != 0) {
    *why = "no MassiveEnvironmentRenderingGroups at b2 (the prepass and shadow variants bind the culling groups)";
    return false;
  }
  return true;
}

}  // namespace ff7rt
