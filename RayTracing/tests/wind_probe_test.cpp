// Run the live diagnostic on the base draw exported by tools/rdc/test_wind_probe.py.
// SPDX-License-Identifier: MIT
#include "geometry/wind_probe.hpp"

#include <wrl/client.h>

#include "gpu.hpp"

int main(int argc, char** argv) {
  using namespace ff7rt;
  using Microsoft::WRL::ComPtr;
  test::Gpu gpu;
  if (!gpu.Init(true)) return 2;
  ID3D12RootSignature* root = nullptr;
  ID3D12PipelineState* pso = nullptr;
  ID3D12PipelineState* publish = nullptr;
  const bool stage = argc == 2;
  std::string error;
  if (!wind_probe::Initialize(gpu.device, &root, &pso, &error, stage ? &publish : nullptr)) {
    gpu.DebugErrors();
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }
  test::DescriptorArena arena;
  D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 8,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (FAILED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&arena.heap)))) return 2;
  arena.increment = gpu.device->GetDescriptorHandleIncrementSize(desc.Type);
  ComPtr<ID3D12Resource> buffers[8];
  D3D12_GPU_DESCRIPTOR_HANDLE handles[8];
  constexpr UINT strides[] = {8, 4, 32, 16, 4, 144, 4, 4};
  for (UINT i = 0; i < 8; ++i) {
    const auto data = test::ReadFile("input" + std::to_string(i) + ".bin");
    if (data.empty() || data.size() % strides[i]) return 2;
    buffers[i].Attach(gpu.Default(data.data(), data.size()));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.NumElements = static_cast<UINT>(data.size() / strides[i]);
    if (i == 0) srv.Format = DXGI_FORMAT_R32G32_UINT;
    else if (i == 1 || i == 4) srv.Format = DXGI_FORMAT_R32_UINT;
    else if (i == 6) {
      srv.Format = DXGI_FORMAT_R32_TYPELESS;
      srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    } else srv.Buffer.StructureByteStride = strides[i];
    gpu.device->CreateShaderResourceView(buffers[i].Get(), &srv, arena.Cpu(i));
    handles[i] = arena.Gpu(i);
  }
  auto header = test::ReadArray<UINT>("survey.bin");
  const auto globals = test::ReadFile("globals.bin"), view = test::ReadFile("view.bin");
  if (header.size() != 2048 || globals.size() < 16 || view.size() < 2784) return 2;
  ComPtr<ID3D12Resource> g, v;
  g.Attach(gpu.Upload(globals));
  v.Attach(gpu.Upload(view));
  ComPtr<ID3D12Resource> cache;
  std::vector<UINT> seed(wind_probe::kCacheBytes / 4, 0xfeedface);
  if (stage)
    cache.Attach(gpu.Default(seed.data(), wind_probe::kCacheBytes, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  const auto run = [&]() {
    ComPtr<ID3D12Resource> output;
    output.Attach(gpu.Default(header.data(), 8192, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    gpu.Run([&](auto* list) {
      list->SetDescriptorHeaps(1, &arena.heap);
      wind_probe::Record(list, root, pso, handles, output->GetGPUVirtualAddress(), g->GetGPUVirtualAddress(),
                         v->GetGPUVirtualAddress(), 2, publish, stage ? cache->GetGPUVirtualAddress() : 0);
    });
    return gpu.ReadArray<UINT>(output.Get(), header.size());
  };
  const auto result = run();
  for (size_t i = 0; i < result.size(); ++i)
    if ((i < 12 || i >= 16) && result[i] != header[i]) return 1;
  std::printf("probe %u %u %u %u\n", result[12], result[13], result[14], result[15]);
  header[48] ^= 1;  // wrong fingerprint
  if (run() != header) return 1;
  header[48] ^= 1;
  header[10] = 0;  // not referenced
  if (run() != header) return 1;
  header[10] = 4;
  if (stage) {
    const bool expect = std::string(argv[1]) == "--stage";
    if (result[15] != (expect ? 2u : 1u)) return 1;
    const auto data = gpu.ReadArray<UINT>(cache.Get(), seed.size());
    const auto reference = test::ReadArray<UINT>("cache.bin");
    if (reference.size() * 2 != data.size()) return 1;
    if (expect && !std::equal(reference.begin(), reference.end(), data.begin())) return 1;
    const auto& wanted = expect ? reference : seed;
    if (!std::equal(data.begin() + reference.size(), data.end(), wanted.begin())) return 1;
    publish->Release();
  } else {
    header[7] = UINT32_MAX;  // invalid batch
    if (run()[14] != 1) return 1;
  }
  pso->Release();
  root->Release();
  arena.heap->Release();
  return gpu.DebugErrors() ? 1 : 0;
}
