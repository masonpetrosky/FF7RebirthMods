// Replay the actual two cache and two pose shaders with a captured Gongaga cut.
// Called from tools/rdc/test_foliage_pose.py in a temporary directory.
// SPDX-License-Identifier: MIT
#include "geometry/foliage_pose.hpp"

#include <wrl/client.h>

#include <cstdio>
#include <fstream>

#include "gpu.hpp"

int main() {
  using namespace ff7rt;
  using Microsoft::WRL::ComPtr;
  test::Gpu gpu;
  if (!gpu.Init(true)) return 2;
  ComPtr<ID3D12RootSignature> cache_root, root;
  ComPtr<ID3D12PipelineState> stage, publish, select, pose;
  std::string error;
  if (!foliage::Initialize(gpu.device, &cache_root, &stage, &publish, &root, &select, &pose, &error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }
  test::DescriptorArena views;
  D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 4,
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (FAILED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&views.heap)))) return 2;
  views.increment = gpu.device->GetDescriptorHandleIncrementSize(desc.Type);
  ComPtr<ID3D12Resource> streams[4];
  D3D12_GPU_DESCRIPTOR_HANDLE handles[4];
  for (UINT i = 0; i < 4; ++i) {
    const auto data = test::ReadFile("stream" + std::to_string(i) + ".bin");
    if (data.empty() || data.size() % 4) return 2;
    streams[i].Attach(gpu.Default(data.data(), data.size()));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Buffer.NumElements = static_cast<UINT>(data.size() / 4);
    if (i == 3) srv.Buffer.StructureByteStride = 4;
    else {
      srv.Format = DXGI_FORMAT_R32_TYPELESS;
      srv.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    }
    gpu.device->CreateShaderResourceView(streams[i].Get(), &srv, views.Cpu(i));
    handles[i] = views.Gpu(i);
  }
  const auto copies = test::ReadFile("copies.bin"), view = test::ReadFile("view.bin");
  const bool tree = copies.size() == 735 * 32 + 19 * 144;
  const UINT count = tree ? foliage::kTreeTriangles : 12753, report = foliage::kCacheBytes, map = report + 4,
             placements = map + count * 12;
  const UINT half = tree ? foliage::kTreeHalf : foliage::kHalf;
  const UINT cache_start = tree ? foliage::kTreeCache : foliage::kHalf;
  constexpr auto flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  auto uav = [&](const std::vector<uint8_t>& data) {
    ComPtr<ID3D12Resource> r;
    r.Attach(gpu.Default(data.data(), data.size(), 0, flags));
    return r;
  };
  const auto vertices = test::ReadFile("soup.bin"), indices = test::ReadFile("indices.bin");
  if (vertices.size() != count * 36 || indices.size() != count * 12 ||
      (!tree && copies.size() != 115357 * 32 + 27 * 144) || view.size() < 2816 + 16 + 12)
    return 2;
  std::vector<uint8_t> work(placements + 15186 * 16);
  memcpy(work.data() + map, indices.data(), indices.size());
  auto arena = uav(work);
  auto cache = [&](bool referenced) {
    std::vector<uint8_t> h(64 + 64 * 64);
    h[40] = static_cast<uint8_t>(referenced);
    const UINT64 fingerprint = tree ? 0x8d592a035471e927ull : 0x4f0fe1a4038b8541ull;
    memcpy(h.data() + 64, &fingerprint, 8);
    auto survey = uav(h);
    gpu.Run([&](auto* list) {
      list->SetDescriptorHeaps(1, &views.heap);
      foliage::Stage(list, cache_root.Get(), stage.Get(), publish.Get(), handles, survey->GetGPUVirtualAddress(),
                     arena->GetGPUVirtualAddress(), 0);
    });
    return gpu.ReadArray<UINT>(survey.Get(), 16)[15];
  };
  if (cache(false) || cache(true) != (tree ? 8u : 7u)) return 1;
  // A later replay with one changed clip must not overwrite the known-good half.
  const auto verified = gpu.Read(arena.Get(), half, cache_start);
  const auto keys = test::ReadFile("stream0.bin");
  const UINT edit = tree ? 54543168 : 42240;
  if (edit >= keys.size()) return 2;
  const uint8_t changed = keys[edit] ^ 1;
  ComPtr<ID3D12Resource> patch;
  patch.Attach(gpu.Upload(&changed, 1));
  gpu.Run([&](auto* list) { list->CopyBufferRegion(streams[0].Get(), edit, patch.Get(), 0, 1); });
  if (cache(true) != (tree ? 0u : 5u) || gpu.Read(arena.Get(), half, cache_start) != verified) return 1;
  ComPtr<ID3D12Resource> c, v;
  c.Attach(gpu.Upload(copies));
  v.Attach(gpu.Upload(view));
  const UINT size = count + (tree ? count : foliage::kPoseTriangles);
  auto source = vertices;
  source.resize(size * 36);
  auto soup = uav(source);
  std::vector<uint8_t> attributes(size * 12);
  for (UINT i = 0; i < count * 12; ++i) attributes[i] = static_cast<uint8_t>(i);
  auto uv = uav(attributes), records = uav(attributes), albedo = uav(attributes);
  foliage::Params params = {foliage::kHalf, map, 0,      115357 * 32, {0, 3007, 11287}, count, {}, 0,
                            placements,     27,  report, 7,           0xfffff000,       1,     {}, {4096, 8192, 2048}};
  if (tree) {
    params.available = foliage::kTreeFlag;
    params.cache = cache_start;
    params.primitives = 735 * 32;
    params.source[1] = foliage::kTreeWood;
    params.records_out = 38;
  }
  memcpy(params.group_origin, view.data() + 2816 + 16, 12);
  gpu.Run([&](auto* list) {
    foliage::Record(list, root.Get(), select.Get(), pose.Get(), params, c.Get(), arena.Get(), soup.Get(), uv.Get(),
                    records.Get(), albedo.Get(), v->GetGPUVirtualAddress() + 2816, v->GetGPUVirtualAddress());
  });
  auto save = [&](const char* path, ID3D12Resource* src, UINT bytes, UINT offset) {
    const auto data = gpu.Read(src, bytes, offset);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(data.data()), data.size());
    out.close();
    return out.good() && data.size() == bytes;
  };
  const UINT n = tree ? 40 : 33;
  if (!save("report.bin", arena.Get(), 4, report) ||
      !save("placed.bin", arena.Get(), (tree ? 18 : 15186) * 16, placements) ||
      !save("result.bin", soup.Get(), size * 36, 0) || !save("uv.bin", uv.Get(), size * 12, 0) ||
      !save("records.bin", records.Get(), n * 8, 0) || !save("albedo.bin", albedo.Get(), n * 4, 0))
    return 1;
  if (tree) return gpu.DebugErrors() ? 1 : 0;
  // Losing the mesh mapping must clear every eligible placement, including previous valid replacements.
  params.available = 0;
  gpu.Run([&](auto* list) {
    foliage::Record(list, root.Get(), select.Get(), pose.Get(), params, c.Get(), arena.Get(), soup.Get(), uv.Get(),
                    records.Get(), albedo.Get(), v->GetGPUVirtualAddress() + 2816, v->GetGPUVirtualAddress());
  });
  const auto empty = gpu.Read(arena.Get(), 15186 * 16, placements);
  for (auto b : empty)
    if (b) return 1;
  return gpu.DebugErrors() ? 1 : 0;
}
