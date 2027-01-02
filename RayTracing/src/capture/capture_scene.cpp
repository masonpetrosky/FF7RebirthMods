// The scenes and the depth check (capture_manager.hpp, docs/plan.md "Stage 2 in game"): a view's scene (the
// environment's instances, the characters' and props', the TLAS) at the sun's draw or for the check, and the check's
// sample, rays and readback.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "capture/capture.hpp"
#include "capture/capture_internal.hpp"
#include "capture/capture_manager.hpp"
#include "capture/native_leaf.hpp"
#include "capture/survey.hpp"
#include "geometry/foliage_pose.hpp"
#include "geometry/wind_pose.hpp"
#include "geometry/wind_probe.hpp"
#include "gpu/accel.hpp"
#include "gpu/compute.hpp"
#include "gpu/gpu_crash.hpp"

namespace ff7rt::capture {
using namespace internal;

// ---------------------------------------------------------------------------------------------------------------
// Scenes

// How many instances a scene's environment may fill, of `points` control points: what the game would draw of them, and
// some more, as the last scenes of this shot told when they were read back, and every point that has come since. All of
// them at a cut, where nothing is known yet.
uint32_t Manager::Impl::EnvironmentRoom(uint32_t points) const {
  uint64_t room = 0;
  for (const EnvironmentRead& r : environment_reads_)
    if (r.shot == shot_)
      room = std::max(room, uint64_t{r.wanted} + r.wanted / 4 + 4096 + (points > r.points ? points - r.points : 0));
  if (room == 0) room = points;
  return static_cast<uint32_t>(std::min<uint64_t>({(room + 4095) & ~4095ull, points, settings_.max_instances}));
}

// The environment of a scene (group_instances.hlsl): every group with a complete generation, an origin and its control
// points, listed in the scene's table region for the GPU, which places the points the game would draw by their size in
// this view, from the region's first instance on. The instances it may fill (0: no environment); what it did is read
// back with the scene's slot (ReadEnvironment).
uint32_t Manager::Impl::RecordEnvironment(ID3D12GraphicsCommandList* list, ListWork* work,
                                          D3D12_GPU_VIRTUAL_ADDRESS view, D3D12_GPU_VIRTUAL_ADDRESS globals,
                                          const float* origin, uint32_t region, uint32_t slot) {
  if (globals == 0 && origin == nullptr) return 0;
  std::vector<const Group*>& groups = scene_items_;  // build 3 (5f): its storage kept between scenes
  groups.clear();
  for (const auto& [fp, g] : groups_) {
    const Generation& a = g.active;
    if (a.stage != Stage::kComplete || !g.has_origin || g.copies[kC][0].bytes == 0 || a.blas_addresses.empty())
      continue;
    if (g.absent) ++stats_.scene_groups_absent;  // build 61: the game draws it no more (NoteFit)
    else groups.push_back(&g);
  }
  // In one order from scene to scene, and so their instances.
  std::sort(groups.begin(), groups.end(),
            [](const Group* a, const Group* b) { return a->fingerprint < b->fingerprint; });
  struct GroupEntry {
    uint32_t first_block, points, points_at, first_prefab, prefabs;
    float origin[3];
  };
  struct PrefabEntry {
    uint64_t blas;
    uint32_t first_record, meshes;
    float centre[3], reach;
  };
  static_assert(sizeof(GroupEntry) == FF7RT_GROUP_BYTES && sizeof(PrefabEntry) == FF7RT_PREFAB_BYTES);
  Slot& s = slots_[slot];
  uint8_t* table = scene_tables_bytes_ + size_t{s.table_region} * kTableHalf;
  uint32_t blocks = 0, prefabs = 0, points = 0;
  const Group* plants = nullptr;
  uint32_t plant_group = kNoWord, available = 0;
  const Group* tree = nullptr;
  uint32_t tree_group = kNoWord, tree_table = 0;
  const Group* palm = nullptr;
  uint32_t palm_group = kNoWord;
  for (const Group* group : groups) {
    const Group& g = *group;
    const Generation& a = g.active;
    const uint32_t own = g.counts[kC][0], own_prefabs = static_cast<uint32_t>(a.blas_addresses.size());
    const uint32_t own_blocks = (own + FF7RT_BLOCK_POINTS - 1) / FF7RT_BLOCK_POINTS;
    if (s.scene_groups.size() == FF7RT_GROUPS || blocks + own_blocks > FF7RT_BLOCKS ||
        prefabs + own_prefabs > kScenePrefabs) {
      ++stats_.scene_groups_left_out;  // no room: never silently (the tests' cap once dropped most of a view)
      continue;
    }
    // Only real prefabs may be named by control points. The extra entries after them are Place's private choices.
    const bool extended = a.grass_lods && own_prefabs == kGrassRuns && g.prefabs.size() == kGrassCount &&
                          a.triangles.size() == kGrassRuns;
    const uint32_t real = extended ? kGrassCount : own_prefabs;
    const GroupEntry entry = {blocks,  own,  g.copies[kC][0].offset,
                              prefabs, real, {g.origin[0], g.origin[1], g.origin[2]}};
    memcpy(table + s.scene_groups.size() * sizeof(entry), &entry, sizeof(entry));
    // Per prefab its BLAS, its first mesh record and its mesh count (no records yet: none, so forced opaque), and how
    // far off its sphere is still drawn (group_instances.h). A group no culling pass gave a least size takes one far
    // under any seen (1.6e-5 for buildings).
    constexpr float kUnknownLeast = 1e-6f, kOfProjection = 8.0f / 9.0f;
    const float least = (g.least_size > 0 ? g.least_size : kUnknownLeast) * least_size_scale_;
    const bool with_records = a.records_masks != kNoWord;
    uint8_t* at = table + FF7RT_PREFABS_AT + size_t{prefabs} * sizeof(PrefabEntry);
    for (uint32_t p = 0; p < own_prefabs; ++p, at += sizeof(PrefabEntry)) {
      const std::pair<uint32_t, uint32_t> meshes =
          with_records && (p < g.prefabs.size() || extended) ? g.MeshRange(p) : std::pair<uint32_t, uint32_t>{1, 0};
      PrefabEntry e = {a.blas_addresses[p],
                       a.records.offset / 8 + meshes.first,
                       meshes.first <= meshes.second ? meshes.second - meshes.first + 1 : 0,
                       {},
                       FF7RT_REACH_FOREVER};
      if (p < g.spheres.size() && least > 0) {
        const std::array<float, 4>& sphere = g.spheres[p];
        const float reach = 4 * sphere[3] * sphere[3] * kOfProjection * kOfProjection / least;
        if (sphere[3] > 0 && std::isfinite(sphere[0] + sphere[1] + sphere[2])) {
          memcpy(e.centre, sphere.data(), sizeof(e.centre));
          e.reach = std::min(reach, FF7RT_REACH_FOREVER);
        }
      }
      if (extended && p >= real) {
        constexpr uint32_t triangles[kGrassExtra] = {664, 332, 268};
        if (a.triangles[p] != triangles[p - real]) e.blas = 0;
        e.centre[0] = g.lod_scale;
      }
      if (extended && p == kGrassMesh && with_records && !a.uv_less && g.lod_scale > 0 && meshes.first == p &&
          meshes.second == p && a.records.bytes >= kGrassRuns * 8 && g.copies[kC][2].bytes >= kGrassCount * 112 &&
          g.copies[kC][2].offset < 0x80000000u - kGrassCount * 112) {
        // The tagged count names the live MeshInfo for a single-mesh prefab. Place restores the count before Opaque.
        e.meshes = 0x80000000u | (g.copies[kC][2].offset + p * 112);
      }
      memcpy(at, &e, sizeof(e));
    }
    // The check's own View has only 160 rows. Only the game's lighting view has the clock.
    if (foliage_pose_ && foliage_ready_ && region < kSceneRegions && view &&
        (!check_frame_ || view != check_frame_->GetGPUVirtualAddress()) && g.fingerprint == 0x4f0fe1a4038b8541ull &&
        own == 115357 && real == 27 && g.prefabs.size() == 27 && a.wind_indices.bytes >= 12753 * 12 &&
        a.bases.size() >= 27 && a.triangles.size() >= 27 && g.copies[kC][0].bytes >= 115357 * 32 &&
        g.copies[kC][1].bytes >= 27 * 144 && with_records && a.records.bytes >= 27 * 8 && !a.uv_less) {
      available = foliage_ready_ & a.foliage_mapped;
      for (UINT j = 0; j < 3; ++j) {
        const UINT m = foliage::kMesh[j];
        if (!a.blas_addresses[m] || g.prefabs[m].first != m || g.prefabs[m].second != m ||
            a.triangles[m] != foliage::kTriangles[j])
          available &= ~(1u << j);
      }
      if (available) {
        plants = &g;
        plant_group = static_cast<uint32_t>(s.scene_groups.size());
      }
    }
    if (foliage_pose_ && (foliage_ready_ & a.foliage_mapped & foliage::kTreeFlag) && region < kSceneRegions && view &&
        (!check_frame_ || view != check_frame_->GetGPUVirtualAddress()) && g.fingerprint == 0x8d592a035471e927ull &&
        own == 735 && real == 19 && g.prefabs.size() == 19 && a.blas_addresses[15] && g.prefabs[15].first == 30 &&
        g.prefabs[15].second == 31 && a.bases.size() == 38 && a.triangles.size() == 38 &&
        a.triangles[30] == foliage::kTreeWood && a.triangles[31] == foliage::kTreeLeaves &&
        a.wind_indices.bytes >= foliage::kTreeTriangles * 12 && g.copies[kC][0].bytes >= 735 * 32 &&
        g.copies[kC][1].bytes >= 19 * 144 && with_records && a.records.bytes >= 38 * 8 && !a.uv_less) {
      tree = &g;
      tree_group = static_cast<uint32_t>(s.scene_groups.size());
    }
    if (pose_pso_ && wind_cached_ && view && (!check_frame_ || view != check_frame_->GetGPUVirtualAddress()) &&
        g.fingerprint == 0xa5196a80fd778f3eull && own == 97 && own_prefabs == 6 && a.wind_mapped &&
        a.wind_indices.bytes >= wind_pose::kTriangles * 12 && a.bases.size() == 12 &&
        a.triangles[2] == wind_pose::kFirst && a.triangles[3] == wind_pose::kSecond &&
        g.copies[kC][0].bytes >= 97 * 32 && g.copies[kC][1].bytes >= 6 * 144 && a.blas_addresses[1] && with_records &&
        a.records.bytes >= 12 * 8 && !a.uv_less && g.prefabs.size() == 6 && g.prefabs[1].first == 2 &&
        g.prefabs[1].second == 3) {
      palm = &g;
      palm_group = static_cast<uint32_t>(s.scene_groups.size());
    }
    s.scene_groups.push_back(g.fingerprint);
    blocks += own_blocks;
    prefabs += own_prefabs;
    points += own;
  }
  if (points == 0) return 0;
  s.scene_points = points;
  const D3D12_GPU_VIRTUAL_ADDRESS table_va =
      scene_tables_->GetGPUVirtualAddress() + uint64_t{s.table_region} * kTableHalf;
  if (origin != nullptr) {  // our copy of the origin, the passes' Globals
    const float ours[4] = {origin[0], origin[1], origin[2], 0};
    memcpy(table + kOriginTableAt, ours, sizeof(ours));
    globals = table_va + kOriginTableAt;
  }
  const uint32_t room = EnvironmentRoom(points);
  const uint32_t results = kStatusBytes + s.table_region * kEnvironmentBytes;
  const uint32_t result_bytes =
      FF7RT_ENVIRONMENT_HEADER + static_cast<uint32_t>(s.scene_groups.size()) * FF7RT_ENVIRONMENT_GROUP;
  Use(list, work_, &work->work, ListWork::State::kUav);
  draws::RecordClearCounters(list, work_->GetGPUVirtualAddress(), results, result_bytes / 4);
  compute::UavBarrier(list);
  Use(list, copies_, &work->copies, ListWork::State::kRead);
  uint32_t override_pose[2] = {kNoWord, 0};
  ID3D12GraphicsCommandList4* rt = nullptr;
  if ((plants || tree) && SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&rt)))) {
    const auto& a = plants ? plants->active : tree->active;
    const auto& target = foliage_[region];
    const auto address = blas_->GetGPUVirtualAddress() + target.blas.offset;
    foliage::Params params = {foliage_cache_.offset + foliage::kHalf,
                              a.wind_indices.offset,
                              0,
                              0,
                              {},
                              target.soup.offset,
                              {},
                              a.records.offset / 8,
                              target.placements.offset,
                              target.records.offset / 8,
                              results + 12,
                              available,
                              static_cast<UINT>(address),
                              static_cast<UINT>(address >> 32),
                              {},
                              {foliage_strides_[0], foliage_strides_[1], foliage_strides_[2]}};
    Use(list, soup_, &work->soup, ListWork::State::kUav);
    Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
    Use(list, records_, &work->records_state, ListWork::State::kUav);
    Use(list, albedo_records_, &work->albedo_records, ListWork::State::kUav);
    const auto record = [&](const Group& g) {
      params.points = g.copies[kC][0].offset;
      params.primitives = g.copies[kC][1].offset;
      std::copy_n(g.origin, 3, params.group_origin);
      foliage::Record(list, foliage_root_, foliage_select_, foliage_pose_, params, copies_, work_, soup_, soup_uv_,
                      records_, albedo_records_, globals, view);
    };
    if (plants) {
      for (UINT j = 0; j < 3; ++j)
        if (available & (1u << j)) params.source[j] = a.decode.soup.At(a.bases[foliage::kMesh[j]]);
      record(*plants);
      override_pose[0] = plant_group;
      override_pose[1] = 0x80000000u | target.placements.offset;
    }
    if (tree) {
      const auto& branch = tree->active;
      UINT64 at = address;
      for (UINT j = 0; j < 3; ++j) at += UINT64{foliage_strides_[j]} * foliage::kSlots[j];
      params.low = static_cast<UINT>(at);
      params.high = static_cast<UINT>(at >> 32);
      params.cache = foliage_cache_.offset + foliage::kTreeCache;
      params.indices = branch.wind_indices.offset;
      params.source[0] = branch.decode.soup.At(branch.bases[30]);
      params.source[1] = branch.decode.soup.At(branch.bases[31]);
      params.destination += foliage::kPoseTriangles;
      params.records_first = branch.records.offset / 8;
      params.records_out += foliage::kPoses;
      params.placements += foliage::kTreePlacements;
      params.available = foliage::kTreeFlag;
      record(*tree);
      tree_table = params.placements;
      available |= foliage::kTreeFlag;
    }
    Use(list, soup_, &work->soup, ListWork::State::kRead);
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> parts;
    UINT64 dst = address;
    // Each of the six plant poses and the tree has separate scratch. One barrier follows all builds.
    UINT64 workspace = scratch_->GetGPUVirtualAddress() + target.scratch.offset;
    for (UINT j = 0; j < 4; ++j) {
      for (UINT k = 0; k < foliage::kSlots[j]; ++k, dst += foliage_strides_[j], workspace += foliage_scratch_[j]) {
        if (!(available & (1u << j))) continue;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
        build.ScratchAccelerationStructureData = workspace;
        const UINT64 tri =
            target.soup.offset + (j == 3 ? foliage::kPoseTriangles : foliage::kSoup[j] + k * foliage::kTriangles[j]);
        build.Inputs = foliage::Inputs(soup_->GetGPUVirtualAddress() + tri * 36, j, &parts);
        build.DestAccelerationStructureData = dst;
        if (target.built & (1u << j)) {
          build.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
          build.SourceAccelerationStructureData = dst;
        }
        rt->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
      }
    }
    compute::UavBarrier(list);
    rt->Release();
    s.foliage_region = region;
    s.foliage_built = available;
  }
  if (palm && SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&rt)))) {
    const auto& a = palm->active;
    const auto& target = palm_[region];
    const auto address = blas_->GetGPUVirtualAddress() + target.blas.offset;
    const wind_pose::Params params = {wind_cache_.offset + wind_probe::kCacheBytes / 2,
                                      a.wind_indices.offset,
                                      palm->copies[kC][0].offset,
                                      palm->copies[kC][1].offset + 144,
                                      a.decode.soup.At(a.bases[2]),
                                      a.decode.soup.At(a.bases[3]),
                                      target.soup.offset,
                                      a.records.offset / 8 + 2,
                                      {palm->origin[0], palm->origin[1], palm->origin[2]},
                                      target.records.offset / 8,
                                      target.placements.offset,
                                      static_cast<UINT>(address),
                                      static_cast<UINT>(address >> 32),
                                      target.stride};
    Use(list, soup_, &work->soup, ListWork::State::kUav);
    Use(list, soup_uv_, &work->soup_uv, ListWork::State::kUav);
    Use(list, records_, &work->records_state, ListWork::State::kUav);
    Use(list, albedo_records_, &work->albedo_records, ListWork::State::kUav);
    wind_pose::Record(list, pose_root_, pose_pso_, params, copies_, work_, soup_, soup_uv_, records_, albedo_records_,
                      globals, view);
    Use(list, soup_, &work->soup, ListWork::State::kRead);
    std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> parts;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
    const bool refit = settings_.wind_refit && a.serial != 0 && target.completed_generation == a.serial;
    build.ScratchAccelerationStructureData = scratch_->GetGPUVirtualAddress() + target.scratch.offset;
    for (UINT i = 0; i < (target.stride ? wind_pose::kShared : 1); ++i) {
      const UINT64 triangle = target.soup.offset + i * wind_pose::kTriangles;
      build.Inputs = wind_pose::Inputs(soup_->GetGPUVirtualAddress() + triangle * 36, &parts, settings_.wind_refit);
      build.DestAccelerationStructureData = address + i * target.stride;
      if (refit) {
        build.Inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        build.SourceAccelerationStructureData = build.DestAccelerationStructureData;
      }
      rt->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
      compute::UavBarrier(list);  // scratch is shared, then the scene reads all finished BLASes
    }
    rt->Release();
    if (settings_.wind_refit) {
      s.pose_region = region;
      s.pose_generation = a.serial;
      s.pose_refit = refit;
    }
    override_pose[0] = palm_group;
    override_pose[1] = params.placements_out;
    if (!pose_report_ || frame_ >= pose_report_ + 120) {
      pose_report_ = frame_;
      decode_notes_.push_back("Wind pose recorded at present " + std::to_string(frame_) + " generation " +
                              std::to_string(a.serial) + " region " + std::to_string(region) + ".");
    }
  }
  Use(list, scene_instances_, &work->scene_instances, ListWork::State::kUav);
  Use(list, records_, &work->records_state, ListWork::State::kRead);
  list->SetComputeRootSignature(environment_root_);
  list->SetComputeRootShaderResourceView(0, copies_->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(1, table_va);
  list->SetComputeRootShaderResourceView(2, records_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(3, scene_instances_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(4, work_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(5, scene_blocks_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(6, globals);
  list->SetComputeRootConstantBufferView(7, view);
  // The wind-capable placement shader can outlive failed pose setup. Always supply its no-override sentinel.
  const uint32_t constants[11] = {static_cast<uint32_t>(s.scene_groups.size()),
                                  blocks,
                                  region * scene_capacity_,
                                  room,
                                  kRecords,
                                  results,
                                  region * kSceneBlockBytes,
                                  override_pose[0],
                                  override_pose[1],
                                  tree_table ? tree_group : kNoWord,
                                  tree_table};
  list->SetComputeRoot32BitConstants(8, 11, constants, 0);
  const auto run = [&](ID3D12PipelineState* pass, uint32_t thread_groups) {
    list->SetPipelineState(pass);
    list->Dispatch(thread_groups, 1, 1);
    compute::UavBarrier(list);
  };
  run(environment_count_, blocks);
  run(environment_decide_, 1);
  run(environment_place_, blocks);
  run(environment_rest_, (room + 1023) / 1024);
  AddBulk(slot, Bulk::What::kEnvironment, 0, 0, {results, result_bytes});
  ++stats_.scene_environments;
  return room;
}

// What a scene's environment passes did, once its list has run: the room the next scenes get, where each group's
// instances begin (the scene's layout, for the names of what a ray met), and the control points placed nowhere for not
// being a rigid placement (build 3 (7b)), their groups named.
void Manager::Impl::ReadEnvironment(const Slot& s, const Bulk& b) {
  const uint8_t* bytes = bulk_bytes_ + b.readback.offset;
  if (b.readback.bytes < FF7RT_ENVIRONMENT_HEADER + s.scene_groups.size() * FF7RT_ENVIRONMENT_GROUP) return;
  uint32_t head[4];
  memcpy(head, bytes, sizeof(head));
  if (s.foliage_built && (!foliage_report_ || frame_ >= foliage_report_ + 60)) {
    foliage_report_ = frame_;
    decode_notes_.push_back("Gongaga wind poses at present " + std::to_string(s.frame) + " region " +
                            std::to_string(s.foliage_region) + " mask " + std::to_string(s.foliage_built) + " levels " +
                            Hex(head[3]) + ".");
  }
  environment_read_ = (environment_read_ + 1) % kEnvironmentReads;
  environment_reads_[environment_read_] = {s.scene_shot,   s.scene_points, head[0],
                                           head[1],        head[2],        static_cast<uint32_t>(s.scene_groups.size()),
                                           s.scene_serial, s.scene_room};
  environment_step_ = std::max(environment_step_, head[0]);
  auto* layout = history_.Find(s.scene_serial);
  for (size_t k = 0; k < s.scene_groups.size(); ++k) {
    uint32_t group[2];  // its first instance, its points placed nowhere
    memcpy(group, bytes + FF7RT_ENVIRONMENT_HEADER + k * FF7RT_ENVIRONMENT_GROUP, sizeof(group));
    if (layout) layout->groups_at.push_back({group[0], s.scene_groups[k]});
    if (group[1] == 0) continue;
    stats_.guarded_control_points += group[1];
    if (guard_notes_ >= kGuardNotesPerWindow) continue;
    ++guard_notes_;
    Note("Guard: " + std::to_string(group[1]) + " of the environment's group " + Hex(s.scene_groups[k]) +
         "'s control points were no rigid placement (a quaternion not of unit length, or a position past any place) "
         "and were placed nowhere; the scene of our frame " +
         std::to_string(s.frame) + ".");
  }
}

Manager::EnvironmentView Manager::Impl::EnvironmentOf(uint32_t serial) {
  std::lock_guard lock(mutex_);
  for (const EnvironmentRead& e : environment_reads_) {
    if (e.serial != serial || serial == 0) continue;
    EnvironmentView view = {e.serial, e.points, e.wanted, e.placed, e.step, e.room, {}};
    if (const auto* l = history_.Find(serial)) view.groups_at = l->groups_at;
    return view;
  }
  return {};
}

// The scene of a view (stage 2), recorded in `list` into the next region of scene_instances_ and its TLAS:
//   - the environment's instances (RecordEnvironment) placed with `view`, a View constant buffer of that view (the
//     translated world they are in), and the base pass's MassiveEnvironmentOrigin: `origin`, our copy of it (written
//     into the scene's table region, where the passes read it), or, when null, `globals`, a buffer that starts with
//     it (the check's own copy; a base pass $Globals in the offline tests). Neither: no environment. The table the
//     CPU writes for them in a region of scene_tables_, given back once the GPU is done with the list (its scene
//     slot read back) or when the list never runs;
//   - then kSceneDrawSlots of character and prop instances (scene_gather.hlsl): those of the lists of this view
//     submitted before `list` is (their blocks of the draw ring, written in those lists), chosen when it is
//     (FillScene, build 3 (2)); the slots left over hold inactive instances;
//   - then the TLAS over both.
// What it reads must be done on the GPU before `list` runs: the view's lists are submitted to the queue `list` goes to.
// The scene's slot goes into work->records. Its region; kSceneRegions, with why, when nothing was recorded.
uint32_t Manager::Impl::RecordScene(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                                    D3D12_GPU_VIRTUAL_ADDRESS globals, const float* origin, uint64_t view_key,
                                    uint8_t timing_kind, std::string* why) {
  if (scene_instances_ == nullptr) {
    *why = "no scene buffers";
    return kSceneRegions;
  }
  if (free_table_regions_.empty()) {
    ++stats_.scene_no_tables;
    *why = "no free table region (the GPU is far behind)";
    return kSceneRegions;
  }
  uint32_t region = scene_next_;
  for (uint32_t attempt = 0;; ++attempt) {
    if (attempt == kSceneRegions) {
      *why = "all scene regions await retirement";
      return kSceneRegions;
    }
    const auto& old = scenes_[region];
    if (old.record >= slots_.size() || slots_[old.record].use != old.record_use ||
        slots_[old.record].state == SlotState::kFree)
      break;
    region = (region + 1) % kSceneRegions;
  }
  ID3D12GraphicsCommandList4* list4 = nullptr;
  const auto builder = work->scene_builder;
  if (builder.build == nullptr && FAILED(list->QueryInterface(IID_PPV_ARGS(&list4)))) {
    *why = "no ray tracing command list";
    return kSceneRegions;
  }
  const uint32_t slot = AllocateSlot(Purpose::kScene);  // the list's submission and completion, and the timing
  if (slot == kSlots) {
    if (list4 != nullptr) list4->Release();
    *why = "no record slot";
    return kSceneRegions;
  }
  const uint32_t tr = free_table_regions_.back();
  free_table_regions_.pop_back();
  slots_[slot].table_region = tr;
  uint32_t upload = leaf::cache.requested & ~leaf::cache.available.load();
  // A submitted copy publishes on its fence. A recording can still be discarded.
  if (upload)
    for (const auto& other : slots_) {
      if (other.state == SlotState::kSubmitted || other.state == SlotState::kInFlight) upload &= ~other.leaf_levels;
    }
  slots_[slot].leaf_levels = upload;
  if (upload) {
    Use(list, masks_, &work->masks, ListWork::State::kCopySource);
    const uint32_t n = (std::min)(4096u, mask_slots_);
    leaf::cache.Publish(list, masks_, uint64_t{n} * survey::kMaskSlotBytes + leaf::kPatterns, upload);
  }
  Track(work, slot);
  scene_next_ = (region + 1) % kSceneRegions;
  const uint32_t timing = BeginTiming(list);
  const uint32_t first = region * scene_capacity_;
  const uint32_t environment = RecordEnvironment(list, work, view, globals, origin, region, slot);
  // The characters and props: kSceneDrawSlots after the environment, gathered from the draw ring by the table that
  // FillScene writes when this list is submitted (the lists of this view submitted before it); until then the table
  // has no block, so a list that never runs leaves only inactive slots.
  const uint64_t table_at = uint64_t{tr} * kTableHalf + kBlockTableAt;
  memset(scene_tables_bytes_ + table_at, 0, 16);
  // Build 51: a counter of the instances the gather leaves out as copies of one before them, read back with the slot.
  Range copies;
  if (!work_alloc_.Allocate(4, &copies)) copies = Range{};
  Use(list, work_, &work->work, ListWork::State::kUav);
  if (copies.bytes != 0) {
    draws::RecordClearCounters(list, work_->GetGPUVirtualAddress(), copies.offset, 1);
    compute::UavBarrier(list);
  }
  Use(list, draw_instances_, &work->draw_instances, ListWork::State::kRead);
  Use(list, scene_instances_, &work->scene_instances, ListWork::State::kUav);
  list->SetComputeRootSignature(gather_root_);
  list->SetPipelineState(gather_pso_);
  list->SetComputeRootShaderResourceView(0, scene_tables_->GetGPUVirtualAddress() + table_at);
  list->SetComputeRootShaderResourceView(1, draw_instances_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(2, scene_instances_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(4, work_->GetGPUVirtualAddress());
  const uint32_t gather[3] = {first + environment, kSceneDrawSlots, copies.bytes != 0 ? copies.offset : kNoWord};
  list->SetComputeRoot32BitConstants(3, 3, gather, 0);
  // Build 52: one group takes the scene's instances, its table of them in group memory, and one a 1024 slots
  // writes those past them inactive (scene_gather.hlsl).
  static_assert(kSceneDrawSlots <= 4096, "scene_gather.hlsl's table holds about twice the slots");
  list->Dispatch(1 + (kSceneDrawSlots + 1023) / 1024, 1, 1);
  compute::UavBarrier(list);
  if (copies.bytes != 0) {
    AddBulk(slot, Bulk::What::kSceneCopies, 0, 0, copies);
    work_alloc_.Free(copies, frame_);
  }
  const uint32_t base = environment + kSceneDrawSlots;
  const uint32_t meshes = RecordMeshletInstances(list, work, view_key, slot, first + base);
  const uint32_t total = base + meshes;  // unfilled slots inactive
  Use(list, scene_instances_, &work->scene_instances, ListWork::State::kRead);
  const auto instances = scene_instances_->GetGPUVirtualAddress() + uint64_t{first} * 64;
  const auto dest = scene_tlas_[region]->GetGPUVirtualAddress();
  if (builder.build != nullptr) {
    builder.build(builder.context, instances, total, scene_tlas_scratch_, dest);
  } else {
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC desc = {};
    desc.DestAccelerationStructureData = dest;
    desc.Inputs = accel::TlasInputs(instances, total);
    desc.ScratchAccelerationStructureData = scene_tlas_scratch_->GetGPUVirtualAddress();
    list4->BuildRaytracingAccelerationStructure(&desc, 0, nullptr);
    list4->Release();
  }
  compute::UavBarrier(list);  // the TLAS, before the rays
  RecordSectionAlbedo(list, work, tr);
  EndTiming(list, work, timing, timing_kind);
  Scene& sc = scenes_[region];
  Slot& s = slots_[slot];
  sc = {view_key, environment, 0,  environment, static_cast<uint32_t>(s.scene_groups.size()), slot, s.use,
        frame_,   0,           tr, false};
  // Build 61: its layout kept by serial, for its fit judgements read later (NoteFit).
  sc.serial = history_.Begin(environment);
  s.scene_serial = sc.serial;
  s.scene_room = environment;
  s.scene_shot = shot_;
  ++stats_.scene_tlases;
  return region;
}

uint32_t Manager::Impl::SectionAlbedoRecord(Section& s) {
  if (s.albedo == kNoWord) {
    Range slot;
    if (section_albedo_ == nullptr || !section_alloc_.Allocate(256, &slot)) {
      ++stats_.section_no_room;
      return 0;
    }
    s.albedo = slot.offset / 256;
    section_resets_.push_back(s.albedo);
    ++stats_.section_slots_taken;
  }
  return survey::kAlbedoSection | s.albedo;
}

std::vector<uint32_t> Manager::Impl::SectionSlots() {
  std::lock_guard lock(mutex_);
  std::vector<uint32_t> slots;
  for (const auto& [key, s] : sections_)
    if (s.albedo != kNoWord) slots.push_back(s.albedo);
  return slots;
}

void Manager::Impl::RecordSectionAlbedo(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t table_region) {
  if (section_albedo_ == nullptr || section_reset_pso_ == nullptr || section_finalize_pso_ == nullptr) return;
  Use(list, section_albedo_, &work->sections, ListWork::State::kUav);
  list->SetComputeRootSignature(section_root_);
  list->SetComputeRootUnorderedAccessView(1, section_albedo_->GetGPUVirtualAddress());
  // The new sections' slots first (the oldest kSceneResets; the rest at the next scene), from the scene's table region.
  const uint32_t resets = static_cast<uint32_t>(std::min<size_t>(section_resets_.size(), kSceneResets));
  const uint64_t resets_at = uint64_t{table_region} * kTableHalf + kResetTableAt;
  if (resets != 0) {
    memcpy(scene_tables_bytes_ + resets_at, section_resets_.data(), size_t{resets} * 4);
    work->resets.insert(work->resets.end(), section_resets_.begin(), section_resets_.begin() + resets);
    section_resets_.erase(section_resets_.begin(), section_resets_.begin() + resets);
    stats_.section_resets += resets;
  }
  // section_albedo.hlsl's constants: alpha.hlsli's limits (unused here), the cell (unused), the slots, the resets.
  const uint32_t constants[6] = {0, 0, 0, survey::kNoSampleCell, section_slots_, resets};
  list->SetComputeRoot32BitConstants(2, 6, constants, 0);
  list->SetComputeRootShaderResourceView(0, scene_tables_->GetGPUVirtualAddress() + resets_at);
  if (resets != 0) {
    list->SetPipelineState(section_reset_pso_);
    list->Dispatch((resets + 63) / 64, 1, 1);
    compute::UavBarrier(list);
  }
  list->SetPipelineState(section_finalize_pso_);
  list->Dispatch((section_slots_ + 63) / 64, 1, 1);
  compute::UavBarrier(list);
}

// The characters and props of a scene (build 3 (2)): the blocks of the draw ring of the lists submitted with its view
// so far (still alive), in its table for the gather (scene_gather.hlsl) to copy before its TLAS is built. Called as
// the scene's list is submitted (AtExecute, before the GPU runs it), or just before our own list with the check's own
// scene goes. Blocks past kSceneDrawSlots (or the table's entries) are left out and counted.
void Manager::Impl::FillScene(uint32_t region) {
  Scene& sc = scenes_[region];
  if (sc.filled || sc.table_region >= kSceneTableRegions) return;
  uint8_t* table = scene_tables_bytes_ + size_t{sc.table_region} * kTableHalf + kBlockTableAt;
  uint32_t blocks = 0, instances = 0;
  bool over = false;
  for (const DrawBlock& b : draw_blocks_) {
    // Of its view, its instances recorded lately, its list submitted (a batch's block waits for its source list).
    if (b.view_key != sc.view_key || b.count == 0 || b.submitted == kNoFrame || frame_ - b.made >= kDrawBlockPresents)
      continue;
    if (instances + b.count > kSceneDrawSlots || blocks == kMaxDrawBlocks) {
      over = true;
      continue;
    }
    const uint32_t entry[4] = {b.first, b.count, instances, 0};
    memcpy(table + 16 + 16 * size_t{blocks}, entry, 16);
    sc.gathered.push_back({b.first, b.count, instances});
    ++blocks;
    instances += b.count;
  }
  const uint32_t head[4] = {blocks, instances, 0, 0};
  memcpy(table, head, 16);
  stats_.scene_draws_over += over;
  sc.draws = instances;
  if (auto* layout = history_.Find(sc.serial)) layout->draws = instances;
  sc.total = sc.environment + instances;
  sc.filled = true;
}

// At a light draw (the sun's, stage 2; the AO texture's first reader, stage 3), in the game's lighting list, before our
// pass: the scene of the draw's view, built here (RecordScene, with the draw's own View and the environment's origin of
// the last base pass list submitted) the first time it is asked for, because everything it reads is done by then on the
// GPU: every list submitted before this one (the frame's base pass lists, environment and characters; Unreal's RHI
// thread submits them before it records the lighting) runs first on the queue. Before it, the view's characters and
// props kept at their lists' closes, in one batch (build 3 (5b)) from what those closes staged: no descriptor of the
// game's is read and no heap bound. With `bound_heap`, this list's own draws of the view so far first, staged here
// through that heap (KeepOwnDraws). Compute passes in the game's list: the caller puts the game's compute state and
// pipeline back.
bool Manager::Impl::AtLightDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                                uint64_t view_key, SceneView* scene, std::string* why, TimingKind pass,
                                ID3D12DescriptorHeap* bound_heap) {
  const auto asked = std::chrono::steady_clock::now();
  std::lock_guard lock(mutex_);
  stats_.cpu_ns[kCpuLightWait] += static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - asked).count());
  const CpuTimer cpu(&stats_.cpu_ns[kCpuLight]);
  if (readback_bytes_ == nullptr || !settings_.frame_scene || !scene_on_ || scene_instances_ == nullptr) {
    *why = "no scene every frame";
    return false;
  }
  if (view_key == 0) {
    *why = "its View could not be read";
    return false;
  }
  // The view's scene when an earlier sun's draw built it (another directional light of the view) in this list or in a
  // list already submitted (which runs before this one); else a new one.
  uint32_t region = kSceneRegions;
  for (uint32_t r = 0; r < kSceneRegions; ++r) {
    const Scene& sc = scenes_[r];
    if (sc.view_key != view_key) continue;
    const bool here = sc.record < kSlots && slots_[sc.record].use == sc.record_use &&
                      std::find(work->records.begin(), work->records.end(), sc.record) != work->records.end();
    if (here || Submitted(sc.record, sc.record_use)) region = r;
  }
  const bool built = region == kSceneRegions;
  if (built) {
    const auto waiting = stats_.sections_waiting;
    const auto no_room = stats_.draws_no_room;
    gpu_crash::Mark(list, gpu_crash::Marker::kLightOwnStage);
    {
      const CpuTimer part(&stats_.cpu_ns[kCpuLightOwn]);
      KeepOwnDraws(list, work, view_key, bound_heap);
    }
    gpu_crash::Mark(list, gpu_crash::Marker::kLightBatch);
    {
      const CpuTimer part(&stats_.cpu_ns[kCpuLightBatch]);
      RecordKeptDraws(list, work, view_key, false, &stats_.batches_sun);
      builds_.NoteLighting();
    }
    gpu_crash::Mark(list, gpu_crash::Marker::kLightScene);
    const CpuTimer scene_part(&stats_.cpu_ns[kCpuLightScene]);
    // The environment only while the game draws it (kEnvironmentPresents), placed with our copy of its origin.
    const bool known = env_base_frame_ != kNoFrame;
    const bool drawn = known && frame_ - env_base_frame_ <= kEnvironmentPresents;
    if (!known) ++stats_.scene_no_globals;
    else if (!drawn) ++stats_.scene_environment_undrawn;
    else if (!env_origin_read_) ++stats_.scene_origin_unread;
    if (known && drawn != env_drawn_) {
      env_drawn_ = drawn;
      notes_.push_back(drawn ? "Scenes: the game draws the environment again; it is back in our scenes."
                             : "Scenes: the game has drawn no environment for " +
                                   std::to_string(frame_ - env_base_frame_) +
                                   " presents; our scenes hold only characters and props until it does.");
    }
    region = RecordScene(list, work, view, drawn && !env_origin_read_ ? env_globals_ : 0,
                         drawn && env_origin_read_ ? env_origin_ : nullptr, view_key, kScene, why);
    if (region == kSceneRegions) return false;
    if (auto* layout = history_.Find(scenes_[region].serial)) {
      layout->waiting = stats_.sections_waiting - waiting;
      layout->no_room = stats_.draws_no_room - no_room;
    }
  }
  Use(list, records_, &work->records_state, ListWork::State::kReadPixel);
  Use(list, soup_uv_, &work->soup_uv, ListWork::State::kReadPixel);
  Use(list, masks_, &work->masks, ListWork::State::kReadPixel);
  Use(list, scene_instances_, &work->scene_instances, ListWork::State::kRead);  // (the search for lamps' copies)
  scene->tlas = scene_tlas_[region]->GetGPUVirtualAddress();
  scene->instances = scene_instances_->GetGPUVirtualAddress() + uint64_t{region} * scene_capacity_ * 64;
  if (places_ != nullptr && places_frame_ != kNoFrame && frame_ - places_frame_ <= kPlacesPresents) {
    Use(list, places_, &work->places, ListWork::State::kRead);
    scene->places = places_->GetGPUVirtualAddress();
  }
  scene->records = records_->GetGPUVirtualAddress();
  scene->uv_soup = soup_uv_->GetGPUVirtualAddress();
  Use(list, soup_, &work->soup, ListWork::State::kReadPixel);
  scene->soup = soup_->GetGPUVirtualAddress();
  scene->masks = masks_->GetGPUVirtualAddress();
  AlphaLimits(scene->alpha_limits);
  // Stage 4: the sections' albedo, sampled by the pass that comes with the scene's build (one a view's frame), when it
  // is the sun's or the AO's, which learns an environment mesh's colour into its albedo record too where its material
  // has no tile (learned_albedo.hlsli): our ambient light's pass (stage 5) only reads them.
  const bool ambient = pass == kGiSky;  // our ambient light's (AtGiPass)
  const bool samples = built && !ambient;
  Use(list, albedo_records_, &work->albedo_records, samples ? ListWork::State::kUav : ListWork::State::kReadPixel);
  Use(list, section_albedo_, &work->sections, ambient ? ListWork::State::kReadPixel : ListWork::State::kUav);
  scene->albedo_records = albedo_records_->GetGPUVirtualAddress();
  scene->sections = section_albedo_->GetGPUVirtualAddress();
  scene->section_slots = section_slots_;
  scene->sample_cell = samples ? survey::SectionSampleCell(section_samplings_++) : survey::kNoSampleCell;
  stats_.section_samplings += samples;
  scene->environment_instances = scenes_[region].environment;
  scene->changes = static_cast<uint32_t>(stats_.first_builds + stats_.groups_dropped);
  scene->serial = scenes_[region].serial;
  scene->frame = static_cast<uint32_t>(frame_);
  // The pass's timing (ended in AtPassDone), in a record of this list.
  if (work->records.empty()) {
    const uint32_t slot = AllocateSlot(Purpose::kScene);
    if (slot != kSlots) Track(work, slot);
  }
  work->pass_timing = work->records.empty() ? kNoWord : BeginTiming(list);
  work->pass_kind = pass;
  return true;
}

bool Manager::Impl::AtGiPass(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                             uint64_t view_key, SceneView* scene, std::string* why, ID3D12DescriptorHeap* bound_heap) {
  if (!AtLightDraw(list, work, view, view_key, scene, why, kGiSky, bound_heap)) return false;
  std::lock_guard lock(mutex_);
  // Our light reads the sections' albedo (AtLightDraw put it in the read state), the albedo tiles and the soup.
  Use(list, albedo_, &work->albedo, ListWork::State::kReadPixel);
  Use(list, soup_, &work->soup, ListWork::State::kReadPixel);
  scene->albedo_tiles = albedo_->GetGPUVirtualAddress();
  scene->albedo_tile_count = albedo_tiles_;
  scene->soup = soup_->GetGPUVirtualAddress();
  return true;
}

void Manager::Impl::NextPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind next) {
  std::lock_guard lock(mutex_);
  if (work->pass_timing == kNoWord) return;
  EndTiming(list, work, work->pass_timing, static_cast<TimingKind>(work->pass_kind));
  work->pass_timing = BeginTiming(list);
  work->pass_kind = next;
}

void Manager::Impl::BeginPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind kind) {
  std::lock_guard lock(mutex_);
  if (work->pass_timing != kNoWord) EndTiming(list, work, work->pass_timing, static_cast<TimingKind>(work->pass_kind));
  work->pass_timing = BeginTiming(list);
  work->pass_kind = kind;
}

void Manager::Impl::AtPassDone(ID3D12GraphicsCommandList* list, ListWork* work) {
  std::lock_guard lock(mutex_);
  if (work->pass_timing == kNoWord) return;
  EndTiming(list, work, work->pass_timing, static_cast<TimingKind>(work->pass_kind));
  work->pass_timing = kNoWord;
}

// ---------------------------------------------------------------------------------------------------------------
// The depth check

// At a base pass close with the scene depth: our copy of its samples, the View rows and the origin, for the check
// recorded at a present (depth_check.hlsl, Sample), traced against the scene of this dispatch's view.
void Manager::Impl::RecordSample(ID3D12GraphicsCommandList* list, ListWork* work) {
  bool any = false;
  for (auto& [fp, g] : groups_) any = any || (g.active.stage == Stage::kComplete && g.has_origin);
  if (!any) return;
  const D3D12_RESOURCE_DESC depth_desc = work->depth.depth->GetDesc();
  const uint32_t step = std::max<uint32_t>(settings_.check_step, 1);
  const uint32_t samples_x = static_cast<uint32_t>((depth_desc.Width + step - 1) / step);
  const uint32_t samples_y = (depth_desc.Height + step - 1) / step;
  const uint64_t bytes = kFrameViewBytes + uint64_t{samples_x} * samples_y * 4;
  if (bytes > check_frame_bytes_) {  // no check is in flight here (check_recorded_), so the old one is free
    compute::Release(check_frame_);
    check_frame_bytes_ = static_cast<uint32_t>((bytes + (1u << 20) - 1) & ~uint64_t{(1u << 20) - 1});
    check_frame_ = compute::MakeBuffer(device_, D3D12_HEAP_TYPE_DEFAULT, check_frame_bytes_,
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (check_frame_ != nullptr) check_frame_->SetName(L"FF7RT check frame");
    if (check_frame_ == nullptr) {
      check_frame_bytes_ = 0;
      return;
    }
  }
  const uint32_t timing = BeginTiming(list);
  // The depth's SRV in our heap (a new slot each time: an earlier sample may still be reading the last one).
  const uint32_t heap_slot = heap_next_++ % kHeapSlots;
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();
  cpu.ptr += size_t{heap_slot} * heap_increment_;
  D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart();
  gpu.ptr += uint64_t{heap_slot} * heap_increment_;
  D3D12_SHADER_RESOURCE_VIEW_DESC srv = {};
  srv.Format = work->depth.srv_format;
  srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Texture2D.MipLevels = 1;
  srv.Texture2D.PlaneSlice = 0;
  device_->CreateShaderResourceView(work->depth.depth, &srv, cpu);
  ID3D12DescriptorHeap* heaps[] = {heap_};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(check_root_);
  list->SetComputeRootDescriptorTable(0, gpu);
  list->SetComputeRootConstantBufferView(4, work->depth.view);
  list->SetComputeRootUnorderedAccessView(7, check_frame_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(8, work->depth.globals);
  uint32_t constants[15] = {0, 0xFFFFFFFFu, step, samples_x, samples_y, 0, kFrameViewBytes};
  AlphaLimits(constants + 7);
  list->SetComputeRoot32BitConstants(5, 15, constants, 0);
  list->SetPipelineState(check_sample_);
  list->Dispatch((samples_x + 7) / 8, (samples_y + 7) / 8, 1);
  EndTiming(list, work, timing, kCheck);
  pending_check_ = {.sampled = true,
                    .view_key = work->depth.view_key,
                    .sampled_frame = frame_,
                    .view_frame = work->depth.view_frame,
                    .samples_x = samples_x,
                    .samples_y = samples_y,
                    .step = step};
  work->check_sampled = true;
  check_recorded_ = true;
  check_wanted_ = false;
}

// At a present, in a command list of ours on the queue the check's sample was submitted to: the rays through the
// sampled depths (depth_check.hlsl, Check) against the scene of the sample's view, then the record's readback. That
// scene is `region` when a sun's draw built it (its list submitted to the same queue, so it is built before ours runs:
// the check measures the very TLAS the sun's pass traces); kSceneRegions when none came (the scene is off, or there was
// no sun's draw for that view), and it is then built first in this list (RecordScene, with the sample's own copy of
// the View rows and the origin), after the view's kept characters and props in a batch (build 3 (5b)).
void Manager::Impl::RecordCheckList(ID3D12CommandQueue* queue, uint32_t region, const float* to_sun) {
  const PendingCheck pc = pending_check_;
  pending_check_ = PendingCheck{};
  check_recorded_ = false;  // unless recorded below
  if (check_frame_ == nullptr || queue == nullptr) return;
  // A separate check scene has no animation clock. Never mix its static
  // fallback into a sequence measuring the lighting scene's moving caster.
  if (settings_.wind_pose && settings_.caster_image && region >= kSceneRegions) {
    ++stats_.checks_no_scene;
    return;
  }
  ID3D12GraphicsCommandList* list = OpenOwnList(&check_own_, queue);  // once the GPU is done with its last list
  if (list == nullptr) return;
  Range image;
  if (settings_.check_image && !work_alloc_.Allocate(pc.samples_x * pc.samples_y * kCheckImageBytes, &image))
    image = Range{};
  const uint32_t slot = AllocateSlot(Purpose::kCheck);
  if (slot == kSlots) {
    gpu_crash::CloseUnused(list);
    work_alloc_.FreeNow(image);
    return;
  }
  ListWork work;
  Track(&work, slot);  // first: the list's timings go into its record
  const D3D12_GPU_VIRTUAL_ADDRESS frame = check_frame_->GetGPUVirtualAddress();
  const bool own = region >= kSceneRegions;
  if (own) {
    std::string why;
    RecordKeptDraws(list, &work, pc.view_key, true, &stats_.batches_check);
    gpu_crash::Mark(list, gpu_crash::Marker::kCheckScene);
    region = RecordScene(list, &work, frame, frame + 4096, nullptr, pc.view_key, kTlas, &why);
    if (region < kSceneRegions) FillScene(region);  // our list goes below, after every list of the view so far
  }
  if (region >= kSceneRegions) {  // no scene to trace
    gpu_crash::CloseUnused(list);
    work_alloc_.FreeNow(image);
    ResetLocked(&work);
    ++stats_.checks_no_scene;
    return;
  }
  const Scene& scene = scenes_[region];
  gpu_crash::Mark(list, gpu_crash::Marker::kCloseCheck);
  const uint32_t rays = BeginTiming(list);
  Use(list, survey_, &work.survey, ListWork::State::kUav);
  Use(list, work_, &work.work, ListWork::State::kUav);
  Use(list, records_, &work.records_state, ListWork::State::kRead);
  Use(list, soup_uv_, &work.soup_uv, ListWork::State::kRead);
  Use(list, soup_, &work.soup, ListWork::State::kRead);
  Use(list, masks_, &work.masks, ListWork::State::kRead);
  list->SetComputeRootSignature(check_root_);
  list->SetComputeRootShaderResourceView(1, scene_tlas_[region]->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(9, records_->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(10, soup_uv_->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(11, masks_->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(12, soup_->GetGPUVirtualAddress());
  ID3D12DescriptorHeap* leaf_heap[] = {leaf::cache.heap.Get()};
  list->SetDescriptorHeaps(1, leaf_heap);
  list->SetComputeRootDescriptorTable(13, leaf::cache.Gpu(0));
  list->SetComputeRootDescriptorTable(14, leaf::cache.Gpu(1));
  const leaf::Options options{leaf::cache.available.load(), leaf::cutoff.load()};
  list->SetComputeRoot32BitConstants(15, 2, &options, 0);
  list->SetComputeRootUnorderedAccessView(2, survey_->GetGPUVirtualAddress());
  list->SetComputeRootUnorderedAccessView(3, work_->GetGPUVirtualAddress());
  list->SetComputeRootConstantBufferView(4, frame);
  list->SetComputeRootShaderResourceView(6, frame);
  uint32_t constants[15] = {slot * survey::kRecordStride + 64,
                            image.bytes != 0 ? image.offset : 0xFFFFFFFFu,
                            pc.step,
                            pc.samples_x,
                            pc.samples_y,
                            0xC4EC0000u | slot,
                            kFrameViewBytes};
  AlphaLimits(constants + 7);
  constants[10] = settings_.caster_image ? 1 : settings_.vegetation_image ? 2 : 0;
  // For paired checks, carry the private six-record range in the unused high bits.
  if (constants[10] == 2 && foliage_pose_) constants[10] |= (1u + foliage_[region].records.offset / 8) << 2;
  constants[11] = scene.environment;
  if (constants[10] && to_sun) memcpy(constants + 12, to_sun, 3 * sizeof(float));
  list->SetComputeRoot32BitConstants(5, 15, constants, 0);
  list->SetPipelineState(check_clear_);
  list->Dispatch(2, 1, 1);
  compute::UavBarrier(list);
  list->SetPipelineState(check_pso_);
  list->Dispatch((pc.samples_x + 7) / 8, (pc.samples_y + 7) / 8, 1);
  compute::UavBarrier(list);
  EndTiming(list, &work, rays, kCheck);
  Slot& s = slots_[slot];
  s.check_groups = scene.groups;
  s.check_instances = scene.environment;
  s.check_draw_instances = scene.draws;
  // What the scene holds, kept with the check (the scene's region and the draw ring are used again before its
  // readback): to name the instances behind a failed check (build 3 (7)).
  s.check_serial = scene.serial;
  s.check_ring.assign(scene.draws, RingInfo{});
  for (const Scene::Gathered& g : scene.gathered)
    for (uint32_t i = 0; i < g.count && g.at + i < scene.draws && g.first + i < ring_info_.size(); ++i)
      s.check_ring[g.at + i] = ring_info_[g.first + i];
  check_region_ = region;
  last_check_instances_ = scene.total;
  s.samples_x = pc.samples_x;
  s.samples_y = pc.samples_y;
  if (image.bytes != 0) {
    AddBulk(slot, Bulk::What::kImage, 0, 0, {image.offset, pc.samples_x * pc.samples_y * kCheckImageBytes});
    work_alloc_.Free(image, frame_);
  }
  // Readbacks (the timings, the records, the image, a batch's counters), then the list submitted with its records
  // (the check's, the scene's and the batch's when it made them).
  if (!SubmitOwnList(&check_own_, queue, &work)) return;
  check_recorded_ = true;
  ++(own ? stats_.checks_own_scene : stats_.checks_sun_scene);
}

void Manager::Impl::NameBefore(const CheckResult& c) {
  struct Met {
    uint32_t record = 0, before = 0, level = 0;
    std::vector<float> by;
  };
  std::unordered_map<uint32_t, Met> met;
  uint32_t before = 0;
  for (size_t i = 0; i + 3 < c.image.size();
       i += kCheckImageBytes / 4) {  // depth_check.hlsl: ours, the game's, ..., met
    const float ours = c.image[i], game = c.image[i + 1];
    const uint32_t what = static_cast<uint32_t>(c.image[i + 3] + 0.5f);
    if (!(ours > 0) || !(game > 0) || (what & 7u) < 2) continue;  // nothing, or a character
    const float by = game - ours, close = 1 + 0.0005f * game;
    if (by < -close) continue;
    Met& m = met[what >> 3];
    m.record = what >> 3;
    if (by <= close) {
      ++m.level;
    } else {
      ++m.before;
      ++before;
      m.by.push_back(by);
    }
  }
  std::vector<Met> most;
  for (auto& [record, m] : met)
    if (m.before != 0) most.push_back(std::move(m));
  std::sort(most.begin(), most.end(), [](const Met& a, const Met& b) { return a.before > b.before; });
  if (before < 100) return;
  std::string line = "Check: ours stands before the drawn surface on " + std::to_string(before) + " samples";
  for (size_t k = 0; k < most.size() && k < 5; ++k) {
    Met& m = most[k];
    std::nth_element(m.by.begin(), m.by.begin() + static_cast<ptrdiff_t>(m.by.size() / 2), m.by.end());
    char text[480];
    snprintf(text, sizeof(text), "; %u by %.0f cm (and %u level with it): mesh record %u", m.before,
             m.by[m.by.size() / 2], m.level, m.record);
    line += text;
    for (const auto& [fp, g] : groups_) {
      const Generation& a = g.active;
      const uint32_t mesh = m.record - a.records.offset / 8;  // (8 bytes a mesh)
      if (a.stage != Stage::kComplete || a.records.bytes == 0 || mesh >= g.counts[kC][3]) continue;
      size_t prefab = 0;
      while (prefab + 1 < g.prefabs.size() && mesh > g.prefabs[prefab].second) ++prefab;
      const auto ago = [&](int kind) {
        return g.found_frame[kind] == 0 ? std::string("-") : std::to_string(frame_ - g.found_frame[kind]);
      };
      snprintf(
          text, sizeof(text),
          ", mesh %u of prefab %zu of group %s (%u points, %zu prefabs, %u meshes; %u triangles in its cut), built "
          "%llu frames ago, found by the culling, LOD, meshlet, base and shadow mesh passes %s %s %s %s %s frames "
          "ago, %s",
          mesh, prefab, Hex(fp).c_str(), g.counts[kC][0], g.prefabs.size(), g.counts[kC][3],
          mesh < a.triangles.size() ? a.triangles[mesh] : 0u, static_cast<unsigned long long>(frame_ - a.since),
          ago(kC).c_str(), ago(kL).c_str(), ago(kM).c_str(), ago(kB).c_str(), ago(kS).c_str(),
          g.fit_drawn ? "drawn where ours fit" : "never drawn where ours fit");
      line += text;
      break;
    }
    for (const auto& [key, s] : sections_)
      if (s.record.bytes != 0 && s.record.offset / 8 == m.record) {
        RingInfo ring;
        ring.key = key;
        ring.triangles = s.triangles;
        ring.character = s.skinned ? 1 : 0;
        line += ", " + DescribeRing(ring);
        break;
      }
  }
  notes_.push_back(line + ".");
}

void Manager::Impl::ProcessCheck(uint32_t slot, Slot& s, const uint8_t* bytes) {
  check_recorded_ = false;
  uint32_t w[8 + 64];
  memcpy(w, bytes + 64, sizeof(w));
  if (w[0] != (0xC4EC0000u | slot)) {
    ++stats_.stale;
    return;
  }
  CheckResult c;
  c.frame = s.frame;
  c.samples = w[1];
  c.sky_both = w[2];
  c.sky_ours_hit = w[3];
  c.game_hit_ours_missed = w[4];
  c.within = w[5];
  c.farther = w[6];
  c.nearer = w[7];
  memcpy(c.bins, w + 8, sizeof(c.bins));
  memcpy(&c.alpha_out_of_range, bytes + 64 + 288, 4);  // depth_check.hlsl kAlphaOutOfRange
  memcpy(&c.behind, bytes + 64 + 292, 4);              // ... kBehindAt
  memcpy(&c.as_seen, bytes + 64 + 296, 4);             // ... kAsSeenAt
  c.samples_x = s.samples_x;
  c.samples_y = s.samples_y;
  c.groups = s.check_groups;
  c.instances = s.check_instances;
  c.draw_instances = s.check_draw_instances;
  for (const Bulk& b : s.bulk)
    if (b.what == Bulk::What::kImage) {
      c.image.resize(b.readback.bytes / 4);
      memcpy(c.image.data(), bulk_bytes_ + b.readback.offset, b.readback.bytes);
    }
  if (!c.image.empty() && !settings_.caster_image && !settings_.vegetation_image) NameBefore(c);
  ++stats_.checks;
  // The median |difference| among the hits, by bins.
  const uint32_t hits = c.within + c.farther + c.nearer;
  uint32_t seen = 0;
  int median_bin = -1;
  for (int b = 0; b < 64 && hits != 0; ++b) {
    seen += c.bins[b];
    if (seen * 2 >= hits) {
      median_bin = b;
      break;
    }
  }
  const uint32_t surface = hits + c.game_hit_ours_missed;
  const std::string median =
      median_bin < 0    ? "none"
      : median_bin == 0 ? "below 2^-23"
                        : "between 2^" + std::to_string(median_bin - 24) + " and 2^" + std::to_string(median_bin - 23);
  char line[640];
  snprintf(line, sizeof(line),
           "Check: %u groups, %u instances, %u character and prop instances; %u samples. Where the game shows sky: "
           "%u, ours hit there %u. Where it shows a surface (%u): ours within 1%% %u (%.1f%%), farther %u (%.1f%%), "
           "nearer %u (%.2f%%), no hit %u (%.1f%%); median |difference| %s.",
           c.groups, c.instances, c.draw_instances, c.samples, c.sky_both + c.sky_ours_hit, c.sky_ours_hit, surface,
           c.within, surface ? 100.0 * c.within / surface : 0.0, c.farther, surface ? 100.0 * c.farther / surface : 0.0,
           c.nearer, surface ? 100.0 * c.nearer / surface : 0.0, c.game_hit_ours_missed,
           surface ? 100.0 * c.game_hit_ours_missed / surface : 0.0, median.c_str());
  notes_.push_back(line);              // never dropped
  if (c.nearer + c.sky_ours_hit != 0)  // session 109
    notes_.push_back("Check: of the " + std::to_string(c.nearer + c.sky_ours_hit) +
                     " samples where ours is nearer or hits the sky, " + std::to_string(c.as_seen) +
                     " stay so seen as the game shows (from its near plane on; past the faces its rasterizer "
                     "culls, which " +
                     std::to_string(c.behind) +
                     " met first, past cut-out surfaces, and past the characters and props it may hide around its "
                     "camera).");
  if (c.alpha_out_of_range != 0)  // build 3 (8)
    notes_.push_back("Check: " + std::to_string(c.alpha_out_of_range) +
                     " alpha test reads would have left their buffers (a mesh record, UV or mask slot out of range); "
                     "none was made, those candidates were kept.");
  // Build 3 (7), after session 20's fault: when ours is nearer, or hits where the game shows sky, on more than
  // kCheckSuspectShare of the samples, the instances behind it (the check's suspects, a spread sample of them), named.
  uint32_t suspects = 0;
  memcpy(&suspects, bytes + 64 + kSuspectsAt, 4);
  const uint32_t kept = std::min(suspects, kSuspects);
  if (kept != 0 && c.samples != 0 && double(c.nearer + c.sky_ours_hit) > kCheckSuspectShare * c.samples) {
    ++stats_.checks_named;
    std::vector<uint32_t> indices(kept);
    memcpy(indices.data(), bytes + 64 + kSuspectsAt + 4, size_t{kept} * 4);
    std::sort(indices.begin(), indices.end());
    std::vector<std::pair<uint32_t, uint32_t>> counts;  // samples, instance
    for (size_t i = 0; i < indices.size();) {
      size_t j = i;
      while (j < indices.size() && indices[j] == indices[i]) ++j;
      counts.push_back({static_cast<uint32_t>(j - i), indices[i]});
      i = j;
    }
    std::sort(counts.rbegin(), counts.rend());
    std::string text = "Check named: ours nearer or hitting the sky on " +
                       std::to_string((100 * (c.nearer + c.sky_ours_hit) + c.samples / 2) / c.samples) +
                       "% of the samples; of " + std::to_string(kept) + " suspects (" + std::to_string(suspects) +
                       " in all):";
    for (size_t k = 0; k < counts.size() && k < 4; ++k) {
      const uint32_t index = counts[k].second;
      std::string what;
      if (index < s.check_instances) {  // the environment's: its group by the groups' first instances
        const auto* l = history_.Find(s.check_serial);
        uint32_t first = 0;
        const uint64_t fingerprint = l ? l->GroupAt(index, &first) : 0;
        what = "the environment's group " + Hex(fingerprint) + ", its instance " + std::to_string(index - first);
      } else if (index - s.check_instances < s.check_ring.size()) {
        what = DescribeRing(s.check_ring[index - s.check_instances]);
      } else {
        what = "an unfilled character and prop slot";
      }
      text += " " + std::to_string(counts[k].first) + " at instance " + std::to_string(index) + ", " + what;
      // Where and how it stands, from those of the first kPlaced suspects that met it (depth_check.hlsl).
      struct Placed {
        uint32_t instance, distance_bits, triangle, id;
        float mesh[3], world[3], camera[3], origin[3], axes[9];
      };
      static_assert(sizeof(Placed) == kPlacedBytes, "depth_check.hlsl's layout");
      // (Which suspect the GPU wrote first changes from run to run: the least of their triangles is named.)
      uint32_t met = 0, from_behind = 0, least_triangle = 0;
      float mesh_min[3] = {}, mesh_max[3] = {};
      Placed first = {};
      for (uint32_t i = 0; i < std::min(suspects, kPlaced); ++i) {
        Placed p;
        memcpy(&p, bytes + 64 + kPlacedAt + size_t{i} * kPlacedBytes, sizeof(p));
        if (p.instance != index) continue;
        if (met++ == 0) first = p;
        least_triangle = met == 1 ? p.triangle & 0x7FFFFFFFu : std::min(least_triangle, p.triangle & 0x7FFFFFFFu);
        from_behind += p.triangle >> 31;
        for (int a = 0; a < 3; ++a) {
          mesh_min[a] = met == 1 ? p.mesh[a] : std::min(mesh_min[a], p.mesh[a]);
          mesh_max[a] = met == 1 ? p.mesh[a] : std::max(mesh_max[a], p.mesh[a]);
        }
      }
      if (met != 0) {
        const auto length = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
        const float to_origin[3] = {first.origin[0] - first.camera[0], first.origin[1] - first.camera[1],
                                    first.origin[2] - first.camera[2]};
        char placed[480];
        snprintf(placed, sizeof(placed),
                 " (its ID %u; its origin at %.0f %.0f %.0f cm in the world, %.0f cm from the camera at %.0f %.0f "
                 "%.0f; its axes %.3g, %.3g and %.3g long; %u of the first %u suspects met it, %u of them a "
                 "one-sided face from behind, at mesh points from %.4g %.4g %.4g to %.4g %.4g %.4g, the least of "
                 "their triangles %u)",
                 first.id, first.origin[0], first.origin[1], first.origin[2], length(to_origin), first.camera[0],
                 first.camera[1], first.camera[2], length(first.axes), length(first.axes + 3), length(first.axes + 6),
                 met, std::min(suspects, kPlaced), from_behind, mesh_min[0], mesh_min[1], mesh_min[2], mesh_max[0],
                 mesh_max[1], mesh_max[2], least_triangle);
        text += placed;
      }
      text += ";";
    }
    notes_.push_back(text);  // never dropped
  }
  checks_.push_back(std::move(c));
}

}  // namespace ff7rt::capture
