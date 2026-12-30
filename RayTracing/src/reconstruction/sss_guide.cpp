// SPDX-License-Identifier: MIT

#include "reconstruction/sss_guide.hpp"

#include <atomic>
#include <mutex>
#include <vector>

#include "gpu/compute.hpp"
#include "kSssGuide.h"

namespace ff7rt::sss_guide {
namespace {

constexpr D3D12_DESCRIPTOR_RANGE_FLAGS kVolatile =
    D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
// A buffer or texture replaced by one of another size is released this many passes later: the lists recorded with it
// have run by then, and Ray Reconstruction has read the texture.
constexpr uint64_t kRetirePasses = 48;
constexpr uint32_t kMaxSide = 16384;

ID3D12RootSignature* g_root = nullptr;
ID3D12PipelineState* g_pipeline = nullptr;

struct Retired {
  ID3D12Resource* resource;
  uint64_t pass;
};
std::mutex g_mutex;                // what follows
ID3D12Resource* g_rows = nullptr;  // the draw's output's texels, then the guide's rows (sss_guide.hlsl)
uint64_t g_rows_bytes = 0;
ID3D12Resource* g_texture = nullptr;  // the guide
std::vector<Retired> g_retired;
uint64_t g_passes = 0;
std::atomic<uint64_t> g_stamp{0};

uint32_t RowPitch(uint32_t bytes) {
  return (bytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
}

void Transitions(ID3D12GraphicsCommandList* list, ID3D12Resource* a, D3D12_RESOURCE_STATES a_before,
                 D3D12_RESOURCE_STATES a_after, ID3D12Resource* b, D3D12_RESOURCE_STATES b_before,
                 D3D12_RESOURCE_STATES b_after) {
  D3D12_RESOURCE_BARRIER barriers[2] = {};
  UINT n = 0;
  const auto add = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER& t = barriers[n++];
    t.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    t.Transition.pResource = r;
    t.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    t.Transition.StateBefore = before;
    t.Transition.StateAfter = after;
  };
  add(a, a_before, a_after);
  add(b, b_before, b_after);
  if (n > 0) list->ResourceBarrier(n, barriers);
}

}  // namespace

bool Initialize(ID3D12Device* device, std::string* error) {
  Shutdown();
  // sss_guide.hlsl: t0-t2 one-descriptor tables (the game's descriptors of the scene colour before the pass and of
  // G-buffers B and C), u0 the rows, b0 five words.
  static const D3D12_DESCRIPTOR_RANGE1 ranges[3] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, kVolatile, 0},
                                                    {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 1, 0, kVolatile, 0},
                                                    {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0, kVolatile, 0}};
  const std::vector<D3D12_ROOT_PARAMETER1> params = {
      compute::RootTable(&ranges[0]), compute::RootTable(&ranges[1]), compute::RootTable(&ranges[2]),
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), compute::RootConstants(0, 0, 5)};
  g_root = compute::MakeRootSignature(device, params, "the subsurface guide", error);
  if (g_root == nullptr) return false;
  g_pipeline = compute::MakePipeline(device, g_root, kSssGuide, sizeof(kSssGuide), "the subsurface guide", error);
  return g_pipeline != nullptr;
}

void Shutdown() {
  std::lock_guard lock(g_mutex);
  for (const Retired& r : g_retired) compute::Release(r.resource);
  g_retired.clear();
  for (IUnknown* p : {static_cast<IUnknown*>(g_pipeline), static_cast<IUnknown*>(g_root),
                      static_cast<IUnknown*>(g_rows), static_cast<IUnknown*>(g_texture)})
    compute::Release(p);
  g_pipeline = nullptr;
  g_root = nullptr;
  g_rows = g_texture = nullptr;
  g_rows_bytes = 0;
  g_passes = 0;
  g_stamp = 0;
}

bool ready() {
  return g_pipeline != nullptr;
}

bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, std::string* why) {
  if (!ready()) {
    *why = "the pass was not made";
    return false;
  }
  if (in.after == nullptr || in.before.ptr == 0 || in.gbuffer_b.ptr == 0 || in.gbuffer_c.ptr == 0) {
    *why = "an input is missing";
    return false;
  }
  const D3D12_RESOURCE_DESC desc = in.after->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
      desc.DepthOrArraySize != 1 ||
      (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS) ||
      desc.Width == 0 || desc.Height == 0 || desc.Width > kMaxSide || desc.Height > kMaxSide) {
    *why = "the recombine's render target is not a single-sample 2D R16G16B16A16 texture (format " +
           std::to_string(desc.Format) + ", " + std::to_string(desc.Width) + "x" + std::to_string(desc.Height) + ")";
    return false;
  }
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const uint32_t after_pitch = RowPitch(width * 8), guide_pitch = RowPitch(width * 2);
  // The guide's rows behind the output's (512-byte aligned for the copy's placed footprint).
  const uint64_t guide_at = (uint64_t{after_pitch} * height + 511) & ~uint64_t{511};
  const uint64_t bytes = guide_at + uint64_t{guide_pitch} * height;
  ID3D12Device* device = nullptr;
  if (FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {
    *why = "no device";
    return false;
  }
  ID3D12Resource* rows = nullptr;
  ID3D12Resource* texture = nullptr;
  {
    std::lock_guard lock(g_mutex);
    const uint64_t now = ++g_passes;
    size_t keep = 0;
    for (const Retired& r : g_retired) {
      if (now - r.pass >= kRetirePasses) compute::Release(r.resource);
      else g_retired[keep++] = r;
    }
    g_retired.resize(keep);
    if (g_rows == nullptr || g_rows_bytes < bytes) {
      ID3D12Resource* made =
          compute::MakeBuffer(device, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                              D3D12_RESOURCE_STATE_COMMON);
      if (made != nullptr) {
        made->SetName(L"FF7RT subsurface guide rows");
        if (g_rows != nullptr) g_retired.push_back({g_rows, now});
        g_rows = made;
        g_rows_bytes = bytes;
      }
    }
    const D3D12_RESOURCE_DESC have = g_texture != nullptr ? g_texture->GetDesc() : D3D12_RESOURCE_DESC{};
    if (g_texture == nullptr || have.Width != width || have.Height != height) {
      D3D12_HEAP_PROPERTIES heap = {};
      heap.Type = D3D12_HEAP_TYPE_DEFAULT;
      D3D12_RESOURCE_DESC d = {};
      d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      d.Width = width;
      d.Height = height;
      d.DepthOrArraySize = 1;
      d.MipLevels = 1;
      d.Format = DXGI_FORMAT_R16_FLOAT;
      d.SampleDesc.Count = 1;
      ID3D12Resource* made = nullptr;
      if (SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d,
                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr,
                                                    IID_PPV_ARGS(&made)))) {
        made->SetName(L"FF7RT subsurface guide");
        if (g_texture != nullptr) g_retired.push_back({g_texture, now});
        g_texture = made;
      }
    }
    if (g_rows != nullptr && g_rows_bytes >= bytes) rows = g_rows;
    if (g_texture != nullptr) {
      const D3D12_RESOURCE_DESC made = g_texture->GetDesc();
      if (made.Width == width && made.Height == height) texture = g_texture;
    }
  }
  device->Release();
  if (rows == nullptr || texture == nullptr) {
    *why = "the guide's buffers could not be made";
    return false;
  }

  D3D12_TEXTURE_COPY_LOCATION after = {};
  after.pResource = in.after;
  after.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_TEXTURE_COPY_LOCATION after_rows = {};
  after_rows.pResource = rows;
  after_rows.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  after_rows.PlacedFootprint.Footprint = {desc.Format, width, height, 1, after_pitch};
  Transitions(list, in.after, in.after_state, D3D12_RESOURCE_STATE_COPY_SOURCE, rows, D3D12_RESOURCE_STATE_COMMON,
              D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyTextureRegion(&after_rows, 0, 0, 0, &after, nullptr);
  Transitions(list, in.after, D3D12_RESOURCE_STATE_COPY_SOURCE, in.after_state, rows, D3D12_RESOURCE_STATE_COPY_DEST,
              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

  list->SetComputeRootSignature(g_root);
  list->SetComputeRootDescriptorTable(0, in.before);
  list->SetComputeRootDescriptorTable(1, in.gbuffer_b);
  list->SetComputeRootDescriptorTable(2, in.gbuffer_c);
  list->SetComputeRootUnorderedAccessView(3, rows->GetGPUVirtualAddress());
  const uint32_t constants[5] = {width, height, after_pitch, static_cast<uint32_t>(guide_at), guide_pitch};
  list->SetComputeRoot32BitConstants(4, 5, constants, 0);
  list->SetPipelineState(g_pipeline);
  list->Dispatch((width + 15) / 16, (height + 7) / 8, 1);  // two pixels a thread (sss_guide.hlsl)

  D3D12_TEXTURE_COPY_LOCATION guide = {};
  guide.pResource = texture;
  guide.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  D3D12_TEXTURE_COPY_LOCATION guide_rows = {};
  guide_rows.pResource = rows;
  guide_rows.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  guide_rows.PlacedFootprint.Offset = guide_at;
  guide_rows.PlacedFootprint.Footprint = {DXGI_FORMAT_R16_FLOAT, width, height, 1, guide_pitch};
  Transitions(list, rows, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE, texture,
              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
  list->CopyTextureRegion(&guide, 0, 0, 0, &guide_rows, nullptr);
  Transitions(list, rows, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON, texture,
              D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  ++g_stamp;
  return true;
}

ID3D12Resource* Texture(uint64_t* stamp) {
  std::lock_guard lock(g_mutex);
  if (stamp != nullptr) *stamp = g_stamp.load();
  return g_texture;
}

}  // namespace ff7rt::sss_guide
