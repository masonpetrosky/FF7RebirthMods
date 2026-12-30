// A compute dispatch of the game run offline (stage 5, docs/plan.md "Step 1, our diffuse through the composite"), from
// tools/export_dispatch_reference.py's manifest of a tools/rdc_meshdispatch.py dump (RDC_SAVETEX, RDC_SAVEBUF): the
// game's shader container with the game's root signature as RenderDoc recorded it, every texture and buffer the
// dispatch read at the table slot the game put it in (every other slot a null descriptor of the table's kind), its
// root constant buffers and samplers, and the UAVs it writes set back to their contents before the dispatch at every
// run. A shader of ours in place of the game's (a patched copy) runs on exactly the same inputs, and a pass of ours can
// run after the game's dispatch in the same list on the same descriptors (SlotHandle), as the add-on runs its passes.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "textures.hpp"

namespace ff7rt::test {

// Bytes a texel of the uncompressed formats the game's screen passes use (0: not one of them).
inline uint32_t TexelBytes(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
      return 16;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R32G32_UINT:
      return 8;
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_R16G16_UNORM:
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R16G16_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R11G11B10_FLOAT:
      return 4;
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
      return 2;
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_TYPELESS:
      return 1;
    default:
      return 0;
  }
}

class DispatchHarness {
 public:
  DispatchHarness() = default;
  DispatchHarness(const DispatchHarness&) = delete;
  DispatchHarness& operator=(const DispatchHarness&) = delete;
  ~DispatchHarness() {
    for (auto& [id, t] : textures_) compute::Release(t.resource);
    for (auto& [file, b] : buffers_) compute::Release(b);
    for (Cbv& c : cbvs_) compute::Release(c.buffer);
    compute::Release(heap_);
    compute::Release(samplers_);
    for (auto& u : uavs_) compute::Release(u.reset.upload);
    compute::Release(pipeline_);
    compute::Release(root_);
  }

  // `filled`: every slot the dispatch did not read holds the table's first view instead of a null descriptor, so a run
  // that reads such a slot gives another answer than a run with them null (the dump's completeness, tests/composite).
  // `unbounded`: how many slots an unbounded table has at the least (those the dispatch did not read hold null
  // descriptors), for a pass of ours that reads more of one than the game's dispatch did.
  bool Load(Gpu& gpu, const std::filesystem::path& manifest, std::string* error, bool filled = false,
            uint32_t unbounded = 1) {
    gpu_ = &gpu;
    filled_ = filled;
    unbounded_ = unbounded;
    std::ifstream in(manifest);
    if (!in) return Fail(error, "no manifest " + manifest.string());
    const std::filesystem::path folder = manifest.parent_path();
    std::string line;
    while (std::getline(in, line)) {
      std::istringstream s(line);
      std::string word;
      s >> word;
      if (word == "shader") {
        std::string file;
        s >> file;
        shader_ = ReadFile(file);
      } else if (word == "dispatch") {
        s >> groups_[0] >> groups_[1] >> groups_[2];
      } else if (word == "table") {
        Range r;
        s >> r.param >> r.kind >> r.base >> r.count >> r.space;
        ranges_.push_back(r);
      } else if (word == "cbv") {
        Cbv c;
        std::string file;
        s >> c.param >> c.reg >> c.space >> file;
        std::vector<uint8_t> bytes = ReadFile(file);
        bytes.resize((bytes.size() + 255) & ~size_t{255});
        c.buffer = gpu.Upload(bytes);
        cbvs_.push_back(c);
      } else if (word == "texture") {
        Texture t;
        uint32_t id = 0, format = 0, depth = 0;
        s >> id >> format >> t.width >> t.height >> t.slices >> t.mips >> depth;
        t.format = static_cast<DXGI_FORMAT>(format);
        t.depth = depth != 0;
        textures_[id] = t;
      } else if (word == "srv") {
        Srv v;
        std::string what;
        s >> v.param >> v.slot >> what;
        v.texture = what == "texture";
        uint32_t format = 0;
        if (v.texture) s >> v.id >> format >> v.dim >> v.first_mip >> v.mips >> v.first_slice >> v.slices;
        else s >> v.file >> format >> v.stride >> v.first >> v.count;
        v.format = static_cast<DXGI_FORMAT>(format);
        srvs_.push_back(v);
      } else if (word == "uav") {
        Uav u;
        std::string what, before, after;
        uint32_t format = 0;
        s >> u.param >> u.slot >> what >> u.id >> format >> before >> after;
        u.format = static_cast<DXGI_FORMAT>(format);
        u.before = ReadFile(before);
        u.after = ReadFile(after);
        uavs_.push_back(std::move(u));
      } else if (word == "sampler") {
        Sampler m;
        s >> m.param >> m.slot >> m.desc_filter >> m.u >> m.v >> m.w >> m.anisotropy >> m.min_lod >> m.max_lod >>
            m.bias;
        samplers_lines_.push_back(m);
      } else if (word == "declared") {
        Declared d;
        uint32_t array = 0;
        s >> d.param >> d.slot >> d.kind >> array;
        d.array = array != 0;
        declared_.push_back(d);
      }
    }
    if (shader_.empty() || groups_[0] == 0 || uavs_.empty()) return Fail(error, "an incomplete manifest");
    for (const Uav& u : uavs_)
      if (u.before.empty() || textures_.count(u.id) == 0) return Fail(error, "a UAV's texture or contents missing");
    // The textures, from the dumped subresources; the UAVs' from their contents before the dispatch.
    for (auto& [id, t] : textures_) {
      std::vector<std::vector<uint8_t>> subresources;
      const Uav* const uav = UavOf(id);
      for (uint32_t sl = 0; sl < t.slices; ++sl)
        for (uint32_t m = 0; m < t.mips; ++m) {
          std::vector<uint8_t> bytes = uav != nullptr
                                           ? uav->before
                                           : ReadFile(folder / ("tex" + std::to_string(id) + "_s" + std::to_string(sl) +
                                                                "_m" + std::to_string(m) + ".bin"));
          if (t.depth) {  // D32S8 as RenderDoc saves it, 8 bytes a texel: its depth as R32_FLOAT
            std::vector<uint8_t> plane(size_t{t.width} * t.height * 4);
            for (size_t i = 0; i < size_t{t.width} * t.height && i * 8 + 4 <= bytes.size(); ++i)
              memcpy(plane.data() + i * 4, bytes.data() + i * 8, 4);
            bytes = std::move(plane);
          }
          subresources.push_back(std::move(bytes));
        }
      t.resource = UploadTextureArray(
          gpu, t.format, t.width, t.height, t.slices, t.mips, subresources,
          uav != nullptr ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE,
          uav != nullptr ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      if (t.resource == nullptr) return Fail(error, "texture " + std::to_string(id) + " not made");
      // Named as dumped, so that a GPU-based validation message names it (2026-12-12: one gi run of six under load
      // met "Incompatible texture barrier layout" on an unnamed SRV, docs/harness-issues.md).
      t.resource->SetName((L"dump tex" + std::to_wstring(id)).c_str());
    }
    if (!MakeRootSignature(error) || !MakeHeaps(error)) return false;
    return true;
  }

  // Runs `shader` (the game's container, or a copy of ours) with the game's root signature on the dumped inputs, the
  // UAVs set back to their contents before the dispatch first, then (when given) `after` in the same list, ordered
  // after the dispatch by a UAV barrier, as the add-on records its passes after the game's; the first UAV after it all,
  // tightly packed rows (the others: UavTexels). Pass nullptr to omit the first readback when unused.
  bool Run(const std::vector<uint8_t>& shader, std::vector<uint8_t>* out, std::string* error,
           const std::function<void(ID3D12GraphicsCommandList*)>& after = nullptr) {
    // The device and root signature belong to this harness. Reuse the last pipeline only
    // for identical bytecode. A caller may edit its shader vector in place between frames.
    if (!pipeline_ || pipeline_code_ != shader) {
      D3D12_COMPUTE_PIPELINE_STATE_DESC pd = {};
      pd.pRootSignature = root_;
      pd.CS = {shader.data(), shader.size()};
      ID3D12PipelineState* next = nullptr;
      if (FAILED(gpu_->device->CreateComputePipelineState(&pd, IID_PPV_ARGS(&next))))
        return Fail(error, "the shader's pipeline was not made");
      compute::Release(pipeline_);
      pipeline_ = next;
      pipeline_code_ = shader;
    }
    // The initial bytes never change. Reset every output on every frame in the dispatch list.
    for (auto& u : uavs_)
      if (!u.reset.upload && !Stage(textures_.at(u.id), u.before, u.reset, error)) return false;
    gpu_->Run([&](ID3D12GraphicsCommandList* list) {
      for (const auto& u : uavs_) Restore(list, textures_.at(u.id), u.reset, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      ID3D12DescriptorHeap* heaps[] = {heap_, samplers_};
      list->SetDescriptorHeaps(2, heaps);
      list->SetComputeRootSignature(root_);
      for (const auto& [param, start] : table_start_) {
        const bool sampler = table_is_sampler_[param];
        D3D12_GPU_DESCRIPTOR_HANDLE h = (sampler ? samplers_ : heap_)->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64{start} * (sampler ? sampler_increment_ : increment_);
        list->SetComputeRootDescriptorTable(param, h);
      }
      for (const Cbv& c : cbvs_) list->SetComputeRootConstantBufferView(c.param, c.buffer->GetGPUVirtualAddress());
      list->SetPipelineState(pipeline_);
      list->Dispatch(groups_[0], groups_[1], groups_[2]);
      compute::UavBarrier(list);
      if (after) {
        after(list);
        compute::UavBarrier(list);
      }
    });
    if (out) *out = UavTexels(0);
    return true;
  }

  // UAV `i` (the manifest's order) as it is now, tightly packed rows.
  std::vector<uint8_t> UavTexels(size_t i) {
    const Texture& t = textures_[uavs_[i].id];
    return ReadTexture(*gpu_, t.resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, TexelBytes(uavs_[i].format));
  }
  // The GPU handle of a table's slot in the harness's heap: where the game's descriptor of it is (a UAV's, for a pass
  // of ours that writes through it).
  D3D12_GPU_DESCRIPTOR_HANDLE SlotHandle(uint32_t param, uint32_t slot) const {
    D3D12_GPU_DESCRIPTOR_HANDLE h = heap_->GetGPUDescriptorHandleForHeapStart();
    h.ptr += UINT64{table_start_.at(param) + slot} * increment_;
    return h;
  }
  ID3D12DescriptorHeap* heap() const { return heap_; }
  const uint32_t* groups() const { return groups_; }

  // A texture's slice 0, mip 0 replaced by `texels` (tightly packed rows) for the runs after.
  bool SetTexture(uint32_t id, const std::vector<uint8_t>& texels, std::string* error) {
    const auto it = textures_.find(id);
    if (it == textures_.end() || UavOf(id) != nullptr) return Fail(error, "no input texture " + std::to_string(id));
    StagedTexture input;
    if (!Stage(it->second, texels, input, error)) return false;
    gpu_->Run([&](ID3D12GraphicsCommandList* list) {
      Restore(list, it->second, input, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    });
    input.upload->Release();
    return true;
  }
  // A texture's slice 0, mip 0 as it is now.
  std::vector<uint8_t> TextureTexels(uint32_t id) {
    const auto it = textures_.find(id);
    if (it == textures_.end()) return {};
    return ReadTexture(
        *gpu_, it->second.resource,
        UavOf(id) != nullptr ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        TexelBytes(it->second.format));
  }

  // An input texture's resource (NON_PIXEL_SHADER_RESOURCE between runs), for a pass of ours that writes it where the
  // add-on writes the game's (our reflections' resolve, through the SSR texture); null for a UAV's or none.
  ID3D12Resource* InputResource(uint32_t id) const {
    const auto it = textures_.find(id);
    return it == textures_.end() || UavOf(id) != nullptr ? nullptr : it->second.resource;
  }
  uint32_t filled_slots() const { return filled_slots_; }  // slots Load's `filled` gave a view
  const std::vector<uint8_t>& shader() const { return shader_; }
  // UAV `i` before the game's dispatch, and after it (RenderDoc's replay); the first by default.
  const std::vector<uint8_t>& before(size_t i = 0) const { return uavs_[i].before; }
  const std::vector<uint8_t>& expected(size_t i = 0) const { return uavs_[i].after; }
  size_t uav_count() const { return uavs_.size(); }
  // The first UAV's size.
  uint32_t width() const { return textures_.at(uavs_[0].id).width; }
  uint32_t height() const { return textures_.at(uavs_[0].id).height; }
  // Where UAV `i` is in the root signature: its table's parameter and its slot.
  uint32_t UavParam(size_t i) const { return uavs_[i].param; }
  uint32_t UavSlot(size_t i) const { return uavs_[i].slot; }
  // Where register `reg` of `kind` ("srv", "uav") and `space` is in the root signature's tables: its parameter and
  // slot (as the add-on finds a binding in game, common/layouts.hpp). False when no table holds it.
  bool SlotOf(const std::string& kind, uint32_t reg, uint32_t space, uint32_t* param, uint32_t* slot) const {
    for (const Range& r : ranges_)
      if (r.kind == kind && r.space == space && reg >= r.base && (r.count == 0 || reg - r.base < r.count)) {
        *param = r.param;
        *slot = reg - r.base;
        return true;
      }
    return false;
  }
  // The address of root constant buffer `reg` (`space`), 0 when the root signature has none there.
  D3D12_GPU_VIRTUAL_ADDRESS CbvAddress(uint32_t reg, uint32_t space) const {
    for (const Cbv& c : cbvs_)
      if (c.reg == reg && c.space == space && c.buffer != nullptr) return c.buffer->GetGPUVirtualAddress();
    return 0;
  }
  // The texture a SRV slot of table `param` views (0 when none): which texture is which input, by its slot.
  uint32_t TextureAt(uint32_t param, uint32_t slot) const {
    for (const Srv& v : srvs_)
      if (v.texture && v.param == param && v.slot == slot) return v.id;
    return 0;
  }

 private:
  struct Range {
    uint32_t param = 0, base = 0, count = 0, space = 0;  // count 0: unbounded
    std::string kind;                                    // srv, uav, sampler, cbv
  };
  struct Cbv {
    uint32_t param = 0, reg = 0, space = 0;
    ID3D12Resource* buffer = nullptr;
  };
  struct Texture {
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0, height = 0, slices = 1, mips = 1;
    bool depth = false;
    ID3D12Resource* resource = nullptr;
  };
  struct Srv {
    uint32_t param = 0, slot = 0, id = 0, first_mip = 0, mips = 1, first_slice = 0, slices = 1, stride = 0;
    uint64_t first = 0, count = 0;
    bool texture = true;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::string dim = "2d", file;
  };
  struct StagedTexture {
    ID3D12Resource* upload = nullptr;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
  };
  struct Uav {
    StagedTexture reset;
    uint32_t param = 0, slot = 0, id = 0;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    std::vector<uint8_t> before, after;  // its contents before the game's dispatch and after it
  };

  const Uav* UavOf(uint32_t id) const {
    for (const Uav& u : uavs_)
      if (u.id == id) return &u;
    return nullptr;
  }
  struct Sampler {
    uint32_t param = 0, slot = 0, desc_filter = 0, u = 1, v = 1, w = 1;
    float anisotropy = 0, min_lod = 0, max_lod = D3D12_FLOAT32_MAX, bias = 0;
  };
  struct Declared {  // an SRV or UAV the shader declares: its kind (HLSL type name) at its slot, or from it (an array)
    uint32_t param = 0, slot = 0;
    std::string kind;
    bool array = false;
  };

  // The kind the shader declares at a slot ("" none): the declaration at it, else the array the slot is in.
  std::string KindAt(uint32_t param, uint32_t slot) const {
    std::string kind;
    for (const Declared& d : declared_)
      if (d.param == param && d.slot == slot && !d.array) return d.kind;
    for (const Declared& d : declared_)
      if (d.param == param && d.array && d.slot <= slot) kind = d.kind;
    return kind;
  }

  // A small resource standing in where the dispatch read nothing (Load's `filled`): 4x4 texels of 1000 (a cube or a
  // cube array its six faces), or a typed buffer of 1000.0f's bits; null for a kind it cannot stand in for.
  ID3D12Resource* StandIn(const std::string& kind, D3D12_SHADER_RESOURCE_VIEW_DESC* v) {
    v->Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    if (kind == "Buffer") {
      std::vector<uint32_t> words(1 << 20, 0x447A0000u);
      ID3D12Resource* b = gpu_->Default(words.data(), words.size() * 4);
      gpu_->Run([&](ID3D12GraphicsCommandList* list) {
        compute::Transition(list, b, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      });
      v->Format = DXGI_FORMAT_R32_UINT;
      v->ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      v->Buffer.NumElements = static_cast<UINT>(words.size());
      return b;
    }
    const bool cube = kind == "TextureCube" || kind == "TextureCubeArray";
    if (!cube && kind != "Texture2D" && kind != "Texture2DArray") return nullptr;
    const uint32_t slices = cube ? 6 : 1;
    std::vector<std::vector<uint8_t>> faces(slices, std::vector<uint8_t>(4 * 4 * 8));
    for (auto& f : faces)
      for (size_t i = 0; i < f.size(); i += 2) f[i] = 0xD0, f[i + 1] = 0x63;  // half 1000
    ID3D12Resource* t = UploadTextureArray(*gpu_, DXGI_FORMAT_R16G16B16A16_FLOAT, 4, 4, slices, 1, faces);
    v->Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    v->ViewDimension = kind == "TextureCube"        ? D3D12_SRV_DIMENSION_TEXTURECUBE
                       : kind == "TextureCubeArray" ? D3D12_SRV_DIMENSION_TEXTURECUBEARRAY
                       : kind == "Texture2DArray"   ? D3D12_SRV_DIMENSION_TEXTURE2DARRAY
                                                    : D3D12_SRV_DIMENSION_TEXTURE2D;
    v->Texture2D.MipLevels = 1;
    if (kind == "TextureCubeArray") v->TextureCubeArray.NumCubes = 1;
    if (kind == "Texture2DArray") v->Texture2DArray.ArraySize = 1;
    return t;
  }

  static bool Fail(std::string* error, const std::string& why) {
    *error = why;
    return false;
  }

  bool Stage(const Texture& t, const std::vector<uint8_t>& texels, StagedTexture& image, std::string* error) {
    const uint32_t bytes = TexelBytes(t.format);
    const size_t row = size_t{t.width} * bytes;
    if (bytes == 0 || texels.size() < row * t.height) return Fail(error, "texels short of the texture");
    const D3D12_RESOURCE_DESC desc = t.resource->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT64 total = 0;
    gpu_->device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
    std::vector<uint8_t> staging(static_cast<size_t>(total), 0);
    for (uint32_t y = 0; y < t.height; ++y)
      memcpy(staging.data() + size_t{y} * footprint.Footprint.RowPitch, texels.data() + y * row, row);
    image.footprint = footprint;
    image.upload = gpu_->Upload(staging);
    return image.upload != nullptr || Fail(error, "texture upload buffer not made");
  }

  static void Restore(ID3D12GraphicsCommandList* list, const Texture& t, const StagedTexture& image,
                      D3D12_RESOURCE_STATES state) {
    compute::Transition(list, t.resource, state, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst = {t.resource, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    D3D12_TEXTURE_COPY_LOCATION src = {image.upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
    src.PlacedFootprint = image.footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    compute::Transition(list, t.resource, D3D12_RESOURCE_STATE_COPY_DEST, state);
  }

  // The game's root signature: its tables (every range appended, the unbounded ones unbounded) and root constant
  // buffers, by parameter index. Volatile descriptors and data: the harness writes them before each run.
  bool MakeRootSignature(std::string* error) {
    uint32_t params = 0;
    for (const Range& r : ranges_) params = std::max(params, r.param + 1);
    for (const Cbv& c : cbvs_) params = std::max(params, c.param + 1);
    std::vector<std::vector<D3D12_DESCRIPTOR_RANGE1>> tables(params);
    for (const Range& r : ranges_) {
      D3D12_DESCRIPTOR_RANGE1 d = {};
      d.RangeType = r.kind == "srv"       ? D3D12_DESCRIPTOR_RANGE_TYPE_SRV
                    : r.kind == "uav"     ? D3D12_DESCRIPTOR_RANGE_TYPE_UAV
                    : r.kind == "sampler" ? D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER
                                          : D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
      d.NumDescriptors = r.count == 0 ? UINT_MAX : r.count;
      d.BaseShaderRegister = r.base;
      d.RegisterSpace = r.space;
      d.Flags = r.kind == "sampler"
                    ? D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE
                    : D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
      d.OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
      tables[r.param].push_back(d);
    }
    std::vector<D3D12_ROOT_PARAMETER1> parameters(params);
    for (uint32_t p = 0; p < params; ++p) {
      D3D12_ROOT_PARAMETER1& rp = parameters[p];
      rp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
      const auto cbv = std::find_if(cbvs_.begin(), cbvs_.end(), [&](const Cbv& c) { return c.param == p; });
      if (!tables[p].empty()) {
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        rp.DescriptorTable.NumDescriptorRanges = static_cast<UINT>(tables[p].size());
        rp.DescriptorTable.pDescriptorRanges = tables[p].data();
      } else if (cbv != cbvs_.end()) {
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        rp.Descriptor.ShaderRegister = cbv->reg;
        rp.Descriptor.RegisterSpace = cbv->space;
        rp.Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
      } else {
        return Fail(error, "root parameter " + std::to_string(p) + " is neither a table nor a constant buffer");
      }
    }
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
    desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    desc.Desc_1_1.NumParameters = params;
    desc.Desc_1_1.pParameters = parameters.data();
    ID3DBlob* blob = nullptr;
    ID3DBlob* message = nullptr;
    if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
      const std::string why = message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "";
      compute::Release(message);
      return Fail(error, "the root signature was not serialized: " + why);
    }
    const HRESULT made =
        gpu_->device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_));
    blob->Release();
    return SUCCEEDED(made) ? true : Fail(error, "the root signature was not made");
  }

  // One heap region per table (a bounded table its size, an unbounded one up to its highest slot read), every slot a
  // null descriptor of the table's kind first, then the dumped views at their slots.
  bool MakeHeaps(std::string* error) {
    std::map<uint32_t, uint32_t> size;  // param -> descriptors
    for (const Range& r : ranges_) {
      uint32_t highest = 0;
      for (const Srv& v : srvs_)
        if (v.param == r.param) highest = std::max(highest, v.slot + 1);
      for (const Sampler& m : samplers_lines_)
        if (m.param == r.param) highest = std::max(highest, m.slot + 1);
      for (const Uav& u : uavs_)
        if (u.param == r.param) highest = std::max(highest, u.slot + 1);
      size[r.param] += r.count != 0 ? r.count : std::max(highest, unbounded_);
      table_is_sampler_[r.param] = r.kind == "sampler";
      table_is_uav_[r.param] = r.kind == "uav";
    }
    uint32_t views = 0, sampler_count = 0;
    for (const auto& [param, n] : size) {
      uint32_t& next = table_is_sampler_[param] ? sampler_count : views;
      table_start_[param] = next;
      next += n;
    }
    ID3D12Device* device = gpu_->device;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, std::max(views, 1u),
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    D3D12_DESCRIPTOR_HEAP_DESC sd = {D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, std::max(sampler_count, 1u),
                                     D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_))) ||
        FAILED(device->CreateDescriptorHeap(&sd, IID_PPV_ARGS(&samplers_))))
      return Fail(error, "the descriptor heaps were not made");
    increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    sampler_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    const auto at = [&](uint32_t param, uint32_t slot) {
      D3D12_CPU_DESCRIPTOR_HANDLE h = heap_->GetCPUDescriptorHandleForHeapStart();
      h.ptr += size_t{table_start_[param] + slot} * increment_;
      return h;
    };
    // Null descriptors of the kind the shader declares at each slot (a 2D texture where it declares none).
    for (const auto& [param, n] : size) {
      if (table_is_sampler_[param]) continue;
      for (uint32_t slot = 0; slot < n; ++slot) {
        const std::string kind = KindAt(param, slot);
        if (table_is_uav_[param]) {
          D3D12_UNORDERED_ACCESS_VIEW_DESC u = {};
          u.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
          u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
          device->CreateUnorderedAccessView(nullptr, nullptr, &u, at(param, slot));
          continue;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
        v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (kind == "Buffer" || kind == "StructuredBuffer") {
          v.Format = DXGI_FORMAT_R32_UINT;
          v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
          v.Buffer.NumElements = 1;
        } else {
          v.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
          v.ViewDimension = kind == "TextureCube"        ? D3D12_SRV_DIMENSION_TEXTURECUBE
                            : kind == "TextureCubeArray" ? D3D12_SRV_DIMENSION_TEXTURECUBEARRAY
                            : kind == "Texture2DArray"   ? D3D12_SRV_DIMENSION_TEXTURE2DARRAY
                                                         : D3D12_SRV_DIMENSION_TEXTURE2D;
          v.Texture2D.MipLevels = 1;  // (the same place in each dimension's member)
          if (kind == "TextureCubeArray") v.TextureCubeArray.NumCubes = 1;
          if (kind == "Texture2DArray") v.Texture2DArray.ArraySize = 1;
        }
        device->CreateShaderResourceView(nullptr, &v, at(param, slot));
      }
    }
    std::map<uint32_t, std::pair<ID3D12Resource*, D3D12_SHADER_RESOURCE_VIEW_DESC>> first_view;  // per table
    std::map<std::pair<uint32_t, uint32_t>, bool> read;  // the slots the dispatch read
    for (const Srv& s : srvs_) {
      D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
      v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      v.Format = s.format;
      ID3D12Resource* resource = nullptr;
      if (s.texture) {
        const auto it = textures_.find(s.id);
        if (it == textures_.end()) return Fail(error, "a view of texture " + std::to_string(s.id) + ", not loaded");
        resource = it->second.resource;
        if (s.dim == "cube") {
          v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
          v.TextureCube.MostDetailedMip = s.first_mip;
          v.TextureCube.MipLevels = s.mips;
        } else if (s.dim == "cubearray") {
          v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
          v.TextureCubeArray.MostDetailedMip = s.first_mip;
          v.TextureCubeArray.MipLevels = s.mips;
          v.TextureCubeArray.First2DArrayFace = s.first_slice;
          v.TextureCubeArray.NumCubes = std::max(s.slices / 6, 1u);
        } else if (s.dim == "2darray") {
          v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
          v.Texture2DArray.MostDetailedMip = s.first_mip;
          v.Texture2DArray.MipLevels = s.mips;
          v.Texture2DArray.FirstArraySlice = s.first_slice;
          v.Texture2DArray.ArraySize = s.slices;
        } else {
          v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
          v.Texture2D.MostDetailedMip = s.first_mip;
          v.Texture2D.MipLevels = s.mips;
        }
      } else {
        ID3D12Resource*& b = buffers_[s.file];
        if (b == nullptr) {
          const std::vector<uint8_t> bytes = ReadFile(s.file);
          if (bytes.empty()) return Fail(error, "no buffer " + s.file);
          b = gpu_->Default(bytes.data(), bytes.size());
          gpu_->Run([&](ID3D12GraphicsCommandList* list) {
            compute::Transition(list, b, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          });
        }
        resource = b;
        v.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
        v.Buffer.FirstElement = s.first;
        v.Buffer.NumElements = static_cast<UINT>(s.count);
        v.Buffer.StructureByteStride = s.format == DXGI_FORMAT_UNKNOWN ? s.stride : 0;
      }
      device->CreateShaderResourceView(resource, &v, at(s.param, s.slot));
      if (first_view.count(s.param) == 0) first_view[s.param] = {resource, v};
      read[{s.param, s.slot}] = true;
    }
    // Filled: every declared slot the dispatch did not read, the first view of its table (or, in a table it read
    // nothing from, a stand-in of the declared kind).
    if (filled_) {
      for (const auto& [param, n] : size) {
        if (table_is_sampler_[param] || table_is_uav_[param]) continue;
        for (uint32_t slot = 0; slot < n; ++slot) {
          const std::string kind = KindAt(param, slot);
          if (kind.empty() || read.count({param, slot}) != 0) continue;
          const auto it = first_view.find(param);
          if (it != first_view.end()) {
            device->CreateShaderResourceView(it->second.first, &it->second.second, at(param, slot));
            ++filled_slots_;
            continue;
          }
          D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
          ID3D12Resource* stand_in = StandIn(kind, &v);
          if (stand_in == nullptr) continue;
          buffers_["stand-in " + std::to_string(param)] = stand_in;
          first_view[param] = {stand_in, v};
          device->CreateShaderResourceView(stand_in, &v, at(param, slot));
          ++filled_slots_;
        }
      }
    }
    for (const Uav& w : uavs_) {
      D3D12_UNORDERED_ACCESS_VIEW_DESC u = {};
      u.Format = w.format;
      u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      device->CreateUnorderedAccessView(textures_[w.id].resource, nullptr, &u, at(w.param, w.slot));
    }
    for (const Sampler& m : samplers_lines_) {
      D3D12_SAMPLER_DESC d = {};
      d.Filter = static_cast<D3D12_FILTER>(m.desc_filter);
      d.AddressU = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(m.u);
      d.AddressV = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(m.v);
      d.AddressW = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(m.w);
      d.MipLODBias = m.bias;
      d.MaxAnisotropy = std::clamp(static_cast<UINT>(m.anisotropy), 1u, 16u);
      d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
      d.MinLOD = m.min_lod;
      d.MaxLOD = m.max_lod;
      D3D12_CPU_DESCRIPTOR_HANDLE h = samplers_->GetCPUDescriptorHandleForHeapStart();
      h.ptr += size_t{table_start_[m.param] + m.slot} * sampler_increment_;
      device->CreateSampler(&d, h);
    }
    return true;
  }

  Gpu* gpu_ = nullptr;
  bool filled_ = false;
  uint32_t filled_slots_ = 0, unbounded_ = 1;
  std::vector<Declared> declared_;
  std::vector<uint8_t> shader_, pipeline_code_;
  ID3D12PipelineState* pipeline_ = nullptr;
  uint32_t groups_[3] = {};
  std::vector<Range> ranges_;
  std::vector<Cbv> cbvs_;
  std::map<uint32_t, Texture> textures_;
  std::vector<Srv> srvs_;
  std::vector<Uav> uavs_;
  std::vector<Sampler> samplers_lines_;
  std::map<std::string, ID3D12Resource*> buffers_;
  std::map<uint32_t, uint32_t> table_start_;
  std::map<uint32_t, bool> table_is_sampler_, table_is_uav_;
  ID3D12RootSignature* root_ = nullptr;
  ID3D12DescriptorHeap* heap_ = nullptr;
  ID3D12DescriptorHeap* samplers_ = nullptr;
  UINT increment_ = 0, sampler_increment_ = 0;
};

}  // namespace ff7rt::test
