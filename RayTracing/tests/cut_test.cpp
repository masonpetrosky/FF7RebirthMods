// Offline test of the GPU cut (src/capture_cut.hlsl) on real game data: the culling arrays of the Kalm chain's
// rendering groups and the Python cut of every mesh (tools/export_cut_reference.py writes both into one folder).
// cut_test <folder>: for each group g<g>_*.bin found, runs the cut, reads it back and compares every mesh's meshlet
// set with g<g>_expected.bin (every entry of a mesh's run must name that mesh), with the Direct3D 12 debug layer.
// Exit code 0 when every mesh matches.
// SPDX-License-Identifier: MIT

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "capture.hpp"

namespace {

ID3D12Device* g_device = nullptr;

std::vector<uint8_t> ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

ID3D12Resource* Buffer(D3D12_HEAP_TYPE type, size_t size, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                       const void* data = nullptr) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = type;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = std::max<size_t>((size + 255) & ~size_t{255}, 256);
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = flags;
  ID3D12Resource* r = nullptr;
  if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&r))))
    return nullptr;
  if (data != nullptr) {
    void* mapped = nullptr;
    r->Map(0, nullptr, &mapped);
    memset(mapped, 0, desc.Width);
    memcpy(mapped, data, size);
    r->Unmap(0, nullptr);
  }
  return r;
}

UINT64 DebugErrors(ID3D12InfoQueue* info) {
  UINT64 errors = 0;
  if (info == nullptr) return 0;
  for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
    SIZE_T size = 0;
    info->GetMessage(i, nullptr, &size);
    std::vector<char> buffer(size);
    auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
    info->GetMessage(i, message, &size);
    if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
      ++errors;
      if (errors <= 5) std::printf("debug layer: %s\n", message->pDescription);
    }
  }
  return errors;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: cut_test <folder written by export_cut_reference.py>\n");
    return 2;
  }
  const std::filesystem::path folder = argv[1];
  ID3D12Debug* debug = nullptr;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g_device)))) return 2;
  ID3D12InfoQueue* info = nullptr;
  g_device->QueryInterface(IID_PPV_ARGS(&info));
  std::string error;
  if (!ff7rt::capture::Initialize(g_device, &error)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  ID3D12CommandQueue* queue = nullptr;
  g_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
  ID3D12Fence* fence = nullptr;
  g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  UINT64 fence_value = 0;

  int groups = 0, meshes_checked = 0, meshes_wrong = 0;
  uint64_t meshlets_total = 0;
  for (int g = 0; g < 256; ++g) {
    const auto file = [&](const char* name) { return folder / ("g" + std::to_string(g) + "_" + name + ".bin"); };
    if (!std::filesystem::exists(file("expected"))) continue;
    ++groups;
    const std::vector<uint8_t> mesh_infos = ReadFile(file("mesh_infos")), current_mips = ReadFile(file("current_mips")),
                               nodes = ReadFile(file("nodes")), lod_groups = ReadFile(file("lod_groups")),
                               group_indices = ReadFile(file("group_indices")), cull_data = ReadFile(file("cull_data"));
    const std::vector<uint8_t> expected_bytes = ReadFile(file("expected"));
    std::vector<uint32_t> expected(expected_bytes.size() / 4);
    memcpy(expected.data(), expected_bytes.data(), expected.size() * 4);

    ff7rt::capture::CutInputs in;
    ID3D12Resource* inputs[6] = {
        Buffer(D3D12_HEAP_TYPE_UPLOAD, mesh_infos.size(), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, mesh_infos.data()),
        Buffer(D3D12_HEAP_TYPE_UPLOAD, current_mips.size(), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, current_mips.data()),
        Buffer(D3D12_HEAP_TYPE_UPLOAD, nodes.size(), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, nodes.data()),
        Buffer(D3D12_HEAP_TYPE_UPLOAD, lod_groups.size(), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, lod_groups.data()),
        Buffer(D3D12_HEAP_TYPE_UPLOAD, group_indices.size(), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, group_indices.data()),
        Buffer(D3D12_HEAP_TYPE_UPLOAD, cull_data.size(), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, cull_data.data())};
    in.mesh_infos = inputs[0]->GetGPUVirtualAddress();
    in.current_mips = inputs[1]->GetGPUVirtualAddress();
    in.nodes = inputs[2]->GetGPUVirtualAddress();
    in.lod_groups = inputs[3]->GetGPUVirtualAddress();
    in.group_indices = inputs[4]->GetGPUVirtualAddress();
    in.cull_data = inputs[5]->GetGPUVirtualAddress();
    in.mesh_count = static_cast<uint32_t>(mesh_infos.size() / 112);
    in.mip_count = static_cast<uint32_t>(current_mips.size() / 4);
    in.node_count = static_cast<uint32_t>(nodes.size() / 416);
    in.lod_group_count = static_cast<uint32_t>(lod_groups.size() / 64);
    in.index_count = static_cast<uint32_t>(group_indices.size() / 4);
    in.meshlet_count = static_cast<uint32_t>(cull_data.size() / 68);

    ff7rt::capture::CutOutputs out;
    out.capacity = std::max<uint32_t>(in.meshlet_count, 1);
    const size_t meshes_bytes = size_t{in.mesh_count} * 16, meshlets_bytes = size_t{out.capacity} * 8;
    ID3D12Resource* o_meshes = Buffer(D3D12_HEAP_TYPE_DEFAULT, meshes_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* o_meshlets = Buffer(D3D12_HEAP_TYPE_DEFAULT, meshlets_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* o_counters = Buffer(D3D12_HEAP_TYPE_DEFAULT, 16, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                                        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12Resource* readback = Buffer(D3D12_HEAP_TYPE_READBACK, meshes_bytes + meshlets_bytes + 256,
                                      D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    out.meshes = o_meshes->GetGPUVirtualAddress();
    out.meshlets = o_meshlets->GetGPUVirtualAddress();
    out.counters = o_counters->GetGPUVirtualAddress();

    ID3D12CommandAllocator* allocator = nullptr;
    g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
    ID3D12GraphicsCommandList* list = nullptr;
    g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list));
    ff7rt::capture::RecordCut(list, in, out);
    D3D12_RESOURCE_BARRIER to_copy[3] = {};
    ID3D12Resource* outputs[3] = {o_meshes, o_meshlets, o_counters};
    for (int i = 0; i < 3; ++i) {
      to_copy[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      to_copy[i].Transition.pResource = outputs[i];
      to_copy[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      to_copy[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
      to_copy[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    }
    list->ResourceBarrier(3, to_copy);
    list->CopyBufferRegion(readback, 0, o_counters, 0, 16);
    list->CopyBufferRegion(readback, 256, o_meshes, 0, meshes_bytes);
    list->CopyBufferRegion(readback, 256 + meshes_bytes, o_meshlets, 0, meshlets_bytes);
    list->Close();
    ID3D12CommandList* lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence, ++fence_value);
    fence->SetEventOnCompletion(fence_value, event);
    WaitForSingleObject(event, 30000);

    const uint8_t* data = nullptr;
    readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint8_t**>(&data)));
    uint32_t counters[4];
    memcpy(counters, data, 16);
    const auto* meshes = reinterpret_cast<const uint32_t*>(data + 256);
    const auto* entries = reinterpret_cast<const uint32_t*>(data + 256 + meshes_bytes);
    size_t at = 1;
    int wrong = 0;
    for (uint32_t m = 0; m < in.mesh_count && m < expected[0]; ++m) {
      const uint32_t n = expected[at];
      std::vector<uint32_t> want(expected.begin() + at + 1, expected.begin() + at + 1 + n);
      at += 1 + n;
      const uint32_t got_n = meshes[m * 4], got_base = meshes[m * 4 + 1];
      std::vector<uint32_t> got;
      bool own = true;
      for (uint32_t i = 0; i < got_n; ++i) {
        own = own && entries[(got_base + i) * 2] == m;
        got.push_back(entries[(got_base + i) * 2 + 1]);
      }
      std::sort(got.begin(), got.end());
      ++meshes_checked;
      if (got != want || !own) {
        ++wrong;
        if (wrong <= 3)
          std::printf("  group %d mesh %u: GPU %u meshlets, expected %u (root %u, limit %g)\n", g, m, got_n, n,
                      meshes[m * 4 + 2], *reinterpret_cast<const float*>(&meshes[m * 4 + 3]));
      }
    }
    readback->Unmap(0, nullptr);
    meshes_wrong += wrong;
    meshlets_total += counters[0];
    std::printf("group %d: %u meshes, %u meshlets taken, %u did not fit, %u with a bad reference, deepest stack %u; "
                "%d meshes differ\n",
                g, in.mesh_count, counters[0], counters[1], counters[2], counters[3], wrong);
    for (IUnknown* p : {static_cast<IUnknown*>(list), static_cast<IUnknown*>(allocator), static_cast<IUnknown*>(readback),
                        static_cast<IUnknown*>(o_counters), static_cast<IUnknown*>(o_meshlets),
                        static_cast<IUnknown*>(o_meshes)})
      p->Release();
    for (ID3D12Resource* r : inputs) r->Release();
  }
  const UINT64 errors = DebugErrors(info);
  const bool pass = groups > 0 && meshes_wrong == 0 && errors == 0;
  std::printf("%d groups, %d meshes, %llu meshlets; meshes that differ: %d; debug layer errors: %llu\n%s\n", groups,
              meshes_checked, static_cast<unsigned long long>(meshlets_total), meshes_wrong,
              static_cast<unsigned long long>(errors), pass ? "PASS" : "FAIL");
  ff7rt::capture::Shutdown();
  return pass ? 0 : 1;
}
