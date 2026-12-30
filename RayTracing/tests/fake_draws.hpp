// The skinned and GPU scene draws of Kalm's base pass, or of its sun's shadow passes (tools/export_draws_reference.py),
// placed as the game had them, for the offline tests: the static vertex, index and skin data in default-heap buffers
// (COMMON between submissions) at their offsets modulo 256, the bones, Primitive and View constants and the instance
// IDs in upload buffers, BoneMatrices and the GPU scene through descriptors in a shader-visible heap.
// SPDX-License-Identifier: MIT

#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "capture/capture_manager.hpp"
#include "geometry/draw_pipelines.hpp"
#include "geometry/draws.hpp"
#include "gpu.hpp"
#include "textures.hpp"

namespace ff7rt::test {

struct FakeDraw {
  uint32_t eid = 0, kind = 0, index_count = 0, instance_count = 0, index_offset = 0;
  int32_t base_vertex = 0;
  uint32_t vertices = 0, pos_offset = 0, index_stride = 2, ib_offset = 0, skin_stride = 0, index_at = 0, weight_at = 0,
           extra_index_at = 255, extra_weight_at = 255, id_stride = 0;
  std::vector<uint8_t> pos, skin, ids, idx, prim, clip;
  std::vector<float> bones;
  bool casts = true;   // casters.txt (tools/export_casters.py): the game draws this section into its shadow maps
  bool cut = false;    // ... and cuts it out by its mask, there or (models.txt) in the base pass
  uint32_t model = 0;  // models.txt (tools/export_draw_masks.py): the shading model its pixel shader writes, 0 unsaid
  // masks.txt (tools/export_draw_masks.py): the first UV channel (uv_stride bytes a vertex) and the mask's mip.
  std::vector<uint8_t> uv, mask;
  uint32_t uv_stride = 0, mask_width = 0, mask_height = 0;
  ID3D12Resource *uv_buf = nullptr, *mask_tex = nullptr;
  D3D12_GPU_DESCRIPTOR_HANDLE mask_srv = {};
  // strands.txt (the same tool): a character's that a second texture cuts out too, that texture's mip, that of the one
  // that says where it does, and how far behind a vertex's first UVs those for it are.
  std::vector<uint8_t> atlas, where;
  uint32_t strands_at = draws::kNoStrands, atlas_width = 0, atlas_height = 0, where_width = 0, where_height = 0;
  ID3D12Resource *atlas_tex = nullptr, *where_tex = nullptr;
  D3D12_GPU_DESCRIPTOR_HANDLE atlas_srv = {}, where_srv = {};
  // A prop's, whose vertex shader fetches its UVs for itself (uv_stride 0; fetch.txt): the buffer it fetches them from
  // and its format, its LocalVF constants, and the TEXCOORD0 it wrote for each index (RenderDoc's, two floats).
  std::vector<uint8_t> fetch, factory;
  std::vector<float> texcoord;
  uint32_t fetch_format = 0;
  ID3D12Resource *fetch_buf = nullptr, *factory_buf = nullptr;
  D3D12_GPU_DESCRIPTOR_HANDLE fetch_srv = {};
  bool masked() const { return cut && mask_srv.ptr != 0 && (uv_buf != nullptr || fetch_srv.ptr != 0); }
  bool skinned() const { return kind == 1; }
  uint32_t triangles() const { return index_count / 3; }
  // identity.txt (tools/export_draws_reference.py): its Primitive buffer as the capture had it (0 for a prop) and its
  // section (the index buffer range, as the add-on names it): what a base pass draw and a shadow pass draw of the same
  // character share. 0: none in the reference.
  uint64_t primitive_id = 0, section_id = 0;
  // On the GPU.
  ID3D12Resource *pos_buf = nullptr, *idx_buf = nullptr, *skin_buf = nullptr, *bones_buf = nullptr, *prim_buf = nullptr,
                 *ids_buf = nullptr;
  bool prim_shared = false;  // prim_buf belongs to the SharedPrimitives it came from
  uint32_t idx_at = 0, pos_at = 0;
  D3D12_GPU_DESCRIPTOR_HANDLE bones_srv = {};
};

// The CPU's own reading of a draw, to compare the GPU's with.
using Vec3 = std::array<double, 3>;

template <class T>
T At(const std::vector<uint8_t>& b, size_t at) {
  T v{};
  if (at + sizeof(T) <= b.size()) memcpy(&v, b.data() + at, sizeof(T));
  return v;
}

// The section's vertex for index k in mesh space, skinned with `bones` for a character.
inline Vec3 Local(const FakeDraw& d, uint32_t k, const std::vector<float>& bones) {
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

// The section's LocalToWorld rows: a character's Primitive constants, or the GPU scene's rows of a prop's primitive.
inline std::array<double, 16> LocalToWorld(const FakeDraw& d, const std::vector<float>& scene, uint32_t instance = 0) {
  std::array<double, 16> m = {};
  if (d.skinned()) {
    for (int i = 0; i < 16; ++i) m[i] = At<float>(d.prim, 4 * size_t(i));
  } else {
    const size_t id = At<uint32_t>(d.ids, size_t{instance} * d.id_stride);
    for (int i = 0; i < 16; ++i) m[i] = 28 * 4 * id + i < scene.size() ? scene[28 * 4 * id + i] : 0;
  }
  return m;
}

// A point of the mesh in translated world.
inline Vec3 Translate(const Vec3& p, const std::array<double, 16>& m, const Vec3& pre_view) {
  Vec3 t;
  for (int c = 0; c < 3; ++c) t[c] = p[0] * m[c] + p[1] * m[4 + c] + p[2] * m[8 + c] + m[12 + c] + pre_view[c];
  return t;
}

// The Primitive buffers of the draws of several references (the base pass's and the shadow passes'), one upload buffer
// per Primitive buffer of the capture, so that draws of the same character have the same address, as in game.
struct SharedPrimitives {
  std::unordered_map<uint64_t, ID3D12Resource*> buffers;
  SharedPrimitives() = default;
  SharedPrimitives(const SharedPrimitives&) = delete;
  SharedPrimitives& operator=(const SharedPrimitives&) = delete;
  ~SharedPrimitives() {
    for (auto& [id, buffer] : buffers)
      if (buffer != nullptr) buffer->Release();
  }
};

class FakeDraws {
 public:
  std::vector<FakeDraw> draws;
  std::vector<float> view, scene;  // the View constants (4096 bytes) and the GPU scene
  ID3D12Resource* view_buf = nullptr;
  ID3D12Resource* scene_buf = nullptr;
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_GPU_DESCRIPTOR_HANDLE scene_srv = {};
  uint32_t skinned = 0;

  // `shadow`: the reference is of the shadow passes (every draw a caster, recorded as the add-on records those);
  // `shared`: the Primitive buffers shared with another reference's draws of the same characters (by identity.txt);
  // `arena`: the descriptors in that shared heap, as the game's are in its one online heap (else a heap of their own).
  bool Load(Gpu& gpu, const std::filesystem::path& root, std::string* error, SharedPrimitives* shared = nullptr,
            bool shadow = false, DescriptorArena* arena = nullptr) {
    shadow_ = shadow;
    std::ifstream manifest(root / "manifest.txt");
    FakeDraw d;
    while (manifest >> d.eid >> d.kind >> d.index_count >> d.instance_count >> d.index_offset >> d.base_vertex >>
           d.vertices >> d.pos_offset >> d.index_stride >> d.ib_offset >> d.skin_stride >> d.index_at >> d.weight_at >>
           d.extra_index_at >> d.extra_weight_at >> d.id_stride)
      draws.push_back(d);
    // Each draw's Primitive buffer and section as the capture had them, when the reference has the list.
    std::ifstream identity(root / "identity.txt");
    uint64_t id_eid = 0, prim_resource = 0, prim_offset = 0, ib_resource = 0, ib_first = 0, ib_count = 0;
    while (identity >> id_eid >> prim_resource >> prim_offset >> ib_resource >> ib_first >> ib_count)
      for (FakeDraw& f : draws)
        if (f.eid == id_eid) {
          f.primitive_id = prim_resource != 0 ? (prim_resource << 40) ^ prim_offset : 0;
          f.section_id = (((ib_resource * 0x9E3779B97F4A7C15ull) ^ ib_first) * 0xBF58476D1CE4E5B9ull) ^ ib_count;
        }
    // Which cast shadows in the game, when the reference has the list (tools/export_casters.py).
    std::ifstream casters(root / "casters.txt");
    uint32_t eid = 0, casts = 0, cut = 0;
    while (casters >> eid >> casts >> cut)
      for (FakeDraw& f : draws)
        if (f.eid == eid) f.casts = casts != 0, f.cut = cut != 0;
    // What the base pass's pixel shaders do with a mask: the shading model they write, and whether they throw away.
    std::ifstream models(root / "models.txt");
    for (uint32_t model = 0, discards = 0; models >> eid >> model >> discards;)
      for (FakeDraw& f : draws)
        if (f.eid == eid) f.model = model, f.cut = f.cut || discards != 0;
    // The masked ones' UVs and masks.
    std::ifstream masks(root / "masks.txt"), fetches(root / "fetch.txt");
    std::map<uint32_t, uint32_t> fetch_formats;
    for (uint32_t format = 0; fetches >> eid >> format;) fetch_formats[eid] = format;
    uint32_t uv_stride = 0, width = 0, height = 0, mip = 0, width0 = 0, height0 = 0;
    uint32_t mask_descriptors = 0;
    while (masks >> eid >> uv_stride >> width >> height >> mip >> width0 >> height0)
      for (FakeDraw& f : draws)
        if (f.eid == eid && f.cut) {
          const auto file = [&](const char* name) { return root / ("d" + std::to_string(eid) + "_" + name + ".bin"); };
          f.mask = ReadFile(file("mask"));
          f.uv_stride = uv_stride;
          f.mask_width = width;
          f.mask_height = height;
          if (uv_stride != 0) {
            f.uv = ReadFile(file("uv"));
          } else {
            f.fetch = ReadFile(file("fetch"));
            f.factory = ReadFile(file("factory"));
            f.texcoord = ReadArray<float>(file("texcoord"));
            f.fetch_format = fetch_formats[eid];
          }
          mask_descriptors += !f.mask.empty() && !f.uv.empty() ? 1 : !f.mask.empty() && !f.fetch.empty() ? 2 : 0;
        }
    std::ifstream strands(root / "strands.txt");
    uint32_t at = 0, atlas_width = 0, atlas_height = 0;
    while (strands >> eid >> at >> width >> height >> atlas_width >> atlas_height)
      for (FakeDraw& f : draws)
        if (f.eid == eid && f.cut && !f.uv.empty()) {
          f.where = ReadFile(root / ("d" + std::to_string(eid) + "_where.bin"));
          f.atlas = ReadFile(root / ("d" + std::to_string(eid) + "_strands.bin"));
          f.strands_at = at;
          f.where_width = width;
          f.where_height = height;
          f.atlas_width = atlas_width;
          f.atlas_height = atlas_height;
          mask_descriptors += 2;
        }
    view = ReadArray<float>(root / "view.bin");
    scene = ReadArray<float>(root / "scene.bin");
    // (A reference of characters alone has no GPU scene.)
    if (scene.empty() && std::all_of(draws.begin(), draws.end(), [](const FakeDraw& f) { return f.skinned(); }))
      scene.assign(size_t{28} * 4, 0.0f);
    if (draws.empty() || view.size() < 1024 || scene.empty()) {
      *error = "no draws reference in " + root.string();
      return false;
    }
    for (FakeDraw& f : draws) {
      const auto file = [&](const char* name) { return root / ("d" + std::to_string(f.eid) + "_" + name + ".bin"); };
      f.pos = ReadFile(file("pos"));
      f.idx = ReadFile(file("idx"));
      f.clip = ReadFile(file("clip"));
      if (f.skinned()) {
        f.skin = ReadFile(file("skin"));
        f.bones = ReadArray<float>(file("bones"));
        f.prim = ReadFile(file("prim"));
        ++skinned;
      } else {
        f.ids = ReadFile(file("ids"));
      }
    }
    const uint32_t descriptors = skinned + 1 + mask_descriptors;
    increment_ = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (arena != nullptr) {
      if (!arena->Take(descriptors, &next_)) {
        *error = "no room for " + std::to_string(descriptors) + " descriptors in the shared heap";
        return false;
      }
      heap = arena->heap;
      owns_heap_ = false;
    } else {
      const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, descriptors,
                                                    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
      if (FAILED(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)))) {
        *error = "no descriptor heap";
        return false;
      }
    }
    view_buf = gpu.Upload(ReadFile(root / "view.bin"));
    scene_buf = gpu.Default(scene.data(), scene.size() * 4);
    scene_srv = Srv(gpu, scene_buf, DXGI_FORMAT_UNKNOWN, static_cast<uint32_t>(scene.size() / 4), 16);
    for (FakeDraw& f : draws) {
      f.pos_at = f.pos_offset % 256;
      f.pos_buf = gpu.Default(f.pos.data(), f.pos.size(), f.pos_at);
      f.idx_at = (f.ib_offset + f.index_offset * f.index_stride) % 256;
      f.idx_buf = gpu.Default(f.idx.data(), f.idx.size(), f.idx_at);
      if (f.skinned()) {
        f.skin_buf = gpu.Default(f.skin.data(), f.skin.size());
        f.bones_buf = gpu.Upload(f.bones);
        f.bones_srv =
            Srv(gpu, f.bones_buf, DXGI_FORMAT_R32G32B32A32_FLOAT, static_cast<uint32_t>(f.bones.size() / 4), 0);
        if (shared != nullptr && f.primitive_id != 0) {  // one buffer per Primitive buffer of the capture
          ID3D12Resource*& buffer = shared->buffers[f.primitive_id];
          if (buffer == nullptr) buffer = gpu.Upload(f.prim);
          f.prim_buf = buffer;
          f.prim_shared = true;
        } else {
          f.prim_buf = gpu.Upload(f.prim);
        }
      } else {
        f.ids_buf = gpu.Upload(f.ids);
      }
      if (f.cut && !(f.uv.empty() && f.fetch.empty()) && !f.mask.empty()) {
        if (!f.uv.empty()) {
          f.uv_buf = gpu.Default(f.uv.data(), f.uv.size());
        } else {
          f.fetch_buf = gpu.Default(f.fetch.data(), f.fetch.size());
          f.factory_buf = gpu.Upload(f.factory);
          f.fetch_srv = FetchSrv(gpu, f);
        }
        f.mask_tex = Bc4Texture(gpu, f.mask, f.mask_width, f.mask_height);
        if (f.mask_tex != nullptr) f.mask_srv = TextureSrv(gpu, f.mask_tex);
        if (f.strands_at != draws::kNoStrands) {
          f.where_tex = Bc4Texture(gpu, f.where, f.where_width, f.where_height);
          f.atlas_tex = Bc4Texture(gpu, f.atlas, f.atlas_width, f.atlas_height);
          if (f.where_tex != nullptr) f.where_srv = TextureSrv(gpu, f.where_tex);
          if (f.atlas_tex != nullptr) f.atlas_srv = TextureSrv(gpu, f.atlas_tex);
        }
      }
    }
    return true;
  }

  // The section's geometry as the add-on hands it over: every size the bytes readable from its address.
  draws::Geometry Geometry(const FakeDraw& f) const {
    draws::Geometry g;
    const uint32_t aligned = f.idx_at & ~3u;
    g.indices = f.idx_buf->GetGPUVirtualAddress() + aligned;
    g.index_byte_offset = f.idx_at - aligned;
    g.index_bytes = static_cast<uint32_t>(f.idx_buf->GetDesc().Width) - aligned;
    g.index_count = f.index_count;
    g.index_size = f.index_stride;
    g.base_vertex = f.base_vertex;
    g.positions = f.pos_buf->GetGPUVirtualAddress() + f.pos_at;
    g.vertex_count = f.vertices;
    if (f.skinned()) {
      g.skin = f.skin_buf->GetGPUVirtualAddress();
      g.skin_stride = f.skin_stride;
      g.skin_bytes = static_cast<uint32_t>(f.skin.size());
      g.index_at = f.index_at;
      g.weight_at = f.weight_at;
      g.extra_index_at = f.extra_index_at;
      g.extra_weight_at = f.extra_weight_at;
      g.bones = f.bones_srv;
    }
    return g;
  }

  // The name the add-on gives a section across frames (DrawRecord::section): its index buffer range, as the capture had
  // it (identity.txt; the same for every draw of the same mesh section, as in game); without the list, one per draw.
  static uint64_t Section(const FakeDraw& f) {
    return f.section_id != 0 ? f.section_id : 0x5EC7000000000000ull | f.eid;
  }

  // Another shader-visible heap holding the same descriptors (the bones', the GPU scene's, the masks' and the props'
  // UVs'), as the game draws with descriptors in several heaps (docs/recon.md, "Session 18"): Record(f, k) hands out
  // heap k's, HeapAt(k) is the heap. Heap 0 is Load's. Its index, or -1.
  int AddHeap(Gpu& gpu, std::string* error) {
    uint32_t descriptors = 1;
    for (const FakeDraw& f : draws)
      descriptors += (f.bones_buf != nullptr) + (f.mask_tex != nullptr) + (f.fetch_buf != nullptr) +
                     (f.where_tex != nullptr) + (f.atlas_tex != nullptr);
    HeapCopy c;
    const D3D12_DESCRIPTOR_HEAP_DESC desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, descriptors,
                                             D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(gpu.device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&c.heap)))) {
      *error = "no descriptor heap";
      return -1;
    }
    ID3D12DescriptorHeap* const own = heap;
    const uint32_t own_next = next_;
    heap = c.heap;
    next_ = 0;
    c.scene = Srv(gpu, scene_buf, DXGI_FORMAT_UNKNOWN, static_cast<uint32_t>(scene.size() / 4), 16);
    for (const FakeDraw& f : draws) {
      c.bones.push_back(f.bones_buf != nullptr ? Srv(gpu, f.bones_buf, DXGI_FORMAT_R32G32B32A32_FLOAT,
                                                     static_cast<uint32_t>(f.bones.size() / 4), 0)
                                               : D3D12_GPU_DESCRIPTOR_HANDLE{});
      c.masks.push_back(f.mask_tex != nullptr ? TextureSrv(gpu, f.mask_tex) : D3D12_GPU_DESCRIPTOR_HANDLE{});
      c.fetches.push_back(f.fetch_buf != nullptr ? FetchSrv(gpu, f) : D3D12_GPU_DESCRIPTOR_HANDLE{});
      c.wheres.push_back(f.where_tex != nullptr ? TextureSrv(gpu, f.where_tex) : D3D12_GPU_DESCRIPTOR_HANDLE{});
      c.atlases.push_back(f.atlas_tex != nullptr ? TextureSrv(gpu, f.atlas_tex) : D3D12_GPU_DESCRIPTOR_HANDLE{});
    }
    heap = own;
    next_ = own_next;
    extra_heaps_.push_back(std::move(c));
    return static_cast<int>(extra_heaps_.size());
  }
  ID3D12DescriptorHeap* HeapAt(int k) const { return k <= 0 ? heap : extra_heaps_[k - 1].heap; }

  // The draw as the add-on records it at the draw, its descriptors in heap `k` (AddHeap).
  capture::DrawRecord Record(const FakeDraw& f, int k) const {
    capture::DrawRecord r = Record(f);
    if (k <= 0) return r;
    const HeapCopy& c = extra_heaps_[k - 1];
    const size_t i = static_cast<size_t>(&f - draws.data());
    r.heap = c.heap;
    if (f.skinned()) r.geometry.bones = c.bones[i];
    else r.scene = c.scene;
    if (r.masked) r.mask = c.masks[i];
    if (r.masked && !f.skinned()) r.uv_fetch.buffer = c.fetches[i];
    if (r.strands.there()) r.strands = {c.atlases[i], c.wheres[i], r.strands.at};
    return r;
  }

  // The draw as the add-on records it at the draw.
  capture::DrawRecord Record(const FakeDraw& f) const {
    capture::DrawRecord r;
    r.skinned = f.skinned();
    r.geometry = Geometry(f);
    r.view = view_buf->GetGPUVirtualAddress();
    if (f.skinned()) {
      r.primitive = f.prim_buf->GetGPUVirtualAddress();
      if (move_primitives_ && pool_index_.count(f.prim_buf) != 0)  // this frame's pool buffer holding its data
        r.primitive = pool_[(pool_index_.at(f.prim_buf) + pool_phase_) % pool_.size()]->GetGPUVirtualAddress();
    } else {
      r.ids = f.ids_buf->GetGPUVirtualAddress();
      r.id_stride = f.id_stride;
      r.id_bytes = static_cast<uint32_t>(f.ids.size());
      r.instance_count = f.instance_count;
      r.scene = scene_srv;
    }
    r.heap = heap;
    r.shadow = shadow_;
    r.casts = shadow_ || f.casts;
    r.section = Section(f);
    r.one_sided = !shadow_ && !f.masked();  // (the captures do not say)
    if (f.skinned() && f.model != 0) {
      using Cut = capture::DrawRecord::Cut;
      r.cut = f.model == DrawLayout::kHairModel ? Cut::kHair : Cut::kOther;
      r.body = IsBodyModel(f.model) || f.strands_at != draws::kNoStrands;
    }
    if (f.masked()) {
      r.masked = true;
      r.mask = f.mask_srv;
      r.mask_view = reinterpret_cast<uint64_t>(f.mask_tex);  // unchanged when copied to another heap
      if (f.uv_buf != nullptr) {
        r.geometry.uvs = f.uv_buf->GetGPUVirtualAddress();
        r.geometry.uv_stride = f.uv_stride;
        r.geometry.uv_bytes = static_cast<uint32_t>(f.uv.size());
        r.strands = {f.atlas_srv, f.where_srv, f.strands_at};
      } else {
        r.uv_fetch = {f.fetch_srv, f.factory_buf->GetGPUVirtualAddress()};
      }
    }
    return r;
  }

  // The character and prop instances a batch makes of these draws in lists (first draw and count, in the batch's
  // order), with the non-casters (a check's frame), with the skinned ones alone (build 42: wanted every frame), or
  // with none. All source lists here have submitted to the same queue. A character's casting sections
  // share one instance per Primitive even when the worker split or descriptor heap changes.
  uint32_t BatchInstances(const std::vector<std::pair<size_t, size_t>>& lists, bool noncasters,
                          bool skinned_noncasters = false) const {
    std::set<uint64_t> characters;
    std::set<std::pair<uint64_t, uint64_t>> taken;
    uint32_t n = 0;
    for (size_t l = 0; l < lists.size(); ++l)
      for (size_t i = lists[l].first; i < draws.size() && i < lists[l].first + lists[l].second; ++i) {
        const capture::DrawRecord d = Record(draws[i]);
        if (!d.casts && !noncasters && !(skinned_noncasters && d.skinned)) continue;
        if (!d.skinned) {
          n += draws[i].instance_count;
          continue;
        }
        if (d.primitive != 0 && !taken.insert({d.primitive, d.section}).second) continue;
        if (d.primitive != 0 && d.casts && !characters.insert(d.primitive).second) continue;
        ++n;
      }
    return n;
  }
  // The same for every draw in one list.
  uint32_t BatchInstances(bool noncasters) const { return BatchInstances({{0, draws.size()}}, noncasters); }

  // Build 3 (5d), after session 24: the game gives a character's draws a Primitive buffer at another address every
  // frame, from a uniform buffer of the frame's, so an address is another character's the next frame. With `on`, the
  // characters' Primitive data goes into a pool of buffers, one a Primitive buffer, each frame (NextPrimitives) into
  // the next one round, and Record names the pool buffer that holds the draw's this frame; off, the buffers as loaded.
  bool MovePrimitives(Gpu& gpu, bool on) {
    move_primitives_ = on;
    if (!on) return true;
    if (pool_.empty()) {
      size_t bytes = 0;
      for (const FakeDraw& f : draws) {
        if (!f.skinned() || f.prim_buf == nullptr || pool_index_.count(f.prim_buf) != 0) continue;
        pool_index_[f.prim_buf] = pool_data_.size();
        pool_data_.push_back(&f.prim);
        bytes = std::max(bytes, f.prim.size());
      }
      const std::vector<uint8_t> zeros(bytes, 0);
      for (size_t i = 0; i < pool_data_.size(); ++i) pool_.push_back(gpu.Upload(zeros));
    }
    pool_phase_ = 0;
    return FillPool();
  }
  bool NextPrimitives() {
    ++pool_phase_;
    return FillPool();
  }

  ~FakeDraws() {
    for (ID3D12Resource* r : pool_)
      if (r != nullptr) r->Release();
    for (FakeDraw& f : draws)
      for (ID3D12Resource* r : {f.pos_buf, f.idx_buf, f.skin_buf, f.bones_buf, f.prim_shared ? nullptr : f.prim_buf,
                                f.ids_buf, f.uv_buf, f.mask_tex, f.where_tex, f.atlas_tex, f.fetch_buf, f.factory_buf})
        if (r != nullptr) r->Release();
    for (ID3D12Resource* r : {view_buf, scene_buf})
      if (r != nullptr) r->Release();
    if (heap != nullptr && owns_heap_) heap->Release();
    for (HeapCopy& c : extra_heaps_)
      if (c.heap != nullptr) c.heap->Release();
  }

 private:
  // MovePrimitives: the pool, each Primitive buffer's place in it and data, and the frame's turn.
  bool move_primitives_ = false;
  std::vector<ID3D12Resource*> pool_;
  std::unordered_map<ID3D12Resource*, size_t> pool_index_;
  std::vector<const std::vector<uint8_t>*> pool_data_;
  size_t pool_phase_ = 0;
  // Primitive buffer i's data into pool buffer (i + phase) % size (the GPU idle: between frames).
  bool FillPool() {
    for (size_t i = 0; i < pool_data_.size(); ++i) {
      ID3D12Resource* buffer = pool_[(i + pool_phase_) % pool_.size()];
      void* mapped = nullptr;
      if (FAILED(buffer->Map(0, nullptr, &mapped))) return false;
      memcpy(mapped, pool_data_[i]->data(), pool_data_[i]->size());
      buffer->Unmap(0, nullptr);
    }
    return true;
  }
  struct HeapCopy {
    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
    std::vector<D3D12_GPU_DESCRIPTOR_HANDLE> bones, masks, fetches, wheres, atlases;  // per draw (0: it has none)
  };
  std::vector<HeapCopy> extra_heaps_;
  // A texture's SRV (every mip) in the next free slot of the heap.
  D3D12_GPU_DESCRIPTOR_HANDLE TextureSrv(Gpu& gpu, ID3D12Resource* texture) {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{next_} * increment_;
    gpu.device->CreateShaderResourceView(texture, nullptr, cpu);
    D3D12_GPU_DESCRIPTOR_HANDLE handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += uint64_t{next_++} * increment_;
    return handle;
  }

  // A prop's UV buffer as the game's typed view of it.
  D3D12_GPU_DESCRIPTOR_HANDLE FetchSrv(Gpu& gpu, const FakeDraw& f) {
    const DXGI_FORMAT format = static_cast<DXGI_FORMAT>(f.fetch_format);
    return Srv(gpu, f.fetch_buf, format,
               static_cast<uint32_t>(f.fetch.size() / (format == DXGI_FORMAT_R16G16_FLOAT ? 4 : 8)), 0);
  }

  D3D12_GPU_DESCRIPTOR_HANDLE Srv(Gpu& gpu, ID3D12Resource* buffer, DXGI_FORMAT format, uint32_t elements,
                                  uint32_t stride) {
    D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
    desc.Format = format;
    desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    desc.Buffer.NumElements = elements;
    desc.Buffer.StructureByteStride = stride;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{next_} * increment_;
    gpu.device->CreateShaderResourceView(buffer, &desc, cpu);
    D3D12_GPU_DESCRIPTOR_HANDLE handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += uint64_t{next_++} * increment_;
    return handle;
  }
  UINT increment_ = 0;
  uint32_t next_ = 0;
  bool owns_heap_ = true;
  bool shadow_ = false;  // the shadow passes' draws (Load)
};

}  // namespace ff7rt::test
