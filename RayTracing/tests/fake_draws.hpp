// The skinned and GPU scene draws of Kalm's base pass (tools/export_draws_reference.py) placed as the game had them,
// for the offline tests: the static vertex, index and skin data in default-heap buffers (COMMON between submissions)
// at their offsets modulo 256, the bones, Primitive and View constants and the instance IDs in upload buffers,
// BoneMatrices and the GPU scene through descriptors in a shader-visible heap.
// SPDX-License-Identifier: MIT

#pragma once

#include <fstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "draws.hpp"
#include "gpu.hpp"
#include "textures.hpp"

namespace ff7rt::test {

struct FakeDraw {
  uint32_t eid = 0, kind = 0, index_count = 0, instance_count = 0, index_offset = 0;
  int32_t base_vertex = 0;
  uint32_t vertices = 0, pos_offset = 0, index_stride = 2, ib_offset = 0, skin_stride = 0, index_at = 0,
           weight_at = 0, extra_index_at = 255, extra_weight_at = 255, id_stride = 0;
  std::vector<uint8_t> pos, skin, ids, idx, prim, clip;
  std::vector<float> bones;
  bool casts = true;  // casters.txt (tools/export_casters.py): the game draws this section into its shadow maps
  bool cut = false;   // ... and cuts it out by its mask there
  // masks.txt (tools/export_draw_masks.py): the first UV channel (uv_stride bytes a vertex) and the mask's mip.
  std::vector<uint8_t> uv, mask;
  uint32_t uv_stride = 0, mask_width = 0, mask_height = 0;
  ID3D12Resource *uv_buf = nullptr, *mask_tex = nullptr;
  D3D12_GPU_DESCRIPTOR_HANDLE mask_srv = {};
  bool masked() const { return cut && mask_srv.ptr != 0 && uv_buf != nullptr; }
  bool skinned() const { return kind == 1; }
  uint32_t triangles() const { return index_count / 3; }
  // On the GPU.
  ID3D12Resource *pos_buf = nullptr, *idx_buf = nullptr, *skin_buf = nullptr, *bones_buf = nullptr,
                 *prim_buf = nullptr, *ids_buf = nullptr;
  uint32_t idx_at = 0, pos_at = 0;
  D3D12_GPU_DESCRIPTOR_HANDLE bones_srv = {};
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

  bool Load(Gpu& gpu, const std::filesystem::path& root, std::string* error) {
    std::ifstream manifest(root / "manifest.txt");
    FakeDraw d;
    while (manifest >> d.eid >> d.kind >> d.index_count >> d.instance_count >> d.index_offset >> d.base_vertex >>
           d.vertices >> d.pos_offset >> d.index_stride >> d.ib_offset >> d.skin_stride >> d.index_at >>
           d.weight_at >> d.extra_index_at >> d.extra_weight_at >> d.id_stride)
      draws.push_back(d);
    // Which cast shadows in the game, when the reference has the list (tools/export_casters.py).
    std::ifstream casters(root / "casters.txt");
    uint32_t eid = 0, casts = 0, cut = 0;
    while (casters >> eid >> casts >> cut)
      for (FakeDraw& f : draws)
        if (f.eid == eid) f.casts = casts != 0, f.cut = cut != 0;
    // The masked ones' UVs and masks.
    std::ifstream masks(root / "masks.txt");
    uint32_t uv_stride = 0, width = 0, height = 0, mip = 0, width0 = 0, height0 = 0;
    uint32_t mask_count = 0;
    while (masks >> eid >> uv_stride >> width >> height >> mip >> width0 >> height0)
      for (FakeDraw& f : draws)
        if (f.eid == eid && f.cut) {
          f.uv = ReadFile(root / ("d" + std::to_string(eid) + "_uv.bin"));
          f.mask = ReadFile(root / ("d" + std::to_string(eid) + "_mask.bin"));
          f.uv_stride = uv_stride;
          f.mask_width = width;
          f.mask_height = height;
          mask_count += !f.uv.empty() && !f.mask.empty();
        }
    view = ReadArray<float>(root / "view.bin");
    scene = ReadArray<float>(root / "scene.bin");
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
    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, skinned + 1 + mask_count,
                                                  D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(gpu.device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)))) {
      *error = "no descriptor heap";
      return false;
    }
    increment_ = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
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
        f.bones_srv = Srv(gpu, f.bones_buf, DXGI_FORMAT_R32G32B32A32_FLOAT, static_cast<uint32_t>(f.bones.size() / 4), 0);
        f.prim_buf = gpu.Upload(f.prim);
      } else {
        f.ids_buf = gpu.Upload(f.ids);
      }
      if (f.cut && !f.uv.empty() && !f.mask.empty()) {
        f.uv_buf = gpu.Default(f.uv.data(), f.uv.size());
        f.mask_tex = Bc4Texture(gpu, f.mask, f.mask_width, f.mask_height);
        if (f.mask_tex != nullptr) f.mask_srv = TextureSrv(gpu, f.mask_tex);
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

  // The name the add-on gives a section across frames (DrawRecord::section): here one per draw.
  static uint64_t Section(const FakeDraw& f) { return 0x5EC7000000000000ull | f.eid; }

  // The draw as the add-on records it at the draw.
  capture::DrawRecord Record(const FakeDraw& f) const {
    capture::DrawRecord r;
    r.skinned = f.skinned();
    r.geometry = Geometry(f);
    r.view = view_buf->GetGPUVirtualAddress();
    if (f.skinned()) {
      r.primitive = f.prim_buf->GetGPUVirtualAddress();
    } else {
      r.ids = f.ids_buf->GetGPUVirtualAddress();
      r.id_stride = f.id_stride;
      r.id_bytes = static_cast<uint32_t>(f.ids.size());
      r.instance_count = f.instance_count;
      r.scene = scene_srv;
    }
    r.heap = heap;
    r.casts = f.casts;
    r.section = Section(f);
    if (f.masked()) {
      r.masked = true;
      r.mask = f.mask_srv;
      r.geometry.uvs = f.uv_buf->GetGPUVirtualAddress();
      r.geometry.uv_stride = f.uv_stride;
      r.geometry.uv_bytes = static_cast<uint32_t>(f.uv.size());
    }
    return r;
  }

  ~FakeDraws() {
    for (FakeDraw& f : draws)
      for (ID3D12Resource* r : {f.pos_buf, f.idx_buf, f.skin_buf, f.bones_buf, f.prim_buf, f.ids_buf, f.uv_buf,
                                f.mask_tex})
        if (r != nullptr) r->Release();
    for (ID3D12Resource* r : {view_buf, scene_buf})
      if (r != nullptr) r->Release();
    if (heap != nullptr) heap->Release();
  }

 private:
  // A texture's SRV (every mip) in the next free slot of the heap.
  D3D12_GPU_DESCRIPTOR_HANDLE TextureSrv(Gpu& gpu, ID3D12Resource* texture) {
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    cpu.ptr += size_t{next_} * increment_;
    gpu.device->CreateShaderResourceView(texture, nullptr, cpu);
    D3D12_GPU_DESCRIPTOR_HANDLE handle = heap->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += uint64_t{next_++} * increment_;
    return handle;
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
};

}  // namespace ff7rt::test
