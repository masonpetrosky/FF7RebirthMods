// Replay the two cut meshes in a fragmented soup. No game descriptor is needed after Positions.
// SPDX-License-Identifier: MIT
#include <wrl/client.h>

#include "capture/survey.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "kSurveyBaseWindMap.h"
#include "kSurveyShadowMeshWindMap.h"

int main(int argc, char** argv) {
  using namespace ff7rt;
  using Microsoft::WRL::ComPtr;
  if (argc != 2) return 2;
  auto vertices = test::ReadArray<UINT>(argv[1]);
  constexpr UINT triangles = 59935, first = 50344, prefix = 79, request = 2;
  if (vertices.size() != triangles * 3) return 2;
  test::Gpu gpu;
  if (!gpu.Init(true)) return 2;
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(
      gpu.device,
      {compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 99), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 99),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 99), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, 99),
       compute::RootConstants(0, 99, 12)},
      "wind map", &error));
  if (!root) return 2;
  constexpr UINT status = (64 + survey::kElements * 64 + 32 * request) / 4;
  constexpr UINT report = (survey::kRangesAt + 20 * request) / 4;
  constexpr UINT start = 64, total = prefix + triangles + 5;
  std::vector<UINT> args(survey::kDecodeRequestBytes / 4);
  auto* r = args.data() + request * 16;
  r[0] = 0xfd778f3e;
  r[1] = 0xa5196a80;
  r[2] = 2;
  r[8] = 16;
  r[9] = start * 4;
  r[10] = total;
  r[11] = 12;
  survey::SoupMap map;
  map.pieces[0] = {0, triangles - first + 23};
  map.pieces[1] = {prefix + first, 0};
  memcpy(args.data() + survey::kSoupMapsOffset / 4 + request * sizeof(map) / 4, &map, sizeof(map));
  std::vector<UINT> uv((total + 32) * 3, UINT_MAX);
  std::vector<UINT> before(start + vertices.size() + 16, 0xdeadbeef);
  before[6] = prefix;
  before[7] = prefix + first;
  before[8] = prefix + triangles;
  auto expected = before;
  for (UINT i = 0; i < vertices.size(); ++i) {
    uv[map.At(prefix + i / 3) * 3 + i % 3] = vertices[i];
    expected[start + i] = i < first * 3 ? vertices[i] - 93731 : vertices[i] - 177560 + 49102;
  }
  for (bool shadow : {false, true}) {
    ComPtr<ID3D12PipelineState> pipeline;
    pipeline.Attach(compute::MakePipeline(
        gpu.device, root.Get(), shadow ? kSurveyShadowMeshWindMap : kSurveyBaseWindMap,
        shadow ? sizeof(kSurveyShadowMeshWindMap) : sizeof(kSurveyBaseWindMap), "wind map", &error));
    if (!pipeline) return 2;
    for (int scenario = 0; scenario < 5; ++scenario) {
      std::vector<UINT> header(survey::kRecordStride / 4);
      header[status + 1] = 1;
      auto input = uv;
      auto requests = args;
      if (scenario == 1) header[status + 6] = 1;  // stale
      if (scenario == 2) requests[request * 16] ^= 1;
      if (scenario == 3) requests[request * 16 + 9] = UINT_MAX;
      if (scenario == 4) input[map.At(prefix) * 3] = UINT_MAX;
      const auto buffer = [&](const std::vector<UINT>& v) {
        ComPtr<ID3D12Resource> p;
        p.Attach(gpu.Default(v.data(), v.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
        return p;
      };
      auto records = buffer(header), arena = buffer(before), soup = buffer(input);
      ComPtr<ID3D12Resource> upload;
      upload.Attach(gpu.Upload(requests));
      gpu.Run([&](auto* list) {
        list->SetComputeRootSignature(root.Get());
        list->SetPipelineState(pipeline.Get());
        list->SetComputeRootUnorderedAccessView(0, records->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(1, arena->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(2, soup->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(3, upload->GetGPUVirtualAddress());
        const UINT constants[12] = {0, request + 1, static_cast<UINT>(before.size() * 4), 0, total + 32, 0, 1, request};
        list->SetComputeRoot32BitConstants(4, 12, constants, 0);
        list->Dispatch((triangles + 63) / 64, 1, 1);
        compute::UavBarrier(list);
      });
      const auto result = gpu.ReadArray<UINT>(records.Get(), header.size());
      const auto output = gpu.ReadArray<UINT>(arena.Get(), before.size());
      if (gpu.ReadArray<UINT>(soup.Get(), input.size()) != input) return 1;
      survey::VertexRange stats{};
      memcpy(&stats, result.data() + report, sizeof(stats));
      if (stats.WallMapMatches() != (scenario == 0)) return 1;
      if (scenario == 0 && output != expected) return 1;
      if (scenario > 0 && scenario < 4 && (output != before || result != header)) return 1;
      if (scenario == 4 && (stats.inverted_first != triangles - 1 || output[start] != before[start])) return 1;
      for (UINT i = 0; i < header.size(); ++i)
        if ((i < report || i >= report + 5) && result[i] != header[i]) return 1;
    }
  }
  if (gpu.DebugErrors()) return 1;
  std::puts("Wind map: base and shadow, fragmented soup and four rejection cases passed");
  return 0;
}
