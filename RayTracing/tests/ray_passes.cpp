// SPDX-License-Identifier: MIT

#include "ray_passes.hpp"

#include <cstring>

#include "compute.hpp"
#include "kAccelInstances.h"
#include "kRayTest.h"

namespace ff7rt::test {
namespace {

ID3D12RootSignature* g_instances_root = nullptr;
ID3D12PipelineState* g_instances = nullptr;
ID3D12RootSignature* g_rays_root = nullptr;
ID3D12PipelineState* g_rays = nullptr;

uint32_t Bits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

}  // namespace

bool InitializeRayPasses(ID3D12Device* device, std::string* error) {
  g_instances_root = compute::MakeRoot(device, 4, 1, 12, "instances", error);
  g_rays_root = g_instances_root != nullptr ? compute::MakeRoot(device, 2, 1, 4, "ray test", error) : nullptr;
  g_instances =
      compute::MakePipeline(device, g_instances_root, kAccelInstances, sizeof(kAccelInstances), "instances", error);
  g_rays = compute::MakePipeline(device, g_rays_root, kRayTest, sizeof(kRayTest), "ray test", error);
  return g_instances != nullptr && g_rays != nullptr;
}

void RecordInstances(ID3D12GraphicsCommandList* list, const InstancePassInputs& in, D3D12_GPU_VIRTUAL_ADDRESS descs) {
  if (in.instance_count == 0) return;
  list->SetComputeRootSignature(g_instances_root);
  const D3D12_GPU_VIRTUAL_ADDRESS srvs[4] = {in.control_points, in.instances, in.groups, in.blases};
  for (UINT i = 0; i < 4; ++i) list->SetComputeRootShaderResourceView(i, srvs[i]);
  list->SetComputeRootUnorderedAccessView(4, descs);
  const uint32_t constants[12] = {in.instance_count,
                                  in.control_point_count,
                                  in.group_count,
                                  in.blas_count,
                                  Bits(in.environment_origin[0]),
                                  Bits(in.environment_origin[1]),
                                  Bits(in.environment_origin[2]),
                                  0,
                                  Bits(in.pre_view_translation[0]),
                                  Bits(in.pre_view_translation[1]),
                                  Bits(in.pre_view_translation[2]),
                                  0};
  list->SetComputeRoot32BitConstants(5, 12, constants, 0);
  list->SetPipelineState(g_instances);
  list->Dispatch((in.instance_count + 63) / 64, 1, 1);
}

void RecordRayTest(ID3D12GraphicsCommandList* list, D3D12_GPU_VIRTUAL_ADDRESS tlas, D3D12_GPU_VIRTUAL_ADDRESS rays,
                   uint32_t ray_count, D3D12_GPU_VIRTUAL_ADDRESS hits) {
  if (ray_count == 0) return;
  list->SetComputeRootSignature(g_rays_root);
  list->SetComputeRootShaderResourceView(0, tlas);
  list->SetComputeRootShaderResourceView(1, rays);
  list->SetComputeRootUnorderedAccessView(2, hits);
  const uint32_t constants[4] = {ray_count, 0, 0, 0};
  list->SetComputeRoot32BitConstants(3, 4, constants, 0);
  list->SetPipelineState(g_rays);
  list->Dispatch((ray_count + 63) / 64, 1, 1);
}

void ShutdownRayPasses() {
  for (IUnknown* p : {static_cast<IUnknown*>(g_rays), static_cast<IUnknown*>(g_rays_root),
                      static_cast<IUnknown*>(g_instances), static_cast<IUnknown*>(g_instances_root)})
    compute::Release(p);
  g_rays = g_instances = nullptr;
  g_rays_root = g_instances_root = nullptr;
}

}  // namespace ff7rt::test
