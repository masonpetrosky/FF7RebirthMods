// SPDX-License-Identifier: MIT

#include "accel.hpp"

namespace ff7rt::accel {

namespace {

D3D12_RAYTRACING_GEOMETRY_DESC SoupDesc(const SoupGeometry& geometry, D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags) {
  D3D12_RAYTRACING_GEOMETRY_DESC d = {};
  d.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
  d.Flags = geometry_flags;
  d.Triangles.IndexFormat = DXGI_FORMAT_UNKNOWN;
  d.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
  d.Triangles.VertexCount = geometry.triangles * 3;
  d.Triangles.VertexBuffer.StartAddress = geometry.soup;
  d.Triangles.VertexBuffer.StrideInBytes = 12;
  return d;
}

D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BottomLevel(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags,
                                                                 const D3D12_RAYTRACING_GEOMETRY_DESC* descs,
                                                                 size_t count) {
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
  inputs.Flags = flags;
  inputs.NumDescs = static_cast<UINT>(count);
  inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
  inputs.pGeometryDescs = descs;
  return inputs;
}

}  // namespace

D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BlasInputs(
    const std::vector<SoupGeometry>& geometries, std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>* descs,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags, D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags) {
  descs->resize(geometries.size());
  for (size_t i = 0; i < geometries.size(); ++i) (*descs)[i] = SoupDesc(geometries[i], geometry_flags);
  return BottomLevel(flags, descs->data(), descs->size());
}

D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS BlasInput(
    const SoupGeometry& geometry, D3D12_RAYTRACING_GEOMETRY_DESC* desc,
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags, D3D12_RAYTRACING_GEOMETRY_FLAGS geometry_flags) {
  *desc = SoupDesc(geometry, geometry_flags);
  return BottomLevel(flags, desc, 1);
}

D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS TlasInputs(D3D12_GPU_VIRTUAL_ADDRESS instance_descs,
                                                                uint32_t count) {
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
  inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
  inputs.NumDescs = count;
  inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
  inputs.InstanceDescs = instance_descs;
  return inputs;
}

}  // namespace ff7rt::accel
