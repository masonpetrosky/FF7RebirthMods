// Offline test of the GPU read test (src/read_test.*) with the Direct3D 12 debug layer: two synthetic rendering
// groups in the game's formats (typed and structured buffers as the environment mesh shader declares them, packed
// meshlet list entries, control points, the three constant buffers), bound through descriptor tables laid out like
// the game's (a 64-descriptor space-0 table and one table per array). The pass's count and world bounding box must
// match a CPU computation, with no debug layer error. Exit code 0 on success.
// SPDX-License-Identifier: MIT

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "read_test.hpp"

namespace {

struct ControlPoint {
  uint32_t primitive;
  float position[3];
  float rotation[4];
};
static_assert(sizeof(ControlPoint) == 32);

struct Meshlet {
  uint32_t vertex_count, vertex_offset, primitive_count, primitive_offset;
};

ID3D12Device* g_device = nullptr;

ID3D12Resource* Upload(const void* data, size_t size) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_UPLOAD;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = (size + 255) & ~size_t{255};
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ID3D12Resource* r = nullptr;
  if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                                               nullptr, IID_PPV_ARGS(&r))))
    return nullptr;
  void* mapped = nullptr;
  r->Map(0, nullptr, &mapped);
  memset(mapped, 0, desc.Width);
  memcpy(mapped, data, size);
  r->Unmap(0, nullptr);
  return r;
}

void TypedView(ID3D12Resource* r, DXGI_FORMAT format, UINT elements, D3D12_CPU_DESCRIPTOR_HANDLE at) {
  D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
  v.Format = format;
  v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  v.Buffer.NumElements = elements;
  g_device->CreateShaderResourceView(r, &v, at);
}

void StructuredView(ID3D12Resource* r, UINT stride, UINT elements, D3D12_CPU_DESCRIPTOR_HANDLE at) {
  D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
  v.Format = DXGI_FORMAT_UNKNOWN;
  v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
  v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  v.Buffer.NumElements = elements;
  v.Buffer.StructureByteStride = stride;
  g_device->CreateShaderResourceView(r, &v, at);
}

void Rotate(const float q[4], const float p[3], double out[3]) {
  const double t[3] = {2.0 * (q[1] * p[2] - q[2] * p[1]), 2.0 * (q[2] * p[0] - q[0] * p[2]),
                       2.0 * (q[0] * p[1] - q[1] * p[0])};
  const double c[3] = {q[1] * t[2] - q[2] * t[1], q[2] * t[0] - q[0] * t[2], q[0] * t[1] - q[1] * t[0]};
  for (int i = 0; i < 3; ++i) out[i] = p[i] + q[3] * t[i] + c[i];
}

}  // namespace

int main() {
  ID3D12Debug* debug = nullptr;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) debug->EnableDebugLayer();
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g_device)))) {
    std::printf("no Direct3D 12 device\n");
    return 2;
  }
  ID3D12InfoQueue* info = nullptr;
  g_device->QueryInterface(IID_PPV_ARGS(&info));

  // Two rendering groups (array elements 0 and 1), the dispatch's group base 12 and list index 1.
  const int kBase = 12, kListIndex = 1, kListStart = 5;
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> coord(-500.0f, 500.0f), place(-3000.0f, 3000.0f), unit(-1.0f, 1.0f);
  const float group_origin[2][3] = {{61000.0f, -105000.0f, 12100.0f}, {63500.0f, -103800.0f, 12300.0f}};
  std::vector<float> positions[2];
  std::vector<uint32_t> uvi[2];
  std::vector<Meshlet> meshlets[2];
  std::vector<ControlPoint> cps[2];
  for (int g = 0; g < 2; ++g) {
    for (int v = 0; v < 300; ++v)
      for (int k = 0; k < 3; ++k) positions[g].push_back(coord(rng));
    for (int m = 0; m < 6; ++m) {
      const uint32_t vc = 20 + 7 * m;
      meshlets[g].push_back({vc, static_cast<uint32_t>(uvi[g].size()), vc / 2, 0});
      for (uint32_t v = 0; v < vc; ++v) uvi[g].push_back(static_cast<uint32_t>(rng() % 300));
    }
    for (int c = 0; c < 5; ++c) {
      float q[4] = {unit(rng), unit(rng), unit(rng), unit(rng)};
      const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
      ControlPoint cp = {static_cast<uint32_t>(c), {place(rng), place(rng), place(rng)}, {}};
      for (int k = 0; k < 4; ++k) cp.rotation[k] = q[k] / n;
      cps[g].push_back(cp);
    }
  }
  // The list: kListStart unused entries, then 14 the dispatch reads.
  std::vector<uint32_t> batched(2 * (kListStart + 14), 0xDEADBEEFu);
  for (int i = 0; i < 14; ++i) {
    const uint32_t g = i % 2, m = (i * 5) % 6, c = (i * 3) % 5;
    batched[2 * (kListStart + i)] = ((g + kBase) << 24) | m;
    batched[2 * (kListStart + i) + 1] = (3u << 20) | c;
  }
  uint32_t offsets[4] = {0, kListStart, 0, 0}, instance_counts[4] = {0, 14, 0, 0};
  std::vector<uint8_t> globals(512, 0), view(2048, 0), groups(2048, 0);
  const float origin[4] = {0, 0, 0, 1};
  memcpy(globals.data(), origin, 16);
  const int32_t counts[4] = {kBase, kListIndex, 0, 0};
  memcpy(globals.data() + 400, counts, 16);
  const float camera[3] = {62971.4f, -104468.9f, 12004.0f};
  memcpy(view.data() + 1200, camera, 12);
  for (int g = 0; g < 2; ++g) memcpy(groups.data() + 16 * g, group_origin[g], 12);

  // CPU expectation.
  double lo[3] = {1e30, 1e30, 1e30}, hi[3] = {-1e30, -1e30, -1e30};
  uint32_t expected_vertices = 0;
  for (int i = 0; i < 14; ++i) {
    const uint32_t x = batched[2 * (kListStart + i)], y = batched[2 * (kListStart + i) + 1];
    const int g = static_cast<int>(x >> 24) - kBase;
    const Meshlet& m = meshlets[g][x & 0xFFFFFF];
    const ControlPoint& c = cps[g][y & 0xFFFFF];
    expected_vertices += m.vertex_count;
    for (uint32_t v = 0; v < m.vertex_count; ++v) {
      const float* p = &positions[g][3 * uvi[g][m.vertex_offset + v]];
      double w[3];
      Rotate(c.rotation, p, w);
      for (int k = 0; k < 3; ++k) {
        w[k] += group_origin[g][k] + c.position[k] + origin[k];
        lo[k] = std::min(lo[k], w[k]);
        hi[k] = std::max(hi[k], w[k]);
      }
    }
  }

  // Resources and the game-like tables.
  ID3D12Resource* r_batched = Upload(batched.data(), batched.size() * 4);
  ID3D12Resource* r_offsets = Upload(offsets, sizeof(offsets));
  ID3D12Resource* r_counts = Upload(instance_counts, sizeof(instance_counts));
  ID3D12Resource *r_cp[2], *r_ml[2], *r_uvi[2], *r_pos[2];
  for (int g = 0; g < 2; ++g) {
    r_cp[g] = Upload(cps[g].data(), cps[g].size() * sizeof(ControlPoint));
    r_ml[g] = Upload(meshlets[g].data(), meshlets[g].size() * sizeof(Meshlet));
    r_uvi[g] = Upload(uvi[g].data(), uvi[g].size() * 4);
    r_pos[g] = Upload(positions[g].data(), positions[g].size() * 4);
  }
  ID3D12Resource* r_globals = Upload(globals.data(), globals.size());
  ID3D12Resource* r_view = Upload(view.data(), view.size());
  ID3D12Resource* r_groups = Upload(groups.data(), groups.size());
  D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 72,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  ID3D12DescriptorHeap* heap = nullptr;
  g_device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap));
  const UINT inc = g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const auto cpu = [&](UINT i) {
    D3D12_CPU_DESCRIPTOR_HANDLE h = heap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += SIZE_T{i} * inc;
    return h;
  };
  const auto gpu = [&](UINT i) { return heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t{i} * inc; };
  for (UINT i = 0; i < 64; ++i) TypedView(nullptr, DXGI_FORMAT_R32_UINT, 1, cpu(i));  // the rest of the game's table
  TypedView(r_batched, DXGI_FORMAT_R32G32_UINT, static_cast<UINT>(batched.size() / 2), cpu(0));
  TypedView(r_offsets, DXGI_FORMAT_R32_UINT, 4, cpu(1));
  TypedView(r_counts, DXGI_FORMAT_R32_UINT, 4, cpu(2));
  for (UINT g = 0; g < 2; ++g) {
    StructuredView(r_cp[g], 32, static_cast<UINT>(cps[g].size()), cpu(64 + g));
    StructuredView(r_ml[g], 16, static_cast<UINT>(meshlets[g].size()), cpu(66 + g));
    TypedView(r_uvi[g], DXGI_FORMAT_R32_UINT, static_cast<UINT>(uvi[g].size()), cpu(68 + g));
    TypedView(r_pos[g], DXGI_FORMAT_R32_FLOAT, static_cast<UINT>(positions[g].size()), cpu(70 + g));
  }

  std::string error;
  if (!ff7rt::read_test::Initialize(g_device, &error)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
  ID3D12CommandQueue* queue = nullptr;
  g_device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
  ID3D12CommandAllocator* allocator = nullptr;
  g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
  ID3D12GraphicsCommandList* list = nullptr;
  g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator, nullptr, IID_PPV_ARGS(&list));
  list->SetDescriptorHeaps(1, &heap);
  ff7rt::read_test::Inputs in;
  in.space0 = gpu(0);
  in.control_points = gpu(64);
  in.meshlets = gpu(66);
  in.unique_vertex_indices = gpu(68);
  in.positions = gpu(70);
  in.globals = r_globals->GetGPUVirtualAddress();
  in.view = r_view->GetGPUVirtualAddress();
  in.groups = r_groups->GetGPUVirtualAddress();
  ff7rt::read_test::Record(list, in, 1);
  list->Close();
  ID3D12CommandList* lists[] = {list};
  queue->ExecuteCommandLists(1, lists);
  ID3D12Fence* fence = nullptr;
  g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
  queue->Signal(fence, 1);
  HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  fence->SetEventOnCompletion(1, event);
  WaitForSingleObject(event, 10000);

  uint32_t w[64] = {};
  const bool read = ff7rt::read_test::ReadWords(1, w);
  std::printf("%s\n", ff7rt::read_test::Read(1).c_str());
  const auto from_sortable = [](uint32_t s) {
    const uint32_t u = (s & 0x80000000u) != 0 ? (s & 0x7FFFFFFFu) : ~s;
    float f;
    memcpy(&f, &u, 4);
    return static_cast<double>(f);
  };
  double worst = 0.0;
  for (int k = 0; k < 3; ++k) {
    worst = std::max(worst, std::abs(from_sortable(w[4 + k]) - lo[k]));
    worst = std::max(worst, std::abs(from_sortable(w[7 + k]) - hi[k]));
  }
  std::printf("expected: 14 meshlets, %u vertices, box %.1f..%.1f %.1f..%.1f %.1f..%.1f; largest box difference %.4f cm\n",
              expected_vertices, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], worst);
  UINT64 errors = 0;
  if (info != nullptr) {
    for (UINT64 i = 0; i < info->GetNumStoredMessages(); ++i) {
      SIZE_T size = 0;
      info->GetMessage(i, nullptr, &size);
      std::vector<char> buffer(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
      info->GetMessage(i, message, &size);
      if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) {
        ++errors;
        std::printf("debug layer: %s\n", message->pDescription);
      }
    }
  }
  const bool pass = read && w[0] == 14 && w[1] == expected_vertices && w[2] == 14 && w[3] == 0 && worst < 0.05 &&
                    w[15] == 0 && w[16] == 1 && errors == 0;
  std::printf("debug layer errors: %llu\n%s\n", static_cast<unsigned long long>(errors), pass ? "PASS" : "FAIL");
  ff7rt::read_test::Shutdown();
  return pass ? 0 : 1;
}
