// Refit animated, alpha-tested instances and compare their silhouettes with fresh builds.
// Input and checks in tools/rdc/foliage_refit.py. Run only in its temporary directory.
// SPDX-License-Identifier: MIT

#include <wrl/client.h>

#include <numeric>

#include "gpu.hpp"
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "kFoliageBend.h"
#include "measure.hpp"
#include "ray_passes.hpp"

using Microsoft::WRL::ComPtr;
using namespace ff7rt;

namespace {
using Buffer = ComPtr<ID3D12Resource>;
using Build = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC;
using Info = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO;

UINT64 Align(UINT64 n) {
  return (n + 255) & ~UINT64{255};
}

bool Write(const std::string& name, const std::vector<uint8_t>& data) {
  std::ofstream file(name, std::ios::binary);
  file.write(reinterpret_cast<const char*>(data.data()), data.size());
  file.close();
  return file.good();
}

int Run(test::Gpu& gpu, bool timing) {
  ComPtr<ID3D12Device5> device;
  if (FAILED(gpu.device->QueryInterface(IID_PPV_ARGS(&device)))) return 2;
  auto upload = [&](const auto& v) {
    Buffer buffer;
    buffer.Attach(gpu.Default(v.data(), v.size() * sizeof(v[0])));
    return buffer;
  };
  const auto counts = test::ReadArray<UINT>("counts.bin");
  const auto settings = test::ReadArray<UINT>("settings.bin");
  const auto weights = test::ReadArray<float>("weights.bin");
  const auto phases = test::ReadArray<float>("phases.bin");
  const auto source = test::ReadFile("rest.bin"), animation = test::ReadFile("wind.bin");
  const auto records = test::ReadFile("records.bin"), uv = test::ReadFile("uv.bin"),
             masks = test::ReadFile("masks.bin");
  const auto rays = test::ReadFile("rays.bin");
  const UINT64 total = std::accumulate(counts.begin(), counts.end(), UINT64{0});
  if (!total || total > 1000000 || counts.size() > 256 || weights.empty() || weights.size() > 16 ||
      settings.size() != 2 || !settings[0] || !settings[1] || phases.size() != 5 || animation.empty() ||
      animation.size() > UINT32_MAX || animation.size() % 16 ||
      UINT64{settings[0]} * settings[1] != animation.size() / 16 || source.size() != total * 48 ||
      records.size() != counts.size() * 8 || uv.size() != total * 12 || masks.size() != counts.size() * 32768 ||
      rays.empty() || rays.size() % 32 || rays.size() / 32 > 65535 * 64)
    return 2;
  const UINT copies = static_cast<UINT>(weights.size()), triangles = static_cast<UINT>(total);
  const UINT geometries = static_cast<UINT>(counts.size()), samples = static_cast<UINT>(rays.size() / 32);
  const UINT64 soup_size = total * 36 * copies;
  const auto rest = upload(source), wind = upload(animation), fade = upload(weights), table = upload(records);
  const auto texcoords = upload(uv), pool = upload(masks), origins = upload(rays);
  Buffer soup, hits;
  soup.Attach(gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, soup_size, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  hits.Attach(gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, samples * 16, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pso;
  root.Attach(compute::MakeRoot(device.Get(), 3, 1, 6, "bend", &error));
  if (root)
    pso.Attach(compute::MakePipeline(device.Get(), root.Get(), kFoliageBend, sizeof(kFoliageBend), "bend", &error));
  if (!pso || !test::InitializeRayPasses(device.Get(), &error)) {
    fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }
  std::vector<Build> builds(copies);
  std::vector<std::vector<D3D12_RAYTRACING_GEOMETRY_DESC>> descs(copies);
  std::vector<D3D12_RAYTRACING_INSTANCE_DESC> instances(copies);
  Info info = {};
  for (UINT i = 0; i < copies; ++i) {
    std::vector<accel::SoupGeometry> parts;
    auto address = soup->GetGPUVirtualAddress() + total * 36 * i;
    for (UINT n : counts) {
      if (!n) return 2;
      parts.push_back({address, n});
      address += n * 36;
    }
    builds[i].Inputs = accel::BlasInputs(parts, &descs[i], accel::kCharacterBlas, D3D12_RAYTRACING_GEOMETRY_FLAG_NONE);
  }
  device->GetRaytracingAccelerationStructurePrebuildInfo(&builds[0].Inputs, &info);
  if (!info.ResultDataMaxSizeInBytes) return 2;
  const UINT64 per = Align(info.ResultDataMaxSizeInBytes);
  const UINT64 temp = Align(std::max(info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes));
  Buffer bottom, top, scratch;
  bottom.Attach(gpu.Accel(per * copies));
  if (!bottom) return 2;
  for (UINT i = 0; i < copies; ++i) {
    auto& desc = instances[i];
    desc.Transform[0][0] = desc.Transform[1][1] = desc.Transform[2][2] = 1;
    desc.Transform[0][3] = 8192.f * i;  // separate orthographic test strips
    desc.InstanceMask = 255;
    desc.AccelerationStructure = builds[i].DestAccelerationStructureData = bottom->GetGPUVirtualAddress() + i * per;
  }
  const auto placements = upload(instances);
  Build scene = {};
  scene.Inputs = accel::TlasInputs(placements->GetGPUVirtualAddress(), copies);
  Info tlas = {};
  device->GetRaytracingAccelerationStructurePrebuildInfo(&scene.Inputs, &tlas);
  top.Attach(gpu.Accel(tlas.ResultDataMaxSizeInBytes));
  scratch.Attach(gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, std::max(temp * copies, tlas.ScratchDataSizeInBytes),
                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
  if (!top || !scratch) return 2;
  scene.DestAccelerationStructureData = top->GetGPUVirtualAddress();
  scene.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
  for (UINT i = 0; i < copies; ++i)
    builds[i].ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress() + i * temp;
  printf("%u poses x %u triangles, BLAS %llu, soup %llu, scratch %llu bytes\n", copies, triangles, per * copies,
         soup_size, temp * copies);

  auto trace_masked = [&](ID3D12GraphicsCommandList* list) {
    test::CutOutScene cut{scene.DestAccelerationStructureData,
                          table->GetGPUVirtualAddress(),
                          texcoords->GetGPUVirtualAddress(),
                          pool->GetGPUVirtualAddress(),
                          {geometries, triangles, geometries}};
    test::RecordCutOutRays(list, cut, origins->GetGPUVirtualAddress(), samples, hits->GetGPUVirtualAddress());
  };
  auto record = [&](ID3D12GraphicsCommandList* list, float phase, float strength, bool refit, bool trace) {
    ComPtr<ID3D12GraphicsCommandList4> rt;
    list->QueryInterface(IID_PPV_ARGS(&rt));
    list->SetComputeRootSignature(root.Get());
    list->SetPipelineState(pso.Get());
    list->SetComputeRootShaderResourceView(0, rest->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(1, wind->GetGPUVirtualAddress());
    list->SetComputeRootShaderResourceView(2, fade->GetGPUVirtualAddress());
    list->SetComputeRootUnorderedAccessView(3, soup->GetGPUVirtualAddress());
    struct {
      UINT corners, bytes, frames, stride;
      float phase, strength;
    } params = {triangles * 3, static_cast<UINT>(animation.size()), settings[0], settings[1], phase, strength};
    list->SetComputeRoot32BitConstants(4, 6, &params, 0);
    list->Dispatch((params.corners + 63) / 64, copies, 1);
    compute::Transition(list, soup.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    for (Build b : builds) {
      if (refit) {
        b.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        b.SourceAccelerationStructureData = b.DestAccelerationStructureData;
      }
      rt->BuildRaytracingAccelerationStructure(&b, 0, nullptr);
    }
    compute::UavBarrier(list);
    if (!trace) return;
    rt->BuildRaytracingAccelerationStructure(&scene, 0, nullptr);
    compute::UavBarrier(list);
    trace_masked(list);
  };
  gpu.Run([&](auto* list) { record(list, 0, 0, false, !timing); });
  if (timing) {
    test::Timer timer(gpu);
    for (int round = 0; round < 4; ++round) {
      const bool refit = round == 0 || round == 3;
      gpu.Run([&](auto* list) { record(list, 0, 0, false, false); });
      int frame = 0;
      double ms = timer.Median(51, [&](auto* list) { record(list, frame++ * 0.05f, 1, refit, false); });
      gpu.Run([&](auto* list) { record(list, phases[0], 1, refit, true); });
      printf("%s median %.4f ms, masked rays %.4f ms\n", refit ? "refit" : "rebuild", ms,
             timer.Median(21, trace_masked));
    }
  } else {
    if (!Write("static.bin", gpu.Read(hits.Get(), samples * 16))) return 1;
    gpu.Run([&](auto* list) {
      test::RecordRayTest(list, scene.DestAccelerationStructureData, origins->GetGPUVirtualAddress(), samples,
                          hits->GetGPUVirtualAddress());
    });
    if (!Write("opaque.bin", gpu.Read(hits.Get(), samples * 16))) return 1;
    for (size_t i = 0; i < phases.size(); ++i) {
      const auto suffix = std::to_string(i) + ".bin";
      // Four quarter cycles, 60 updates apiece. Only read back the checkpoints.
      if (i) {
        for (int j = 1; j < 60; ++j) {
          const float phase = phases[i - 1] + settings[0] * (j / 240.f);
          gpu.Run([&](auto* list) { record(list, phase, 1, true, false); });
        }
      }
      gpu.Run([&](auto* list) { record(list, phases[i], 1, true, true); });
      if (!Write("update" + suffix, gpu.Read(hits.Get(), samples * 16)) ||
          !Write("soup" + suffix, gpu.Read(soup.Get(), soup_size)))
        return 1;
    }
    for (size_t i = 0; i < phases.size(); ++i) {
      gpu.Run([&](auto* list) { record(list, phases[i], 1, false, true); });
      if (!Write("fresh" + std::to_string(i) + ".bin", gpu.Read(hits.Get(), samples * 16))) return 1;
    }
  }
  return gpu.DebugErrors() ? 1 : 0;
}
}  // namespace

int main(int argc, char** argv) {
  const bool timing = argc == 2 && std::string(argv[1]) == "--time";
  test::Gpu gpu;
  if (!gpu.Init(!timing, !timing)) return 2;
  int result = Run(gpu, timing);
  test::ShutdownRayPasses();
  return result;
}
