// LocalVF opaque prepass. Indirect execution, culling, invalid indices, capacity and an actual
// BLAS build under GPU validation. --reference <dir> also replays a RenderDoc mesh dispatch.
// SPDX-License-Identifier: MIT
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "capture/capture_manager.hpp"
#include "capture/cut_history.hpp"
#include "capture/decode_batches.hpp"
#include "geometry/draws.hpp"
#include "gpu.hpp"
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "gpu/view_layout.h"

namespace {
using namespace ff7rt;
void StreamingCuts(test::Checks& check) {
  using Batches = capture::DecodeBatches;
  Batches requests;
  for (uint32_t i = 0; i < 48; ++i) {
    requests.Offer({i, i + 100}, Batches::Recent(73, i == 42 ? 68 : i, 5, 4), i == 16 || i == 28, i == 16);
  }
  requests.Select(73);
  check(requests.batch[Batches::kBase].size() == 1 && requests.batch[Batches::kBase][0].ticket == 142,
        "a visible group gets a request past 32 absent groups");
  check(requests.batch[Batches::kShadow].size() == 2 && requests.batch[Batches::kShadowNoUv].size() == 1 &&
            requests.batch[Batches::kShadowNoUv][0].ticket == 128,
        "a shadow-only pass can serve size and expired requests before UV-dependent decodes");
  check(Batches::Recent(100, 91, 5, 4) && !Batches::Recent(100, 90, 5, 4) && !Batches::Recent(1, 0, 5, 4) &&
            Batches::Recent(1, 0, 0, 4),
        "periodic surveys allow one readback interval and require a real match");
  std::array<uint32_t, 65> count{};
  for (uint32_t frame = 0; frame < count.size(); ++frame) {
    requests.Clear();
    for (uint32_t i = 0; i < count.size(); ++i) requests.Offer({i, 100 + i}, true, false, false);
    requests.Select(frame);
    check(requests.batch[Batches::kBase].size() == survey::kMaxRequests, "a full batch stays inside the GPU limit");
    for (auto [fp, ticket] : requests.batch[Batches::kBase]) count.at(ticket - 100) += ticket == 100 + fp;
  }
  for (uint32_t seen : count) check(seen == survey::kMaxRequests, "all visible groups get equal access");
  using Match = capture::CutHistory::Match;
  capture::CutHistory history;
  history.Reset(0, true);
  check(history.Revisit(1, true) == Match::kUnknown, "unknown mips get a cut");
  history.Note(1, Match::kCoarser, true);
  for (int i = 0; i < 100; ++i) {
    check(history.Revisit(0, true) == Match::kSame, "return to the active mip table, including zero");
    check(history.Revisit(1, false) == Match::kUnknown && history.considered == 0,
          "immediate coarsening bypasses history");
    check(history.Revisit(1, true) == Match::kCoarser, "revisit of a coarser set");
    check(history.Revisit(1, true) == Match::kUnknown, "continuing coarser set still checked for expiry");
  }
  history.Note(2, Match::kSame, false);
  check(history.Revisit(0, true) == Match::kSame && history.Revisit(2, true) == Match::kUnknown,
        "a predicted mip set cannot be reused");
  check(history.Revisit(0, true, true) == Match::kSame, "rejected change back at the active cut needs no copy");
  history.Rejected(2, 30);
  check(!history.Settling(3, 73, 70) && history.Settling(2, 73, 70) && !history.Settling(2, 82, 70) &&
            !history.Settling(2, 210, 209),
        "only a failed selection waits for a stable mip table, with a deadline under continuous churn");
  history.Reset(3, true);
  check(history.Revisit(1, true) == Match::kUnknown && !history.Settling(2, 73, 70),
        "new active cut invalidates all earlier decisions");
  for (int i = 4; i <= 20; ++i) history.Note(i, Match::kSame, true);
  check(history.Revisit(3, true) == Match::kUnknown && history.Revisit(19, true) == Match::kSame,
        "bounded history evicts old tables");
}

using Bytes = std::vector<uint8_t>;
struct Buffers {
  std::array<Bytes, 7> srv;
  Bytes globals, view, args;
};

template <typename T>
Bytes Pack(std::initializer_list<T> values) {
  Bytes b(values.size() * sizeof(T));
  memcpy(b.data(), values.begin(), b.size());
  return b;
}

Buffers Example() {
  Buffers b;
  // A second primitive, a nonidentity transform and the pretranslation.
  b.srv[0].resize(56 * 16);
  const float transform[] = {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 2, 0, 102, 103, 104, 1};
  memcpy(b.srv[0].data() + 28 * 16, transform, sizeof(transform));
  b.srv[1] = Pack<uint32_t>({3, 0, 1, 0, 3, 3, 1, 1, 3, 12, 1, 0, 3, 0, 1, 32, 3, 0, 1, 2});
  b.srv[2] = Pack<uint32_t>({0, 1, 2, 0, 2, 0xffffffffu});
  b.srv[3] = Pack<uint32_t>({(2 << 20) | (1 << 10), (2 << 20) | (1 << 10), 3});
  b.srv[4] = Pack<float>({1, 0, 0, 0, 2, 0, 0, 0, 3});
  // Global offset 1. The high bits encode material, not part of the meshlet index.
  b.srv[5] = Pack<uint32_t>({0, 0, 1, 0x600000, 2, 0, 0xffffffffu, 0, 1, 1, 1, 2, 1, 3, 1, 4, 1, 0xfffff});
  b.srv[6] = Pack<int32_t>({0, 0, 1, -1});
  b.globals = Pack<uint32_t>({0, 0, 0, 0, 1, 1});
  b.view.resize(FF7RT_VIEW_ROWS * 16);
  const float pre[] = {-100, -100, -100};
  memcpy(b.view.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, pre, sizeof(pre));
  b.args = Pack<uint32_t>({12, 1, 1});  // extra groups also check the end of Visible
  return b;
}

// A chapter load sends many lists of culled sections, then splits a floor unevenly
// between a few lists. Interleave a discarded list and repeat past the BLAS quarantine.
void Burst(test::Gpu& gpu, test::Checks& check, capture::Manager& manager, draws::MeshletDispatch d,
           ID3D12Resource* scene_data, ID3D12Resource* positions) {
  // Update the game's mapped buffers in place. No change in descriptor or virtual
  // address. A hit for the old geometry even for one frame would be a stale caster.
  const auto update = [&](ID3D12Resource* r, size_t offset, float value) {
    const D3D12_RANGE none{0, 0}, changed{offset, offset + sizeof(float)};
    void* data = nullptr;
    if (FAILED(r->Map(0, &none, &data))) std::exit(2);
    memcpy(static_cast<uint8_t*>(data) + offset, &value, sizeof(float));
    r->Unmap(0, &changed);
  };
  uint64_t original = 0, replacement = 0;
  uint64_t submitted = 0;
  manager.SetSceneOn(false);
  for (int i = 0; i < 7; ++i) {
    manager.AtPresent();
    check(!manager.WantsDraws() && !manager.Wants(PassKind::kBase) && !manager.Wants(PassKind::kShadowMesh),
          "no background geometry while lighting is off");
  }
  manager.SetSceneOn(true);
  manager.AtPresent();
  check(manager.WantsDraws() && manager.Wants(PassKind::kBase) && manager.Wants(PassKind::kShadowMesh),
        "survey immediately when lighting resumes");
  for (uint32_t frame = 1; frame <= 40; ++frame) {
    d.view_frame = frame;
    d.view_key = 100 + frame;
    const uint32_t lists = frame == 1 || frame == 36 ? 14 : 2;
    const float scale = frame >= 15 ? -2.0f : 2.0f;
    const bool changed = frame >= 21 && frame <= 32;
    update(scene_data, 28 * 16 + 12 * 4, 102.0f + frame);
    update(scene_data, 28 * 16 + 10 * 4, scale);
    update(positions, 0, changed ? 5.0f : 1.0f);
    for (uint32_t i = 0; i <= lists; ++i) {
      capture::ListWork work;
      work.meshlets.assign(i == lists ? 12 : 1, d);
      if (i == (frame % 2)) {
        ID3D12CommandAllocator* allocator = nullptr;
        ID3D12GraphicsCommandList* list = nullptr;
        gpu.NewList(&allocator, &list);
        manager.AtClose(list, &work);
        list->Close();
        manager.AtReset(&work);
        list->Release();
        allocator->Release();
        continue;
      }
      submitted += work.meshlets.size();
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        manager.AtClose(list, &work);
        manager.AtExecute(gpu.queue(), &work);
      });
    }
    uint64_t at = 0;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      capture::ListWork work;
      capture::Manager::SceneView scene;
      std::string why;
      const bool ok = manager.AtLightDraw(list, &work, d.view, d.view_key, &scene, &why);
      check(ok, "LocalVF scene " + why);
      if (ok) {
        at = scene.instances - manager.instances()->GetGPUVirtualAddress() + capture::Manager::kSceneDrawSlots * 64;
        manager.AtPassDone(list, &work);
      }
      manager.AtClose(list, &work);
      manager.AtExecute(gpu.queue(), &work);
    });
    if (at) {
      D3D12_RAYTRACING_INSTANCE_DESC entries[2];
      const Bytes raw = gpu.Read(manager.instances(), sizeof(entries), at);
      memcpy(entries, raw.data(), sizeof(entries));
      const auto& e = entries[0];
      check(!entries[1].AccelerationStructure, "duplicate placement");
      if (e.AccelerationStructure) {
        const float expected[3][4] = {{0, -1, 0, 2.0f + frame}, {1, 0, 0, 3}, {0, 0, scale, 4}};
        check(!memcmp(e.Transform, expected, sizeof(expected)), "live translation, pre-view offset and mirror");
        check(e.InstanceMask == 0x75 && (e.InstanceID & 0x800000) && e.Flags == 3, "opaque moving prop");
        if (changed) {
          if (!replacement) replacement = e.AccelerationStructure;
          check(e.AccelerationStructure != original && e.AccelerationStructure == replacement, "stale replacement");
        } else {
          if (!original) original = e.AccelerationStructure;
          check(e.AccelerationStructure == original, "unchanged shape reused across transforms");
        }
      } else {
        check(frame < 8 || (changed && frame < 28), "missing warm placement");
      }
    }
    check(!manager.SceneInstances(d.view_key), "cached meshlets never displace character or prop slots");
    manager.AtPresent();
    gpu.WaitIdle();
  }
  manager.AtPresent();
  gpu.WaitIdle();
  const auto stats = manager.stats();
  std::printf("LocalVF managed burst: %llu sections submitted, %llu triangles requested, %llu skipped\n", submitted,
              stats.meshlet_triangles, stats.meshlet_skipped);
  std::printf("LocalVF: %llu frames, %llu built, %llu placed, %llu duplicates, %llu misses, %llu invalid\n",
              stats.meshlet_frames, stats.meshlet_builds, stats.meshlet_placed, stats.meshlet_copies,
              stats.meshlet_misses, stats.meshlet_bad);
  check(stats.meshlet_triangles == submitted * 3, "the list's GPU counters reach the readback");
  check(stats.meshlet_frames == 40 && stats.meshlet_bad == submitted * 2, "malformed triangles excluded");
  check(stats.meshlet_builds == 2 && original && replacement, "each unique geometry built exactly once");
  check(stats.meshlet_placed >= 30 && stats.meshlet_placed < 40, "one placement per warm frame");
  check(stats.meshlet_placed + stats.meshlet_misses + stats.meshlet_copies == submitted,
        "every good triangle is requested, placed or deduplicated");
  check(!stats.guarded_instances && !stats.meshlet_skipped && !stats.meshlet_overflows, "burst fits");
}

void Run(test::Gpu& gpu, test::Checks& check, capture::Manager& manager, const Buffers& b, uint32_t limit,
         uint32_t copies, const std::filesystem::path& reference = {}) {
  test::DescriptorArena arena;
  D3D12_DESCRIPTOR_HEAP_DESC heap{};
  heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
  heap.NumDescriptors = 7;
  heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (FAILED(gpu.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&arena.heap)))) std::exit(2);
  arena.increment = gpu.device->GetDescriptorHandleIncrementSize(heap.Type);
  std::vector<ID3D12Resource*> resources;
  const auto own = [&](ID3D12Resource* r) {
    if (!r) std::exit(2);
    resources.push_back(r);
    return r;
  };
  constexpr DXGI_FORMAT formats[] = {DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN,   DXGI_FORMAT_UNKNOWN,
                                     DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R32G32_UINT,
                                     DXGI_FORMAT_R32_SINT};
  constexpr uint32_t sizes[] = {16, 16, 4, 4, 4, 8, 4};
  for (uint32_t i = 0; i < 7; ++i) {
    const auto& bytes = b.srv[i];
    if (bytes.empty() || bytes.size() % sizes[i]) std::exit(2);
    ID3D12Resource* r = own(gpu.Upload(bytes));
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = formats[i];
    if (srv.Format == DXGI_FORMAT_UNKNOWN) srv.Buffer.StructureByteStride = sizes[i];
    srv.Buffer.NumElements = static_cast<UINT>(bytes.size() / sizes[i]);
    gpu.device->CreateShaderResourceView(r, &srv, arena.Cpu(i));
  }
  if (b.view.size() < FF7RT_VIEW_ROWS * 16 || b.globals.size() < 24 || b.args.size() != 12) std::exit(2);
  draws::MeshletDispatch d;
  d.table = arena.Gpu(0);
  d.heap = arena.heap;
  d.globals = own(gpu.Upload(b.globals))->GetGPUVirtualAddress();
  d.view = own(gpu.Upload(b.view))->GetGPUVirtualAddress();
  d.arguments = own(gpu.Default(b.args.data(), b.args.size(), 256));
  d.offset = 256;
  d.view_key = 123;
  std::vector<draws::MeshletDispatch> dispatches(copies, d);
  dispatches.push_back(d);
  dispatches.back().view_key = 124;  // a different view never contributes
  const uint32_t bytes = 256 + draws::kMeshletHeader + limit * 36;
  auto* out = own(gpu.Uav(bytes + 256, 0xba));
  const draws::Stage stage{out->GetGPUVirtualAddress(), 256, 0, 299};
  ID3D12Device5* dev = nullptr;
  if (FAILED(gpu.device->QueryInterface(IID_PPV_ARGS(&dev)))) std::exit(2);
  D3D12_RAYTRACING_GEOMETRY_DESC geometry{};
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
  build.Inputs = accel::BlasInput({stage.buffer + stage.offset + draws::kMeshletHeader, limit}, &geometry,
                                  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
  dev->GetRaytracingAccelerationStructurePrebuildInfo(&build.Inputs, &info);
  dev->Release();
  build.DestAccelerationStructureData = own(gpu.Accel(info.ResultDataMaxSizeInBytes))->GetGPUVirtualAddress();
  build.ScratchAccelerationStructureData = own(gpu.Uav(info.ScratchDataSizeInBytes))->GetGPUVirtualAddress();
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    draws::RecordMeshlets(list, dispatches.data(), static_cast<uint32_t>(dispatches.size()), stage,
                          geometry.Triangles.VertexBuffer.StartAddress, limit);
    compute::Transition(list, out, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    ID3D12GraphicsCommandList4* rt = nullptr;
    if (FAILED(list->QueryInterface(IID_PPV_ARGS(&rt)))) std::exit(2);
    rt->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
    rt->Release();
  });
  const Bytes data = gpu.Read(out, bytes + 256);
  for (uint32_t i = 0; i < 256; ++i) check(data[i] == 0xba && data[bytes + i] == 0xba, "stage bounds");
  uint32_t header[4]{};
  memcpy(header, data.data() + stage.offset, 16);
  check(header[0] == 299 && header[1] == 1, "stage stamp and count");
  const auto* positions = data.data() + stage.offset + draws::kMeshletHeader;
  if (!reference.empty()) {
    check(header[2] && header[2] <= limit, "all of the captured meshlets fit");
    if (header[2] <= limit) {
      std::ofstream file(reference / "triangles.bin", std::ios::binary);
      file.write(reinterpret_cast<const char*>(positions), header[2] * 36);
      check(file.good(), "wrote replay");
      std::printf("LocalVF reference: %u triangles\n", header[2]);
    }
  } else {
    uint32_t active = 0;
    for (uint32_t t = 0; t < limit; ++t) {
      std::array<float, 9> p;
      memcpy(p.data(), positions + t * 36, 36);
      if (std::isnan(p[0])) continue;
      ++active;
      check(p == std::array<float, 9>{2, 4, 4, 0, 3, 4, 2, 3, 10}, "only the valid triangle in translated world");
    }
    check(active <= copies, "no invalid or duplicate triangles");
    if (limit == 32) check(active == 0 && header[2] == 0, "culled dispatch writes nothing");
    if (limit == 128) check(active == copies, "all valid triangles present");
    if (limit == 2 && copies > 1) check(header[2] > limit, "overflow exercised");
  }
  if (limit == 128) Burst(gpu, check, manager, d, resources[0], resources[4]);
  for (auto* r : resources) r->Release();
  arena.heap->Release();
}
}  // namespace

int main(int argc, char** argv) {
  bool gbv = false;
  std::filesystem::path ref;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    else if (std::string(argv[i]) == "--reference" && i + 1 < argc) ref = argv[++i];
    else return 2;
  }
  test::Gpu gpu;
  test::Checks check;
  StreamingCuts(check);
  std::string error;
  capture::Manager manager;
  capture::Settings settings;
  settings.copies_mb = settings.work_mb = settings.soup_mb = settings.scratch_mb = 32;
  settings.blas_mb = 256;
  settings.albedo_tiles = settings.mask_slots = 128;
  settings.spike_checks = false;
  settings.pause_when_off = true;
  if (!gpu.Init(gbv) || !manager.Initialize(gpu.device, settings, &error)) {
    std::printf("meshlet setup failed %s\n", error.c_str());
    return 2;
  }
  Buffers b = Example();
  Run(gpu, check, manager, b, 128, 2);
  Run(gpu, check, manager, b, 2, 3);
  b.args = Pack<uint32_t>({0, 1, 1});
  Run(gpu, check, manager, b, 32, 1);
  if (!ref.empty()) {
    Buffers r;
    for (uint32_t t = 0; t < 7; ++t) r.srv[t] = test::ReadCaptureBuffer(ref / ("t" + std::to_string(t) + ".bin"));
    r.globals = test::ReadCaptureBuffer(ref / "globals.bin");
    r.view = test::ReadCaptureBuffer(ref / "view.bin");
    r.args = test::ReadCaptureBuffer(ref / "groups.bin");
    Run(gpu, check, manager, r, 32768, 1, ref);
  }
  manager.Shutdown();
  check(gpu.DebugErrors() == 0, "debug layer errors");
  std::printf("LocalVF meshlets: %d failures\n", check.wrong);
  return check.wrong == 0 ? 0 : 1;
}
