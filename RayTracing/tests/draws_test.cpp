// Offline test of the character and prop passes (src/draws.cpp, src/draw_geometry.hlsl) on the 177 draws of Kalm's
// base pass (tools/export_draws_reference.py: each draw's inputs and RenderDoc's clip positions; the CPU reference
// tools/check_draws_reference.py rebuilds them all within 1.9e-7). The inputs go into buffers as the game had them:
// the static vertex, index and skin data in default-heap buffers (COMMON between submissions) at their offsets modulo
// 256, the bones, Primitive and View constants and the instance IDs in upload buffers, BoneMatrices and the GPU scene
// through descriptors.
//   1. Every section's geometry pass into one soup, a BLAS per section (characters allow updates), every instance,
//      the TLAS.
//   2. Every section's triangles through its instance's transform and View_TranslatedWorldToClip equal RenderDoc's
//      clip positions within 1e-5 relative; no triangle inactive, no bone row out of range.
//   3. Rays from the camera through up to 16 triangles of each section (centroids from the CPU reference) all hit,
//      at the centroid's distance or nearer.
//   4. Every bone moved by (0, 0, 25) cm, the characters skinned again into the same soup and their BLASes refit in
//      place: their triangles equal a CPU skinning with the moved bones, and rays through the moved centroids hit.
//   5. The fingerprints are the same after the refit (they hash the unskinned data).
// With --timing (no debug layer, as in the game) it also times, by GPU timestamps over 20 runs, what stage 2 does every
// frame: the characters skinned again and refit, all of them and those that cast only; against building every section
// from scratch (the check's way until now).
// draws_test <draws reference folder> [--gbv | --timing]
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "accel.hpp"
#include "ray_passes.hpp"
#include "compute.hpp"
#include "draws.hpp"
#include "fake_draws.hpp"
#include "gpu.hpp"

namespace {

using Vec3 = std::array<double, 3>;

template <class T>
T At(const std::vector<uint8_t>& b, size_t at) {
  T v{};
  if (at + sizeof(T) <= b.size()) memcpy(&v, b.data() + at, sizeof(T));
  return v;
}

using Draw = ff7rt::test::FakeDraw;

// What this test builds per draw.
struct Built {
  uint32_t soup_first = 0, instance_first = 0;
  uint64_t blas_offset = 0, scratch_offset = 0;
  std::vector<ff7rt::accel::SoupGeometry> geometries;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
  D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
};

// The section's vertex for index k in mesh space (CPU reference), skinned with `bones` for a character.
Vec3 Local(const Draw& d, uint32_t k, const std::vector<float>& bones) {
  const uint32_t index = d.index_stride == 2 ? At<uint16_t>(d.idx, 2 * size_t{k}) : At<uint32_t>(d.idx, 4 * size_t{k});
  const size_t v = static_cast<size_t>(static_cast<int64_t>(index) + d.base_vertex);
  const Vec3 p = {At<float>(d.pos, 12 * v), At<float>(d.pos, 12 * v + 4), At<float>(d.pos, 12 * v + 8)};
  if (!d.skinned()) return p;
  Vec3 sum = {0, 0, 0};
  for (int set = 0; set < 2; ++set) {
    const uint32_t ia = set == 0 ? d.index_at : d.extra_index_at, wa = set == 0 ? d.weight_at : d.extra_weight_at;
    if (ia == 255) continue;
    for (uint32_t k4 = 0; k4 < 4; ++k4) {
      const double w = At<uint8_t>(d.skin, v * d.skin_stride + wa + k4) / 255.0;
      const size_t row = 4u * size_t{At<uint8_t>(d.skin, v * d.skin_stride + ia + k4)};
      if (w == 0 || (row + 3) * 4 + 3 >= bones.size()) continue;
      for (int c = 0; c < 3; ++c)
        sum[c] += w * (p[0] * bones[row * 4 + c] + p[1] * bones[(row + 1) * 4 + c] + p[2] * bones[(row + 2) * 4 + c] +
                       bones[(row + 3) * 4 + c]);
    }
  }
  return sum;
}

// The section's LocalToWorld rows (instance 0): the Primitive constants, or the GPU scene's rows of its primitive.
std::array<double, 16> LocalToWorld(const Draw& d, const std::vector<float>& scene) {
  std::array<double, 16> m = {};
  if (d.skinned()) {
    for (int i = 0; i < 16; ++i) m[i] = At<float>(d.prim, 4 * size_t(i));
  } else {
    const size_t id = At<uint32_t>(d.ids, 0);
    for (int i = 0; i < 16; ++i) m[i] = 28 * 4 * id + i < scene.size() ? scene[28 * 4 * id + i] : 0;
  }
  return m;
}

Vec3 Translate(const Vec3& p, const std::array<double, 16>& m, const Vec3& pre_view) {
  Vec3 t;
  for (int c = 0; c < 3; ++c) t[c] = p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + m[12 + c] + pre_view[c];
  return t;
}

std::array<double, 4> Clip(const Vec3& t, const std::vector<float>& view) {
  std::array<double, 4> c;
  for (int j = 0; j < 4; ++j) c[j] = t[0] * view[j] + t[1] * view[4 + j] + t[2] * view[8 + j] + view[12 + j];
  return c;
}

double RelativeDifference(const std::array<double, 4>& a, const std::array<double, 4>& b) {
  double d = 0, s = 1e-6;
  for (int j = 0; j < 4; ++j) {
    d = std::max(d, std::abs(a[j] - b[j]));
    s = std::max(s, std::abs(b[j]));
  }
  return d / s;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: draws_test <draws reference folder> [--gbv]\n");
    return 2;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  const std::filesystem::path root = argv[1];
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  const bool timing = argc > 2 && std::string(argv[2]) == "--timing";
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv, !timing)) return 2;
  ID3D12Device5* device5 = nullptr;
  std::string error;
  if (FAILED(gpu.device->QueryInterface(IID_PPV_ARGS(&device5))) || !ff7rt::draws::Initialize(gpu.device, &error) ||
      !ff7rt::test::InitializeRayPasses(gpu.device, &error)) {
    std::printf("initialize: %s\n", error.c_str());
    gpu.DebugErrors();  // the debug layer's reason, when it has one
    return 2;
  }
  ff7rt::test::Checks check(30);

  // The draws, placed as the game had them.
  ff7rt::test::FakeDraws fake;
  if (!fake.Load(gpu, root, &error)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  std::vector<Draw>& draws = fake.draws;
  const std::vector<float>& view = fake.view;
  const std::vector<float>& scene = fake.scene;
  const Vec3 pre_view = {view[312], view[313], view[314]};  // byte 1248
  const Vec3 camera = {view[304], view[305], view[306]};    // TranslatedWorldCameraOrigin, byte 1216
  std::vector<Built> built(draws.size());
  uint32_t total_triangles = 0, total_instances = 0;
  for (size_t i = 0; i < draws.size(); ++i) {
    built[i].soup_first = total_triangles;
    built[i].instance_first = total_instances;
    total_triangles += draws[i].triangles();
    total_instances += draws[i].skinned() ? 1 : draws[i].instance_count;
  }
  const uint32_t skinned = fake.skinned;
  std::printf("%zu draws (%u skinned), %u triangles, %u instances\n", draws.size(), skinned, total_triangles,
              total_instances);
  ID3D12DescriptorHeap* heap = fake.heap;
  ID3D12Resource* view_buf = fake.view_buf;
  const D3D12_GPU_DESCRIPTOR_HANDLE scene_srv = fake.scene_srv;
  ID3D12Resource* soup = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{total_triangles} * 36,
                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  ID3D12Resource* instances = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{total_instances} * 64,
                                         D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  constexpr uint32_t kCounterWords = ff7rt::draws::kCounterBytes / 4;
  // A section's counters each, then the instances' guard list (build 3 (7)).
  const uint32_t counter_words = static_cast<uint32_t>(draws.size() * kCounterWords + ff7rt::draws::kGuardBytes / 4);
  ID3D12Resource* counters = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{counter_words} * 4,
                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  // Each draw's staging slot (build 3 (5b)): what its descriptors hold, copied there as its list's close copies it, and
  // read from there by the passes.
  std::vector<ff7rt::draws::Stage> stages(draws.size());
  uint32_t stage_bytes = 0;
  for (size_t i = 0; i < draws.size(); ++i) {
    const Draw& d = draws[i];
    stages[i].offset = stage_bytes;
    stages[i].stamp = 1;
    stages[i].rows =
        d.skinned() ? std::min(static_cast<uint32_t>(d.bones.size() / 4), ff7rt::draws::kMaxBoneRows) : 0;
    stage_bytes += ((d.skinned() ? ff7rt::draws::CharacterSlotBytes(stages[i].rows)
                                 : ff7rt::draws::PropSlotBytes(d.instance_count)) +
                    15) &
                   ~15u;
  }
  ID3D12Resource* staging =
      gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, stage_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  for (ff7rt::draws::Stage& s : stages) s.buffer = staging->GetGPUVirtualAddress();

  // BLASes: one per section in one buffer, scratch for a build or an update each.
  uint64_t blas_bytes = 0, scratch_bytes = 0;
  uint64_t build_scratch_skinned = 0, update_scratch_skinned = 0, blas_skinned = 0;
  const auto align = [](uint64_t v) { return (v + 255) & ~uint64_t{255}; };
  for (size_t i = 0; i < draws.size(); ++i) {
    const Draw& d = draws[i];
    Built& b = built[i];
    b.geometries = {{soup->GetGPUVirtualAddress() + uint64_t{b.soup_first} * 36, d.triangles()}};
    b.inputs = ff7rt::accel::BlasInputs(
        b.geometries, &b.descs,
        d.skinned() ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                          D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD
                    : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE);
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
    device5->GetRaytracingAccelerationStructurePrebuildInfo(&b.inputs, &info);
    b.blas_offset = blas_bytes;
    b.scratch_offset = scratch_bytes;
    blas_bytes += align(info.ResultDataMaxSizeInBytes);
    scratch_bytes += align(std::max(info.ScratchDataSizeInBytes, info.UpdateScratchDataSizeInBytes));
    if (d.skinned()) {
      build_scratch_skinned += align(info.ScratchDataSizeInBytes);
      update_scratch_skinned += align(info.UpdateScratchDataSizeInBytes);
      blas_skinned += align(info.ResultDataMaxSizeInBytes);
    }
  }
  std::printf("characters' BLASes %.1f MB; scratch to build them all %.1f MB, to refit them all %.2f MB\n",
              blas_skinned / 1048576.0, build_scratch_skinned / 1048576.0, update_scratch_skinned / 1048576.0);
  for (Built& b : built) b.inputs.pGeometryDescs = b.descs.data();
  ID3D12Resource* blas = gpu.Accel(blas_bytes);
  ID3D12Resource* scratch = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, scratch_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlas_inputs =
      ff7rt::accel::TlasInputs(instances->GetGPUVirtualAddress(), total_instances);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlas_info = {};
  device5->GetRaytracingAccelerationStructurePrebuildInfo(&tlas_inputs, &tlas_info);
  ID3D12Resource* tlas = gpu.Accel(tlas_info.ResultDataMaxSizeInBytes);
  ID3D12Resource* tlas_scratch = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, tlas_info.ScratchDataSizeInBytes,
                                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

  // Every draw staged (the heap of its descriptors bound), the slots then readable.
  const auto stage_all = [&](ID3D12GraphicsCommandList* list) {
    ID3D12DescriptorHeap* heaps[] = {heap};
    list->SetDescriptorHeaps(1, heaps);
    for (size_t i = 0; i < draws.size(); ++i) {
      const Draw& d = draws[i];
      if (d.skinned()) {
        ff7rt::draws::RecordStageBones(list, fake.Geometry(d).bones, d.prim_buf->GetGPUVirtualAddress(),
                                       view_buf->GetGPUVirtualAddress(), stages[i]);
      } else {
        ff7rt::draws::SceneDraw in;
        in.view = view_buf->GetGPUVirtualAddress();
        in.ids = d.ids_buf->GetGPUVirtualAddress();
        in.id_stride = d.id_stride;
        in.id_bytes = static_cast<uint32_t>(d.ids.size());
        in.count = d.instance_count;
        in.scene = scene_srv;
        ff7rt::draws::RecordStageScene(list, in, stages[i]);
      }
    }
    ff7rt::compute::Transition(list, staging, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  };
  // The draws staged, then the geometry pass of the draws in `which` (all, or the characters), then their BLASes built
  // or refit, then (when `place`) every instance, then the TLAS and the rays.
  const auto geometry = [&](ID3D12GraphicsCommandList* list, bool characters_only) {
    stage_all(list);
    ff7rt::draws::RecordClearCounters(list, counters->GetGPUVirtualAddress(), 0, counter_words);
    ff7rt::compute::UavBarrier(list);
    for (size_t i = 0; i < draws.size(); ++i) {
      const Draw& d = draws[i];
      if (characters_only && !d.skinned()) continue;
      const ff7rt::draws::Geometry g = fake.Geometry(d);
      ff7rt::draws::Outputs out;
      out.soup = soup->GetGPUVirtualAddress();
      out.soup_first = built[i].soup_first;
      out.soup_triangles = total_triangles;
      out.counters = counters->GetGPUVirtualAddress();
      out.counters_offset = static_cast<uint32_t>(i * ff7rt::draws::kCounterBytes);
      ff7rt::draws::RecordGeometry(list, g, out, stages[i], false);
    }
    ff7rt::compute::Transition(list, soup, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  };
  const auto build = [&](ID3D12GraphicsCommandList* list, bool update) {
    ID3D12GraphicsCommandList4* list4 = nullptr;
    list->QueryInterface(IID_PPV_ARGS(&list4));
    for (size_t i = 0; i < draws.size(); ++i) {
      if (update && !draws[i].skinned()) continue;
      const Built& b = built[i];
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
      desc.DestAccelerationStructureData = blas->GetGPUVirtualAddress() + b.blas_offset;
      desc.Inputs = b.inputs;
      if (update) {
        desc.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        desc.SourceAccelerationStructureData = desc.DestAccelerationStructureData;
      }
      desc.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress() + b.scratch_offset;
      list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    }
    list4->Release();
    ff7rt::compute::UavBarrier(list);  // the BLASes, before the TLAS reads them
  };
  // Every draw's instances in one pass (build 3 (5c)), from its staged placement.
  std::vector<ff7rt::draws::InstanceItem> items(draws.size());
  for (size_t i = 0; i < draws.size(); ++i) {
    const Draw& d = draws[i];
    ff7rt::draws::InstanceItem& e = items[i];
    e.first = built[i].instance_first;
    e.count = d.skinned() ? 1 : d.instance_count;
    const uint64_t address = blas->GetGPUVirtualAddress() + built[i].blas_offset;
    e.blas_low = static_cast<uint32_t>(address);
    e.blas_high = static_cast<uint32_t>(address >> 32);
    e.id_mask = (d.eid & 0xFFFFFFu) | ff7rt::draws::kAllInstances << 24;
    e.stage_offset = stages[i].offset;
    e.stage_stamp = stages[i].stamp;
    e.flags = d.skinned() ? ff7rt::draws::kItemCharacter : 0;
  }
  ID3D12Resource* items_buf = gpu.Upload(items);
  const auto place = [&](ID3D12GraphicsCommandList* list) {
    ff7rt::draws::RecordInstances(list, items_buf->GetGPUVirtualAddress(), static_cast<uint32_t>(items.size()),
                                  instances->GetGPUVirtualAddress(), 0, total_instances,
                                  staging->GetGPUVirtualAddress(), 0, 0, counters->GetGPUVirtualAddress(),
                                  static_cast<uint32_t>(draws.size() * ff7rt::draws::kCounterBytes));
    ff7rt::compute::Transition(list, instances, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  };
  const auto trace = [&](ID3D12GraphicsCommandList* list, ID3D12Resource* rays, uint32_t ray_count, ID3D12Resource* hits) {
    ID3D12GraphicsCommandList4* list4 = nullptr;
    list->QueryInterface(IID_PPV_ARGS(&list4));
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    desc.DestAccelerationStructureData = tlas->GetGPUVirtualAddress();
    desc.Inputs = tlas_inputs;
    desc.ScratchAccelerationStructureData = tlas_scratch->GetGPUVirtualAddress();
    list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    list4->Release();
    ff7rt::compute::UavBarrier(list);
    ff7rt::test::RecordRayTest(list, tlas->GetGPUVirtualAddress(), rays->GetGPUVirtualAddress(), ray_count,
                                hits->GetGPUVirtualAddress());
  };

  // Rays from the camera through up to 16 triangles of each section, at their centroids (CPU reference); `bones`
  // per draw (characters). Returns the rays, and per ray its draw, triangle and the centroid's distance.
  struct RayInfo {
    size_t draw;
    uint32_t triangle;
    double distance;
  };
  const auto make_rays = [&](const std::vector<std::vector<float>>& bones, std::vector<RayInfo>* infos) {
    std::vector<float> rays;
    for (size_t i = 0; i < draws.size(); ++i) {
      const Draw& d = draws[i];
      const std::array<double, 16> m = LocalToWorld(d, scene);
      const uint32_t n = std::min<uint32_t>(16, d.triangles());
      for (uint32_t j = 0; j < n; ++j) {
        const uint32_t t = j * d.triangles() / n;
        Vec3 p[3], c = {0, 0, 0};
        for (uint32_t k = 0; k < 3; ++k) {
          p[k] = Translate(Local(d, 3 * t + k, bones[i]), m, pre_view);
          for (int a = 0; a < 3; ++a) c[a] += p[k][a] / 3;
        }
        const Vec3 e1 = {p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]},
                   e2 = {p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
        const Vec3 normal = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const Vec3 to = {c[0] - camera[0], c[1] - camera[1], c[2] - camera[2]};
        const double distance = std::sqrt(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        const double area2 = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
        if (area2 < 1e-3 || distance < 1) continue;  // degenerate, or at the camera
        const double facing = std::abs(normal[0] * to[0] + normal[1] * to[1] + normal[2] * to[2]) / (area2 * distance);
        if (facing < 1e-2) continue;  // seen edge-on: a ray through it can pass between its edges
        rays.insert(rays.end(), {static_cast<float>(camera[0]), static_cast<float>(camera[1]),
                                 static_cast<float>(camera[2]), 0.0f, static_cast<float>(to[0] / distance),
                                 static_cast<float>(to[1] / distance), static_cast<float>(to[2] / distance),
                                 static_cast<float>(distance * 1.001 + 0.1)});
        infos->push_back({i, t, distance});
      }
    }
    return rays;
  };
  // Checks every ray hit at its centroid's distance or nearer, and that whatever it hit is real: the hit point lies on
  // the triangle the GPU names (instance and primitive), rebuilt on the CPU with `bones`. Prints how many hit their own
  // triangle (the others hit something in front: the far side of a body, clothes over it, another character).
  std::vector<size_t> draw_of_instance(total_instances, 0);
  for (size_t i = 0; i < draws.size(); ++i)
    for (uint32_t k = 0; k < (draws[i].skinned() ? 1 : draws[i].instance_count); ++k)
      draw_of_instance[built[i].instance_first + k] = i;
  const auto check_rays = [&](const std::vector<uint32_t>& hits, const std::vector<float>& rays,
                              const std::vector<RayInfo>& infos, const std::vector<std::vector<float>>& bones,
                              const char* what) {
    int missing = 0, own = 0, farther = 0, unreal = 0;
    double worst_off = 0;
    for (size_t r = 0; r < infos.size(); ++r) {
      float t;
      memcpy(&t, &hits[4 * r], 4);
      const RayInfo& info = infos[r];
      const Draw& d = draws[info.draw];
      if (t < 0) {
        if (++missing <= 3)
          std::printf("  %s: ray through event %u triangle %u (%.0f cm away) hit nothing\n", what, d.eid, info.triangle,
                      info.distance);
        continue;
      }
      if (t > info.distance * (1 + 1e-4) + 0.05) ++farther;
      own += hits[4 * r + 1] == built[info.draw].instance_first && hits[4 * r + 2] == info.triangle;
      // The named triangle, and the hit point's distance from it (closest point on a triangle, Ericson 5.1.5).
      const uint32_t instance = hits[4 * r + 1], primitive = hits[4 * r + 2];
      if (instance >= total_instances) {
        ++unreal;
        continue;
      }
      const size_t hd = draw_of_instance[instance];
      const Draw& h = draws[hd];
      if (primitive >= h.triangles()) {
        ++unreal;
        continue;
      }
      const std::array<double, 16> m = LocalToWorld(h, scene);
      Vec3 a = Translate(Local(h, 3 * primitive, bones[hd]), m, pre_view),
           b = Translate(Local(h, 3 * primitive + 1, bones[hd]), m, pre_view),
           c = Translate(Local(h, 3 * primitive + 2, bones[hd]), m, pre_view);
      Vec3 p;
      for (int k = 0; k < 3; ++k) p[k] = rays[8 * r + k] + double{t} * rays[8 * r + 4 + k];
      const auto sub = [](const Vec3& x, const Vec3& y) { return Vec3{x[0] - y[0], x[1] - y[1], x[2] - y[2]}; };
      const auto dot = [](const Vec3& x, const Vec3& y) { return x[0] * y[0] + x[1] * y[1] + x[2] * y[2]; };
      const Vec3 ab = sub(b, a), ac = sub(c, a), ap = sub(p, a);
      const double d1 = dot(ab, ap), d2 = dot(ac, ap);
      Vec3 q;
      const Vec3 bp = sub(p, b), cp = sub(p, c);
      const double d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
      const double vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
      if (d1 <= 0 && d2 <= 0) {
        q = a;
      } else if (d3 >= 0 && d4 <= d3) {
        q = b;
      } else if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        const double v = d1 / (d1 - d3);
        q = {a[0] + v * ab[0], a[1] + v * ab[1], a[2] + v * ab[2]};
      } else if (d6 >= 0 && d5 <= d6) {
        q = c;
      } else if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        const double w = d2 / (d2 - d6);
        q = {a[0] + w * ac[0], a[1] + w * ac[1], a[2] + w * ac[2]};
      } else if (va <= 0 && (d4 - d3) >= 0 && (d5 - d6) >= 0) {
        const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        q = {b[0] + w * (c[0] - b[0]), b[1] + w * (c[1] - b[1]), b[2] + w * (c[2] - b[2])};
      } else {
        const double denominator = 1.0 / (va + vb + vc), v = vb * denominator, w = vc * denominator;
        q = {a[0] + ab[0] * v + ac[0] * w, a[1] + ab[1] * v + ac[1] * w, a[2] + ab[2] * v + ac[2] * w};
      }
      const Vec3 off = sub(p, q);
      const double distance = std::sqrt(dot(off, off));
      worst_off = std::max(worst_off, distance / std::max<double>(t, 1));
      unreal += distance > 1e-4 * t + 0.02;
    }
    check(missing == 0 && farther == 0 && unreal == 0,
          std::string(what) + ": " + std::to_string(missing) + " rays missed, " + std::to_string(farther) +
              " hit farther than their triangle, " + std::to_string(unreal) + " hit off the triangle named");
    std::printf("%s: %zu rays, %d hit their own triangle and the rest a real triangle in front (hit points within "
                "%.2g of the distance of the triangle named); %d missed\n",
                what, infos.size(), own, worst_off, missing);
  };
  // Every section's soup through its instance's transform against `expected` clip positions per index (RenderDoc's,
  // or the CPU reference's when `bones` are given).
  const auto check_soup = [&](const std::vector<float>& got_soup, const std::vector<float>& got_instances,
                              const std::vector<std::vector<float>>* bones, const char* what) {
    double worst = 0;
    uint32_t worst_eid = 0;
    int bad = 0;
    for (size_t i = 0; i < draws.size(); ++i) {
      const Draw& d = draws[i];
      if (bones != nullptr && !d.skinned()) continue;
      const float* transform = &got_instances[size_t{built[i].instance_first} * 16];
      const std::array<double, 16> m = LocalToWorld(d, scene);
      double error = 0;
      for (uint32_t k = 0; k < d.index_count - d.index_count % 3; ++k) {
        const float* v = &got_soup[(size_t{built[i].soup_first} + k / 3) * 9 + (k % 3) * 3];
        Vec3 t;
        for (int r = 0; r < 3; ++r)
          t[r] = transform[4 * r] * double{v[0]} + transform[4 * r + 1] * double{v[1]} +
                 transform[4 * r + 2] * double{v[2]} + transform[4 * r + 3];
        std::array<double, 4> expected;
        if (bones == nullptr) {
          for (int j = 0; j < 4; ++j) expected[j] = At<float>(d.clip, 16 * size_t{k} + 4 * j);
        } else {
          expected = Clip(Translate(Local(d, k, (*bones)[i]), m, pre_view), view);
        }
        error = std::max(error, RelativeDifference(Clip(t, view), expected));
      }
      if (error > worst) {
        worst = error;
        worst_eid = d.eid;
      }
      bad += error > 1e-5;
    }
    check(bad == 0, std::string(what) + ": " + std::to_string(bad) + " sections differ (worst " +
                        std::to_string(worst) + " at event " + std::to_string(worst_eid) + ")");
    std::printf("%s: worst relative clip difference %.3g (event %u)\n", what, worst, worst_eid);
  };

  // 1-3. Everything built, placed and traced.
  std::vector<std::vector<float>> bones(draws.size());
  for (size_t i = 0; i < draws.size(); ++i) bones[i] = draws[i].bones;
  std::vector<RayInfo> infos;
  const std::vector<float> rays = make_rays(bones, &infos);
  ID3D12Resource* ray_buf = gpu.Upload(rays);
  const uint32_t ray_count = static_cast<uint32_t>(infos.size());
  ID3D12Resource* hits = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{ray_count} * 16 + 16,
                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    geometry(list, false);
    build(list, false);
    place(list);
    trace(list, ray_buf, ray_count, hits);
  });
  const std::vector<float> soup_1 = gpu.ReadArray<float>(soup, size_t{total_triangles} * 9);
  const std::vector<float> instances_1 = gpu.ReadArray<float>(instances, size_t{total_instances} * 16);
  const std::vector<uint32_t> counters_1 = gpu.ReadArray<uint32_t>(counters, counter_words);
  check_soup(soup_1, instances_1, nullptr, "built, against RenderDoc");
  {
    uint32_t inactive = 0, bones_out = 0, rows_wrong = 0, guarded = 0;
    for (size_t i = 0; i < draws.size(); ++i) {
      inactive += counters_1[kCounterWords * i + 2];
      bones_out += counters_1[kCounterWords * i + 3];
      guarded += counters_1[kCounterWords * i + 5];
      // A character's: the rows its bones' view holds, for its section's next staging slot.
      if (draws[i].skinned()) rows_wrong += counters_1[kCounterWords * i + 4] != draws[i].bones.size() / 4;
    }
    check(inactive == 0 && bones_out == 0, "triangles inactive " + std::to_string(inactive) + ", bone rows out of range " +
                                               std::to_string(bones_out));
    // The game's own draws trip no guard (build 3 (7)).
    const uint32_t guarded_instances = counters_1[draws.size() * kCounterWords];
    check(guarded == 0 && guarded_instances == 0, "the game's draws: " + std::to_string(guarded) +
                                                      " triangles and " + std::to_string(guarded_instances) +
                                                      " instances guarded");
    check(rows_wrong == 0, std::to_string(rows_wrong) + " characters' bone rows not counted as their views hold them");
    std::printf("staging: %.1f KB for all %zu draws; bone rows counted as their views hold them for all but %u\n",
                stage_bytes / 1024.0, draws.size(), rows_wrong);
  }
  check_rays(gpu.ReadArray<uint32_t>(hits, size_t{ray_count} * 4), rays, infos, bones, "built");

  // 4-5. The bones moved, the characters skinned again and refit.
  for (size_t i = 0; i < draws.size(); ++i) {
    Draw& d = draws[i];
    if (!d.skinned()) continue;
    for (size_t row = 3; 4 * row + 3 < bones[i].size(); row += 4) bones[i][4 * row + 2] += 25.0f;
    void* mapped = nullptr;
    d.bones_buf->Map(0, nullptr, &mapped);
    memcpy(mapped, bones[i].data(), bones[i].size() * 4);
    d.bones_buf->Unmap(0, nullptr);
  }
  std::vector<RayInfo> moved_infos;
  const std::vector<float> moved_rays = make_rays(bones, &moved_infos);
  ID3D12Resource* moved_ray_buf = gpu.Upload(moved_rays);
  const uint32_t moved_count = static_cast<uint32_t>(moved_infos.size());
  ID3D12Resource* moved_hits = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{moved_count} * 16 + 16,
                                          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    geometry(list, true);
    build(list, true);
    trace(list, moved_ray_buf, moved_count, moved_hits);
  });
  const std::vector<float> soup_2 = gpu.ReadArray<float>(soup, size_t{total_triangles} * 9);
  const std::vector<uint32_t> counters_2 = gpu.ReadArray<uint32_t>(counters, counter_words);
  check_soup(soup_2, instances_1, &bones, "refit, against the CPU with the bones moved");
  check_rays(gpu.ReadArray<uint32_t>(moved_hits, size_t{moved_count} * 4), moved_rays, moved_infos, bones, "refit");
  {
    int changed = 0;
    for (size_t i = 0; i < draws.size(); ++i)
      if (draws[i].skinned())
        changed += counters_1[kCounterWords * i] != counters_2[kCounterWords * i] ||
                   counters_1[kCounterWords * i + 1] != counters_2[kCounterWords * i + 1];
    check(changed == 0, std::to_string(changed) + " characters' fingerprints changed with the pose");
    std::printf("fingerprints: %d of %u characters' changed with the pose\n", changed, skinned);
  }

  // 6 (build 3 (7)). The guards, against session 20's fault: one character's staged bones made garbage (rows of
  // 1e7) and another's staged LocalToWorld scaled by 1e5, between the staging and the passes. The first's triangles
  // are none of its mesh's: left out (NaN in the soup) and counted, its fingerprint as before; the second is placed
  // nowhere (InstanceMask 0), its ring index the guard list's one entry; every other section as in step 4.
  {
    size_t garbage_bones = draws.size(), garbage_placement = draws.size();
    for (size_t i = 0; i < draws.size(); ++i) {
      if (!draws[i].skinned() || stages[i].rows == 0) continue;
      if (garbage_bones == draws.size()) {
        garbage_bones = i;
      } else {
        garbage_placement = i;
        break;
      }
    }
    const std::vector<float> huge(stages[garbage_bones].rows * 4, 1e7f);
    std::vector<float> placement(16);  // its Primitive's LocalToWorld rows, the basis scaled by 1e5
    for (int k = 0; k < 16; ++k) placement[k] = At<float>(draws[garbage_placement].prim, 4 * size_t(k)) * (k < 12 ? 1e5f : 1);
    ID3D12Resource* garbage = gpu.Upload(huge.data(), huge.size() * 4);
    ID3D12Resource* scaled = gpu.Upload(placement);
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      stage_all(list);
      ff7rt::compute::Transition(list, staging, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_COPY_DEST);
      list->CopyBufferRegion(staging, stages[garbage_bones].offset + ff7rt::draws::kSlotBones, garbage, 0,
                             huge.size() * 4);
      list->CopyBufferRegion(staging, stages[garbage_placement].offset + ff7rt::draws::kSlotLocalToWorld, scaled, 0,
                             64);
      ff7rt::compute::Transition(list, staging, D3D12_RESOURCE_STATE_COPY_DEST,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      ff7rt::draws::RecordClearCounters(list, counters->GetGPUVirtualAddress(), 0, counter_words);
      ff7rt::compute::UavBarrier(list);
      for (size_t i = 0; i < draws.size(); ++i) {
        if (!draws[i].skinned()) continue;
        ff7rt::draws::Outputs out;
        out.soup = soup->GetGPUVirtualAddress();
        out.soup_first = built[i].soup_first;
        out.soup_triangles = total_triangles;
        out.counters = counters->GetGPUVirtualAddress();
        out.counters_offset = static_cast<uint32_t>(i * ff7rt::draws::kCounterBytes);
        ff7rt::draws::RecordGeometry(list, fake.Geometry(draws[i]), out, stages[i], false);
      }
      ff7rt::compute::Transition(list, soup, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      ff7rt::compute::Transition(list, instances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      place(list);
    });
    const std::vector<float> soup_3 = gpu.ReadArray<float>(soup, size_t{total_triangles} * 9);
    const std::vector<uint32_t> instances_3 = gpu.ReadArray<uint32_t>(instances, size_t{total_instances} * 16);
    const std::vector<uint32_t> counters_3 = gpu.ReadArray<uint32_t>(counters, counter_words);
    uint32_t guarded = 0, guarded_elsewhere = 0, nan_triangles = 0, masks_off = 0, masks_off_elsewhere = 0;
    for (size_t i = 0; i < draws.size(); ++i) {
      (i == garbage_bones ? guarded : guarded_elsewhere) += counters_3[kCounterWords * i + 5];
      const uint32_t mask = instances_3[16 * size_t{built[i].instance_first} + 12] >> 24;
      if (draws[i].skinned()) (i == garbage_placement ? masks_off : masks_off_elsewhere) += mask == 0;
    }
    for (uint32_t t = 0; t < draws[garbage_bones].triangles(); ++t)
      nan_triangles += std::isnan(soup_3[9 * size_t{built[garbage_bones].soup_first + t}]);
    const uint32_t* guard = counters_3.data() + draws.size() * kCounterWords;
    check(guarded != 0 && guarded == nan_triangles && guarded_elsewhere == 0,
          "garbage bones: " + std::to_string(guarded) + " triangles guarded (" + std::to_string(nan_triangles) +
              " left out) of " + std::to_string(draws[garbage_bones].triangles()) + ", " +
              std::to_string(guarded_elsewhere) + " in other sections");
    check(guard[0] == 1 && guard[1] == built[garbage_placement].instance_first && masks_off == 1 &&
              masks_off_elsewhere == 0,
          "garbage placement: guard list " + std::to_string(guard[0]) + " (first " + std::to_string(guard[1]) +
              ", the instance's " + std::to_string(built[garbage_placement].instance_first) + "), its mask off " +
              std::to_string(masks_off) + ", other characters' off " + std::to_string(masks_off_elsewhere));
    std::printf("guards: garbage bones left %u of %u triangles out (no other section's), a placement scaled by 1e5 "
                "placed nowhere (guard list %u, at instance %u)\n",
                guarded, draws[garbage_bones].triangles(), guard[0], guard[1]);
    garbage->Release();
    scaled->Release();
  }

  if (timing) {
    // What stage 2 pays every frame: skin and refit (all characters; the casters only), against building everything.
    ID3D12QueryHeap* queries = nullptr;
    D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 8, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 64, D3D12_RESOURCE_FLAG_NONE);
    UINT64 frequency = 1;
    gpu.queue()->GetTimestampFrequency(&frequency);
    // The geometry passes and the BLAS builds or refits (the result), then every draw's instance pass, as a list of the
    // add-on records them; geometry_ms and instances_ms: those parts.
    double geometry_ms = 0, instances_ms = 0;
    const auto timed = [&](const std::function<bool(const Draw&)>& which, bool update) {
      double total = 0;
      geometry_ms = instances_ms = 0;
      constexpr int kRuns = 20;
      for (int run = 0; run < kRuns; ++run) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ID3D12DescriptorHeap* heaps[] = {heap};
          list->SetDescriptorHeaps(1, heaps);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          for (size_t i = 0; i < draws.size(); ++i) {
            if (!which(draws[i])) continue;
            ff7rt::draws::Outputs out;
            out.soup = soup->GetGPUVirtualAddress();
            out.soup_first = built[i].soup_first;
            out.soup_triangles = total_triangles;
            out.counters = counters->GetGPUVirtualAddress();
            out.counters_offset = static_cast<uint32_t>(i * ff7rt::draws::kCounterBytes);
            ff7rt::draws::RecordGeometry(list, fake.Geometry(draws[i]), out, stages[i], !update);
          }
          ff7rt::compute::Transition(list, soup, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
          ID3D12GraphicsCommandList4* list4 = nullptr;
          list->QueryInterface(IID_PPV_ARGS(&list4));
          for (size_t i = 0; i < draws.size(); ++i) {
            if (!which(draws[i])) continue;
            const Built& b = built[i];
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
            desc.DestAccelerationStructureData = blas->GetGPUVirtualAddress() + b.blas_offset;
            desc.Inputs = b.inputs;
            if (update && draws[i].skinned()) {
              desc.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
              desc.SourceAccelerationStructureData = desc.DestAccelerationStructureData;
            }
            desc.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress() + b.scratch_offset;
            list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
          }
          list4->Release();
          ff7rt::compute::UavBarrier(list);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
          ff7rt::compute::Transition(list, instances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          place(list);  // back to NON_PIXEL_SHADER_RESOURCE at its end
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 3);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, stamps, 0);
        });
        uint64_t* t = nullptr;
        stamps->Map(0, nullptr, reinterpret_cast<void**>(&t));
        if (run > 0) {  // the first run warms up
          total += double(t[1] - t[0]) / double(frequency) * 1000.0;
          geometry_ms += double(t[2] - t[0]) / double(frequency) * 1000.0;
          instances_ms += double(t[3] - t[1]) / double(frequency) * 1000.0;
        }
        stamps->Unmap(0, nullptr);
      }
      geometry_ms /= kRuns - 1;
      instances_ms /= kRuns - 1;
      return total / (kRuns - 1);
    };
    uint64_t all_tris = 0, caster_tris = 0;
    uint32_t casters = 0;
    for (const Draw& d : draws)
      if (d.skinned()) {
        all_tris += d.triangles();
        if (d.casts) caster_tris += d.triangles(), ++casters;
      }
    const double refit_all = timed([](const Draw& d) { return d.skinned(); }, true);
    const double refit_all_geometry = geometry_ms, every_instance = instances_ms;
    // The characters' geometry passes as the batch records them (build 3 (5c): what they share set once), against the
    // same passes recorded one by one (the first part of `timed`).
    double batch_ms = 0;
    for (int run = 0; run < 20; ++run) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::draws::Outputs out;
        out.soup = soup->GetGPUVirtualAddress();
        out.soup_uv = soup->GetGPUVirtualAddress();  // no UVs written: the draws' soup_uv is 0 below
        out.soup_triangles = total_triangles;
        out.counters = counters->GetGPUVirtualAddress();
        ff7rt::draws::BeginGeometryBatch(list, out, staging->GetGPUVirtualAddress());
        ff7rt::draws::SetGeometryKind(list, true);
        out.soup_uv = 0;
        for (size_t i = 0; i < draws.size(); ++i) {
          if (!draws[i].skinned()) continue;
          out.soup_first = built[i].soup_first;
          out.counters_offset = static_cast<uint32_t>(i * ff7rt::draws::kCounterBytes);
          ff7rt::draws::RecordBatchGeometry(list, fake.Geometry(draws[i]), out, stages[i], false);
        }
        ff7rt::compute::Transition(list, soup, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
      });
      uint64_t* t = nullptr;
      stamps->Map(0, nullptr, reinterpret_cast<void**>(&t));
      if (run > 0) batch_ms += double(t[1] - t[0]) / double(frequency) * 1000.0;
      stamps->Unmap(0, nullptr);
    }
    batch_ms /= 19;
    const double refit_casters = timed([](const Draw& d) { return d.skinned() && d.casts; }, true);
    const double build_all = timed([](const Draw&) { return true; }, false);
    // What the lists' closes pay for the batch (build 3 (5b)): every draw's bones or GPU scene rows staged.
    double stage_ms = 0;
    constexpr int kStageRuns = 20;
    for (int run = 0; run < kStageRuns; ++run) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        stage_all(list);
        list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
      });
      uint64_t* t = nullptr;
      stamps->Map(0, nullptr, reinterpret_cast<void**>(&t));
      if (run > 0) stage_ms += double(t[1] - t[0]) / double(frequency) * 1000.0;
      stamps->Unmap(0, nullptr);
    }
    stage_ms /= kStageRuns - 1;
    std::printf("timing (GPU, per frame): characters skinned and refit %.3f ms (%u sections, %llu triangles: the "
                "geometry passes %.3f, the refits %.3f); casters only %.3f ms (%u sections, %llu triangles); every "
                "section built from scratch %.3f ms; the instance pass of all %zu draws %.3f ms; their staging at "
                "the closes %.3f ms; the characters' geometry passes as the batch records them %.3f ms\n",
                refit_all, skinned, static_cast<unsigned long long>(all_tris), refit_all_geometry,
                refit_all - refit_all_geometry, refit_casters, casters, static_cast<unsigned long long>(caster_tris),
                build_all, draws.size(), every_instance, stage_ms, batch_ms);
    stamps->Release();
    queries->Release();
  }

  const UINT64 errors = gpu.DebugErrors();
  const bool pass = check.wrong == 0 && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");
  for (ID3D12Resource* r : {soup, instances, counters, staging, items_buf, blas, scratch, tlas, tlas_scratch, ray_buf,
                            hits, moved_ray_buf, moved_hits})
    ff7rt::compute::Release(r);
  device5->Release();
  ff7rt::draws::Shutdown();
  ff7rt::test::ShutdownRayPasses();
  return pass ? 0 : 1;
}
