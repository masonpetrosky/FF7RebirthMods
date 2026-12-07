// Offline test of the acceleration structures over the environment capture: one Kalm base-pass dispatch (11450) built
// the way the add-on will build the environment, rays traced with inline ray queries, and the hits compared with two
// CPU ray tracers (tools/export_rt_reference.py writes the data):
//   A. our own soup triangles, placed with the game's formula (the quaternion rotation in double precision, the offset
//      summed in float in the game's order): checks the BLAS inputs, the instance pass and the TLAS;
//   B. the game's own triangles (RenderDoc's mesh shader output taken back to translated world): checks the whole
//      chain against what the game drew.
// rt_test <folder> [--gbv]: each group is decoded (one mesh per control point the dispatch draws it with), one BLAS is
// built per mesh and one instance per control point; then aimed rays (through drawn triangles' centroids) and a grid
// of camera rays are traced. Passes when at most 0.1% of the rays disagree on hit or miss with either reference, at
// most 0.1% of the common hits differ in distance by more than 1e-4 relative (and 0.01 cm), every instance
// description is the expected one, and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "accel.hpp"
#include "ray_passes.hpp"
#include "capture.hpp"
#include "compute.hpp"
#include "gpu.hpp"

namespace {

using ff7rt::test::Gpu;
using ff7rt::test::ReadArray;

struct Vec {
  double x, y, z;
};
Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(double s, Vec a) { return {s * a.x, s * a.y, s * a.z}; }
Vec Cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double Dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

struct Tri {
  Vec v0, e1, e2;
  uint32_t instance, primitive;
};

struct Hit {
  double t = -1;
  uint32_t instance = ~0u, primitive = ~0u;
};

// Nearest hit, Moller-Trumbore in double, no culling, t > 0.
Hit Nearest(const std::vector<Tri>& tris, Vec o, Vec d) {
  Hit best;
  for (const Tri& tri : tris) {
    const Vec p = Cross(d, tri.e2);
    const double det = Dot(tri.e1, p);
    if (det == 0) continue;
    const double inv = 1 / det;
    const Vec s = o - tri.v0;
    const double u = Dot(s, p) * inv;
    if (u < 0 || u > 1) continue;
    const Vec q = Cross(s, tri.e1);
    const double v = Dot(d, q) * inv;
    if (v < 0 || u + v > 1) continue;
    const double t = Dot(tri.e2, q) * inv;
    if (t > 0 && (best.t < 0 || t < best.t)) best = {t, tri.instance, tri.primitive};
  }
  return best;
}

std::vector<Hit> TraceAll(const std::vector<Tri>& tris, const std::vector<float>& rays) {
  const size_t n = rays.size() / 8;
  std::vector<Hit> hits(n);
  std::atomic<size_t> next{0};
  std::vector<std::thread> pool;
  for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
    pool.emplace_back([&] {
      for (size_t r; (r = next.fetch_add(32)) < n;)
        for (size_t k = r; k < std::min(n, r + 32); ++k)
          hits[k] = Nearest(tris, {rays[k * 8], rays[k * 8 + 1], rays[k * 8 + 2]},
                            {rays[k * 8 + 4], rays[k * 8 + 5], rays[k * 8 + 6]});
    });
  for (std::thread& t : pool) t.join();
  return hits;
}

Tri MakeTri(Vec a, Vec b, Vec c, uint32_t instance, uint32_t primitive) { return {a, b - a, c - a, instance, primitive}; }

// The game's mesh shader: rotate(q, p) = p + w t + q x t with t = 2 q x p.
Vec Rotate(const float q[4], Vec p) {
  const Vec qv = {q[0], q[1], q[2]};
  const Vec t = 2.0 * Cross(qv, p);
  return p + static_cast<double>(q[3]) * t + Cross(qv, t);
}

struct Compare {
  size_t rays = 0, hit_disagree = 0, both_hit = 0, t_off = 0, id_off = 0;
  double worst = 0;
};

Compare CompareHits(const std::vector<uint32_t>& gpu, const std::vector<Hit>& ref, size_t first, size_t count,
                    bool ids) {
  Compare c;
  for (size_t k = first; k < first + count; ++k) {
    float t;
    memcpy(&t, &gpu[k * 4], 4);
    const bool gpu_hit = t >= 0, ref_hit = ref[k].t >= 0;
    ++c.rays;
    if (gpu_hit != ref_hit) {
      ++c.hit_disagree;
      continue;
    }
    if (!gpu_hit) continue;
    ++c.both_hit;
    const double diff = std::abs(t - ref[k].t);
    c.worst = std::max(c.worst, diff / ref[k].t);
    if (diff > 1e-4 * ref[k].t && diff > 0.01) ++c.t_off;
    if (ids && (gpu[k * 4 + 1] != ref[k].instance || gpu[k * 4 + 2] != ref[k].primitive)) ++c.id_off;
  }
  return c;
}

bool Report(const char* label, const Compare& c, bool ids) {
  const bool pass = c.hit_disagree * 1000 <= c.rays && c.t_off * 1000 <= c.both_hit;
  std::printf("  %-22s %6zu rays: %6zu hit by both, %4zu disagree on hit or miss, %4zu off in distance (worst %.2g "
              "relative)",
              label, c.rays, c.both_hit, c.hit_disagree, c.t_off, c.worst);
  if (ids) std::printf(", %4zu other triangle", c.id_off);
  std::printf(": %s\n", pass ? "ok" : "WRONG");
  return pass;
}

struct Group {
  uint32_t element = 0;
  std::vector<uint32_t> meshlets, uvi, prim, positions, entries, runs;
  std::vector<uint8_t> instances;  // 32-byte control point records, one per mesh
  float origin[3] = {};
  // Made by the decode:
  std::vector<uint32_t> mesh_triangles, mesh_base;
  std::vector<float> soup;
  ID3D12Resource* soup_buffer = nullptr;
};

void Release(ID3D12Resource* r) {
  if (r != nullptr) r->Release();
}

// Decodes a group's meshes into its soup (on the GPU, read back for the CPU reference). False on a counter mismatch.
bool Decode(Gpu& gpu, Group& g) {
  std::vector<ID3D12Resource*> keep = {gpu.Upload(g.meshlets),  gpu.Upload(g.uvi),     gpu.Upload(g.prim),
                                       gpu.Upload(g.positions), gpu.Upload(g.entries), gpu.Upload(g.runs)};
  ff7rt::capture::DecodeInputs in;
  in.meshlets = keep[0]->GetGPUVirtualAddress();
  in.unique_vertex_indices = keep[1]->GetGPUVirtualAddress();
  in.primitive_indices = keep[2]->GetGPUVirtualAddress();
  in.positions = keep[3]->GetGPUVirtualAddress();
  in.entries = keep[4]->GetGPUVirtualAddress();
  in.runs = keep[5]->GetGPUVirtualAddress();
  in.meshlet_count = static_cast<uint32_t>(g.meshlets.size() / 4);
  in.uvi_count = static_cast<uint32_t>(g.uvi.size());
  in.prim_count = static_cast<uint32_t>(g.prim.size());
  in.vertex_count = static_cast<uint32_t>(g.positions.size() / 3);
  in.entry_count = static_cast<uint32_t>(g.entries.size() / 2);
  in.mesh_count = static_cast<uint32_t>(g.runs.size() / 4);
  ID3D12Resource* mesh_triangles = gpu.Uav(size_t{in.mesh_count} * 4);
  ID3D12Resource* entry_offsets = gpu.Uav(size_t{in.entry_count} * 4);
  ID3D12Resource* counters = gpu.Uav(32);
  keep.insert(keep.end(), {mesh_triangles, entry_offsets, counters});
  ff7rt::capture::DecodeOutputs out;
  out.mesh_triangles = mesh_triangles->GetGPUVirtualAddress();
  out.entry_offsets = entry_offsets->GetGPUVirtualAddress();
  out.counters = counters->GetGPUVirtualAddress();
  gpu.Run([&](ID3D12GraphicsCommandList* list) { ff7rt::capture::RecordSize(list, in, out); });
  g.mesh_triangles = gpu.ReadArray<uint32_t>(mesh_triangles, in.mesh_count);
  uint32_t total = 0;
  for (uint32_t t : g.mesh_triangles) {
    g.mesh_base.push_back(total);
    total += t;
  }
  ID3D12Resource* base = gpu.Upload(g.mesh_base);
  keep.push_back(base);
  g.soup_buffer = gpu.Uav(size_t{total} * 36);
  in.mesh_base = base->GetGPUVirtualAddress();
  out.soup = g.soup_buffer->GetGPUVirtualAddress();
  out.soup_triangles = total;
  gpu.Run([&](ID3D12GraphicsCommandList* list) { ff7rt::capture::RecordDecode(list, in, out); });
  g.soup = gpu.ReadArray<float>(g.soup_buffer, size_t{total} * 9);
  const std::vector<uint32_t> c = gpu.ReadArray<uint32_t>(counters, 4);
  for (ID3D12Resource* r : keep) r->Release();
  std::printf("group %u: %u meshes, %u entries, %u triangles; decode counters %u %u %u %u\n", g.element,
              in.mesh_count, in.entry_count, total, c[0], c[1], c[2], c[3]);
  return c[0] == 0 && c[1] == 0 && c[2] == total && c[3] == 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::printf("usage: rt_test <folder written by export_rt_reference.py> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path folder = argv[1];
  const bool gbv = argc > 2 && std::string(argv[2]) == "--gbv";
  Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  ID3D12Device5* device5 = nullptr;
  D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
  gpu.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5));
  if (FAILED(gpu.device->QueryInterface(IID_PPV_ARGS(&device5))) ||
      options5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) {
    std::printf("no DXR 1.1 on this device\n");
    return 2;
  }
  std::string error;
  if (!ff7rt::capture::Initialize(gpu.device, &error) || !ff7rt::test::InitializeRayPasses(gpu.device, &error)) {
    std::printf("Initialize failed: %s\n", error.c_str());
    return 1;
  }
  const std::vector<float> scene = ReadArray<float>(folder / "scene.bin");
  const std::vector<float> rays = ReadArray<float>(folder / "rays.bin");
  const std::vector<uint32_t> ray_counts = ReadArray<uint32_t>(folder / "ray_counts.bin");
  const std::vector<double> game = ReadArray<double>(folder / "game_triangles.bin");
  if (scene.size() < 6 || rays.empty() || ray_counts.size() < 2 || game.empty()) {
    std::printf("missing data in %s\n", folder.string().c_str());
    return 2;
  }

  // 1. Decode every group: one mesh per control point.
  std::vector<Group> groups;
  bool decoded = true;
  for (uint32_t e = 0; e < 128; ++e) {
    const auto file = [&](const char* name) { return folder / ("g" + std::to_string(e) + "_" + name + ".bin"); };
    if (!std::filesystem::exists(file("instances"))) continue;
    Group g;
    g.element = e;
    g.meshlets = ReadArray<uint32_t>(file("meshlets"));
    g.uvi = ReadArray<uint32_t>(file("uvi"));
    g.prim = ReadArray<uint32_t>(file("prim"));
    g.positions = ReadArray<uint32_t>(file("positions"));
    g.entries = ReadArray<uint32_t>(file("entries"));
    g.runs = ReadArray<uint32_t>(file("runs"));
    g.instances = ff7rt::test::ReadFile(file("instances"));
    const std::vector<float> origin = ReadArray<float>(file("origin"));
    std::copy(origin.begin(), origin.begin() + 3, g.origin);
    decoded = Decode(gpu, g) && decoded;
    groups.push_back(std::move(g));
  }

  // 2. One BLAS per mesh, all built in one list with their own scratch ranges.
  struct Blas {
    std::vector<ff7rt::accel::SoupGeometry> geometries;
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
    UINT64 offset = 0, scratch_offset = 0;
  };
  std::vector<Blas> blases;
  UINT64 blas_bytes = 0, scratch_bytes = 0;
  const auto align = [](UINT64 v) { return (v + 255) & ~UINT64{255}; };
  for (const Group& g : groups) {
    for (size_t m = 0; m < g.mesh_triangles.size(); ++m) {
      Blas b;
      b.geometries.push_back({g.soup_buffer->GetGPUVirtualAddress() + UINT64{g.mesh_base[m]} * 36, g.mesh_triangles[m]});
      b.inputs = ff7rt::accel::BlasInputs(b.geometries, &b.descs);
      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {};
      device5->GetRaytracingAccelerationStructurePrebuildInfo(&b.inputs, &info);
      b.offset = blas_bytes;
      b.scratch_offset = scratch_bytes;
      blas_bytes += align(info.ResultDataMaxSizeInBytes);
      scratch_bytes += align(info.ScratchDataSizeInBytes);
      blases.push_back(std::move(b));
    }
  }
  for (Blas& b : blases) b.inputs.pGeometryDescs = b.descs.data();  // the vector moved
  ID3D12Resource* blas_buffer = gpu.Accel(blas_bytes);
  ID3D12Resource* scratch = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, scratch_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    ID3D12GraphicsCommandList4* list4 = nullptr;
    list->QueryInterface(IID_PPV_ARGS(&list4));
    for (const Blas& b : blases) {
      D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
      desc.DestAccelerationStructureData = blas_buffer->GetGPUVirtualAddress() + b.offset;
      desc.Inputs = b.inputs;
      desc.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress() + b.scratch_offset;
      list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    }
    list4->Release();
  });

  // 3. Instances (one per mesh: instance i = control point i = BLAS i), the TLAS, and the rays, in one list.
  std::vector<uint8_t> control_points;
  std::vector<uint32_t> instance_table;
  std::vector<float> group_table;
  std::vector<UINT64> blas_table;
  for (uint32_t slot = 0; slot < groups.size(); ++slot) {
    const Group& g = groups[slot];
    group_table.insert(group_table.end(), {g.origin[0], g.origin[1], g.origin[2], 0.0f});
    for (size_t m = 0; m < g.mesh_triangles.size(); ++m) {
      const uint32_t i = static_cast<uint32_t>(instance_table.size() / 4);
      instance_table.insert(instance_table.end(), {i, slot, i, 0});
      control_points.insert(control_points.end(), g.instances.begin() + m * 32, g.instances.begin() + (m + 1) * 32);
      blas_table.push_back(blas_buffer->GetGPUVirtualAddress() + blases[i].offset);
    }
  }
  const uint32_t instance_count = static_cast<uint32_t>(instance_table.size() / 4);
  ID3D12Resource* tables[4] = {gpu.Upload(control_points), gpu.Upload(instance_table), gpu.Upload(group_table),
                               gpu.Upload(blas_table)};
  ff7rt::test::InstancePassInputs in;
  in.control_points = tables[0]->GetGPUVirtualAddress();
  in.instances = tables[1]->GetGPUVirtualAddress();
  in.groups = tables[2]->GetGPUVirtualAddress();
  in.blases = tables[3]->GetGPUVirtualAddress();
  in.instance_count = in.control_point_count = in.blas_count = instance_count;
  in.group_count = static_cast<uint32_t>(groups.size());
  std::copy(scene.begin(), scene.begin() + 3, in.environment_origin);
  std::copy(scene.begin() + 3, scene.begin() + 6, in.pre_view_translation);
  ID3D12Resource* descs = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{instance_count} * 64,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlas_inputs =
      ff7rt::accel::TlasInputs(descs->GetGPUVirtualAddress(), instance_count);
  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlas_info = {};
  device5->GetRaytracingAccelerationStructurePrebuildInfo(&tlas_inputs, &tlas_info);
  ID3D12Resource* tlas = gpu.Accel(tlas_info.ResultDataMaxSizeInBytes);
  ID3D12Resource* tlas_scratch = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, tlas_info.ScratchDataSizeInBytes,
                                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  const uint32_t ray_count = static_cast<uint32_t>(rays.size() / 8);
  ID3D12Resource* ray_buffer = gpu.Upload(rays);
  ID3D12Resource* hits = gpu.Buffer(D3D12_HEAP_TYPE_DEFAULT, size_t{ray_count} * 16,
                                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    ID3D12GraphicsCommandList4* list4 = nullptr;
    list->QueryInterface(IID_PPV_ARGS(&list4));
    ff7rt::test::RecordInstances(list, in, descs->GetGPUVirtualAddress());
    ff7rt::compute::Transition(list, descs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    desc.DestAccelerationStructureData = tlas->GetGPUVirtualAddress();
    desc.Inputs = tlas_inputs;
    desc.ScratchAccelerationStructureData = tlas_scratch->GetGPUVirtualAddress();
    list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    ff7rt::compute::UavBarrier(list);  // the TLAS is read next
    ff7rt::test::RecordRayTest(list, tlas->GetGPUVirtualAddress(), ray_buffer->GetGPUVirtualAddress(), ray_count,
                                hits->GetGPUVirtualAddress());
    list4->Release();
  });
  const std::vector<uint32_t> gpu_hits = gpu.ReadArray<uint32_t>(hits, size_t{ray_count} * 4);
  const std::vector<uint32_t> got_descs = gpu.ReadArray<uint32_t>(descs, size_t{instance_count} * 16);

  // 4. The instance descriptions against the CPU: the game's offset (float, same order) exactly, the rotation within
  // float rounding, the BLAS, InstanceID and mask.
  int bad_descs = 0;
  std::vector<Tri> ours;
  for (uint32_t i = 0; i < instance_count; ++i) {
    const float* cp = reinterpret_cast<const float*>(control_points.data() + size_t{i} * 32);
    const float* q = cp + 4;
    const float* origin = groups[instance_table[i * 4 + 1]].origin;
    float t[3];
    for (int k = 0; k < 3; ++k) t[k] = in.pre_view_translation[k] + ((cp[1 + k] + origin[k]) + in.environment_origin[k]);
    const float* d = reinterpret_cast<const float*>(&got_descs[size_t{i} * 16]);
    const float rot[3][3] = {{1 - 2 * (q[1] * q[1] + q[2] * q[2]), 2 * (q[0] * q[1] - q[3] * q[2]), 2 * (q[0] * q[2] + q[3] * q[1])},
                             {2 * (q[0] * q[1] + q[3] * q[2]), 1 - 2 * (q[0] * q[0] + q[2] * q[2]), 2 * (q[1] * q[2] - q[3] * q[0])},
                             {2 * (q[0] * q[2] - q[3] * q[1]), 2 * (q[1] * q[2] + q[3] * q[0]), 1 - 2 * (q[0] * q[0] + q[1] * q[1])}};
    // Hit group contribution 0; flags TRIANGLE_FRONT_COUNTERCLOCKWISE (0x2: the game's winding, docs/recon.md).
    bool ok = got_descs[i * 16 + 12] == (i | 0xFF000000u) && got_descs[i * 16 + 13] == 0x02000000u &&
              (UINT64{got_descs[i * 16 + 15]} << 32 | got_descs[i * 16 + 14]) == blas_table[i];
    for (int r = 0; r < 3; ++r) {
      ok = ok && d[r * 4 + 3] == t[r];
      for (int c = 0; c < 3; ++c) ok = ok && std::abs(d[r * 4 + c] - rot[r][c]) <= 1e-6f;
    }
    if (!ok && ++bad_descs <= 3) std::printf("  instance %u: description differs\n", i);
  }

  // 5. The CPU references: A from our soups with the game's formula, B from the game's triangles.
  uint32_t instance = 0;
  for (const Group& g : groups) {
    for (size_t m = 0; m < g.mesh_triangles.size(); ++m, ++instance) {
      const float* cp = reinterpret_cast<const float*>(control_points.data() + size_t{instance} * 32);
      float t[3];
      for (int k = 0; k < 3; ++k)
        t[k] = in.pre_view_translation[k] + ((cp[1 + k] + g.origin[k]) + in.environment_origin[k]);
      const Vec offset = {t[0], t[1], t[2]};
      for (uint32_t p = 0; p < g.mesh_triangles[m]; ++p) {
        const float* v = &g.soup[(size_t{g.mesh_base[m]} + p) * 9];
        Vec w[3];
        for (int k = 0; k < 3; ++k) w[k] = Rotate(cp + 4, {v[k * 3], v[k * 3 + 1], v[k * 3 + 2]}) + offset;
        ours.push_back(MakeTri(w[0], w[1], w[2], instance, p));
      }
    }
  }
  std::vector<Tri> theirs;
  for (size_t i = 0; i < game.size() / 9; ++i) {
    const double* v = &game[i * 9];
    theirs.push_back(MakeTri({v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]}, ~0u, ~0u));
  }
  const std::vector<Hit> ref_a = TraceAll(ours, rays);
  const std::vector<Hit> ref_b = TraceAll(theirs, rays);

  // 6. Compare.
  const size_t aimed = ray_counts[0], grid = ray_counts[1];
  std::printf("%u instances, %zu BLASes (%.1f MB), TLAS %.1f KB; %zu triangles ours, %zu the game's; %u rays\n",
              instance_count, blases.size(), blas_bytes / 1048576.0, tlas_info.ResultDataMaxSizeInBytes / 1024.0,
              ours.size(), theirs.size(), ray_count);
  std::printf("instance descriptions that differ: %d of %u\n", bad_descs, instance_count);
  bool pass = decoded && bad_descs == 0 && ours.size() == theirs.size();
  std::printf("A. against our soup placed with the game's formula:\n");
  pass = Report("aimed rays", CompareHits(gpu_hits, ref_a, 0, aimed, true), true) && pass;
  pass = Report("grid rays", CompareHits(gpu_hits, ref_a, aimed, grid, true), true) && pass;
  std::printf("B. against the game's own triangles (RenderDoc):\n");
  pass = Report("aimed rays", CompareHits(gpu_hits, ref_b, 0, aimed, false), false) && pass;
  pass = Report("grid rays", CompareHits(gpu_hits, ref_b, aimed, grid, false), false) && pass;
  const UINT64 errors = gpu.DebugErrors();
  pass = pass && errors == 0;
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", pass ? "PASS" : "FAIL");

  for (ID3D12Resource* r : tables) r->Release();
  for (ID3D12Resource* r : {blas_buffer, scratch, descs, tlas, tlas_scratch, ray_buffer, hits}) Release(r);
  for (Group& g : groups) Release(g.soup_buffer);
  device5->Release();
  ff7rt::test::ShutdownRayPasses();
  ff7rt::capture::Shutdown();
  return pass ? 0 : 1;
}
