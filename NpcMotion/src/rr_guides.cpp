// SPDX-License-Identifier: MIT

#include "rr_guides.hpp"

#include <cstdio>
#include <utility>
#include <vector>

#include "common/gpu_completion.hpp"
#include "kRrGuides.h"
#include "kRrShowGuide.h"

namespace npcmotion::rr::guides {
namespace {
using Microsoft::WRL::ComPtr;

constexpr D3D12_RESOURCE_STATES kReadable =
    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

uint64_t g_used_generation = 0;
struct RetiredResource {
  ComPtr<ID3D12Resource> resource;
  uint32_t first, last;
};
std::vector<RetiredResource> g_retired_resources;

// The guides pass: plain D3D12 objects, made on the game's device.
struct GuideConstants {
  float world_to_view[3][4];  // TranslatedWorldToView's rows
  float projection_scale[2];  // ViewToClip[0][0], [1][1]
  uint32_t size[2];           // the render size
  uint32_t output_size[2];    // ShowGuide: the output size
  uint32_t guide;             // ShowGuide: which guide
  uint32_t given;             // ShowGuide 6 and 8: a guide is given
};
static_assert(sizeof(GuideConstants) == 20 * 4);
constexpr uint32_t kSetSize = 12;  // t0-t5, u0-u3, t6-t7 (rr_guides.hlsl)
struct Pass {
  uint32_t first_ticket = 0;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> guides, show;
  ComPtr<ID3D12DescriptorHeap> heap;
  UINT increment = 0;
  ComPtr<ID3D12Resource> textures[3];  // diffuse albedo, specular albedo, normals and roughness
  uint32_t width = 0, height = 0;
  bool failed = false;
};
Pass g_pass;

bool CreatePass(ID3D12Device* device, std::string* why) {
  g_pass.device = device;
  D3D12_DESCRIPTOR_RANGE ranges[3] = {};
  ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  ranges[0].NumDescriptors = 6;
  ranges[0].OffsetInDescriptorsFromTableStart = 0;
  ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  ranges[1].NumDescriptors = 4;
  ranges[1].OffsetInDescriptorsFromTableStart = 6;
  ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;  // the guide view's colour and colour before transparency
  ranges[2].NumDescriptors = 2;
  ranges[2].BaseShaderRegister = 6;
  ranges[2].OffsetInDescriptorsFromTableStart = 10;
  D3D12_ROOT_PARAMETER params[2] = {};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[0].Constants.Num32BitValues = sizeof(GuideConstants) / 4;
  params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable.NumDescriptorRanges = 3;
  params[1].DescriptorTable.pDescriptorRanges = ranges;
  params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  D3D12_ROOT_SIGNATURE_DESC root = {2, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob, error;
  if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error)) ||
      FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                         IID_PPV_ARGS(&g_pass.root)))) {
    *why = "the guides pass's root signature could not be made";
    return false;
  }
  D3D12_COMPUTE_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = g_pass.root.Get();
  pso.CS = {kRrGuides, sizeof(kRrGuides)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_pass.guides)))) {
    *why = "the guides pass's pipeline could not be made";
    return false;
  }
  pso.CS = {kRrShowGuide, sizeof(kRrShowGuide)};
  if (FAILED(device->CreateComputePipelineState(&pso, IID_PPV_ARGS(&g_pass.show)))) {
    *why = "the guide view's pipeline could not be made";
    return false;
  }
  const D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                           kSetSize * ff7r::gpu::Completion::kSlots,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&g_pass.heap)))) {
    *why = "the guides pass's descriptor heap could not be made";
    return false;
  }
  g_pass.increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  return true;
}

bool EnsureTextures(uint32_t width, uint32_t height, uint32_t retire_at, std::string* why) {
  if (g_pass.textures[0] != nullptr && g_pass.width == width && g_pass.height == height) return true;
  for (ComPtr<ID3D12Resource>& texture : g_pass.textures)
    if (texture != nullptr) g_retired_resources.push_back({std::move(texture), g_pass.first_ticket, retire_at});
  g_pass.first_ticket = retire_at;
  const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  static const wchar_t* const kNames[3] = {L"NpcMotion RR diffuse albedo", L"NpcMotion RR specular albedo",
                                           L"NpcMotion RR normals and roughness"};
  for (int i = 0; i < 3; ++i) {
    if (FAILED(g_pass.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, kReadable, nullptr,
                                                      IID_PPV_ARGS(&g_pass.textures[i])))) {
      for (ComPtr<ID3D12Resource>& texture : g_pass.textures) texture.Reset();
      *why = "the guide textures could not be made";
      return false;
    }
    g_pass.textures[i]->SetName(kNames[i]);
  }
  g_pass.width = width;
  g_pass.height = height;
  return true;
}

DXGI_FORMAT TypedFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
      return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
      return format;
  }
}

}  // namespace

void ReleaseRetired(const ff7r::gpu::Completion& progress, bool all) {
  for (size_t i = 0; i < g_retired_resources.size();)
    if (all || progress.Retired(g_retired_resources[i].first, g_retired_resources[i].last))
      g_retired_resources.erase(g_retired_resources.begin() + static_cast<ptrdiff_t>(i));
    else ++i;
}

void Shutdown() {
  g_pass = Pass();
}

ID3D12Resource* Texture(unsigned index) {
  return g_pass.textures[index].Get();
}

// Reject unusable frames before recording NGX work or reserving a GPU ticket.
bool ValidateInputs(const Inputs& inputs, uint32_t width, uint32_t height, std::string* why) {
  if (g_pass.failed) {
    *why = "the guides pass could not be made";
    return false;
  }
  const auto& gbuffer = inputs.gbuffer;
  const auto generation = inputs.generation;
  if (gbuffer[0] == nullptr || gbuffer[1] == nullptr || gbuffer[2] == nullptr) {
    *why = "no G-buffer seen";
    return false;
  }
  if (generation == g_used_generation) {
    *why = "no base pass since the last evaluation";
    return false;
  }
  for (const ComPtr<ID3D12Resource>& g : gbuffer) {
    const D3D12_RESOURCE_DESC d = g->GetDesc();
    if (d.Width < width || d.Height < height) {
      *why = "the G-buffer is smaller than the render size";
      return false;
    }
  }
  return true;
}

// Writes this evaluation's descriptor set and records the guides pass; `set` is kept for the guide view.
bool RunGuides(ID3D12GraphicsCommandList* list, ID3D12Resource* output, uint32_t color_width, uint32_t color_height,
               uint32_t width, uint32_t height, const Matrices& m, const Inputs& inputs, uint32_t* set,
               std::string* why) {
  if (g_pass.device == nullptr) {
    ComPtr<ID3D12Device> device;
    if (FAILED(list->GetDevice(IID_PPV_ARGS(&device))) || !CreatePass(device.Get(), why)) {
      g_pass.failed = true;
      inputs.log(2, "Ray Reconstruction: " + *why);
      return false;
    }
  }
  const auto& gbuffer = inputs.gbuffer;
  const auto& formats = inputs.formats;
  const auto generation = inputs.generation;
  if (!EnsureTextures(color_width, color_height, inputs.retire_at, why)) return false;
  g_used_generation = generation;

  // Even failed recordings consume a marker. Index by its ticket to keep descriptors
  // paired with their last use until the GPU acknowledges the slot.
  *set = static_cast<uint32_t>((inputs.retire_at - 1) % ff7r::gpu::Completion::kSlots);
  const D3D12_CPU_DESCRIPTOR_HANDLE cpu_base = {g_pass.heap->GetCPUDescriptorHandleForHeapStart().ptr +
                                                SIZE_T(*set) * kSetSize * g_pass.increment};
  auto at = [&](uint32_t i) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_base.ptr + SIZE_T(i) * g_pass.increment}; };
  auto srv = [&](ID3D12Resource* r, DXGI_FORMAT format, uint32_t i) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d = {};
    d.Format = format;
    d.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Texture2D.MipLevels = 1;
    g_pass.device->CreateShaderResourceView(r, &d, at(i));
  };
  auto uav = [&](ID3D12Resource* r, DXGI_FORMAT format, uint32_t i) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d = {};
    d.Format = format;
    d.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    g_pass.device->CreateUnorderedAccessView(r, nullptr, &d, at(i));
  };
  for (int i = 0; i < 3; ++i) srv(gbuffer[i].Get(), TypedFormat(formats[i]), i);
  for (int i = 0; i < 3; ++i) srv(g_pass.textures[i].Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 3 + i);
  for (int i = 0; i < 3; ++i) uav(g_pass.textures[i].Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 6 + i);
  const DXGI_FORMAT output_format = output != nullptr ? TypedFormat(output->GetDesc().Format) : DXGI_FORMAT_UNKNOWN;
  if (output != nullptr && output_format != DXGI_FORMAT_UNKNOWN) uav(output, output_format, 9);
  else uav(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, 9);  // a null view: only the guide view writes it
  for (uint32_t i = 10; i < kSetSize; ++i) srv(nullptr, DXGI_FORMAT_R16G16B16A16_FLOAT, i);  // ShowGuide's, 5 and 6

  GuideConstants c = {};
  for (int r = 0; r < 3; ++r)
    for (int k = 0; k < 4; ++k) c.world_to_view[r][k] = m.world_to_view[r * 4 + k];
  c.projection_scale[0] = m.view_to_clip[0];
  c.projection_scale[1] = m.view_to_clip[5];
  c.size[0] = width;
  c.size[1] = height;

  // No barriers on the G-buffer: when the GPU reaches the game's DLSS call the targets are shader resources (0xC0),
  // as the game only ever switches them between that and render target (0x4), and its lighting reads them before
  // DLSS. The states the barrier events report cannot tell that: the game records the base pass on worker threads and
  // resolves some transitions when it submits, so in recording order its 0x4 -> 0xC0 sometimes comes after the DLSS
  // call (docs/ray-reconstruction.md, the barrier trace).
  if (inputs.first_frame) {
    char line[160];
    snprintf(line, sizeof(line), "Ray Reconstruction: G-buffer formats %d/%d/%d", formats[0], formats[1], formats[2]);
    inputs.log(0, line);
  }
  D3D12_RESOURCE_BARRIER to_uav[3] = {}, to_read[3] = {};
  for (int i = 0; i < 3; ++i) {
    to_uav[i].Type = to_read[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_uav[i].Transition.pResource = to_read[i].Transition.pResource = g_pass.textures[i].Get();
    to_uav[i].Transition.Subresource = to_read[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    to_uav[i].Transition.StateBefore = to_read[i].Transition.StateAfter = kReadable;
    to_uav[i].Transition.StateAfter = to_read[i].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  }
  list->ResourceBarrier(3, to_uav);
  ID3D12DescriptorHeap* heaps[] = {g_pass.heap.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(g_pass.root.Get());
  list->SetPipelineState(g_pass.guides.Get());
  list->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
  list->SetComputeRootDescriptorTable(
      1, {g_pass.heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(*set) * kSetSize * g_pass.increment});
  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
  list->ResourceBarrier(3, to_read);
  return true;
}

// Development: one guide over DLSS's output (after Ray Reconstruction wrote it). 5 to 8 read `color`, 5 also `before`
// (the colour before transparency; null: none given), 6 and 8 `change` (the subsurface and the blur guide), in
// NON_PIXEL_SHADER_RESOURCE as DLSS reads them.
void ShowGuide(ID3D12GraphicsCommandList* list, ID3D12Resource* output, uint32_t set, uint32_t width, uint32_t height,
               int guide, ID3D12Resource* color, ID3D12Resource* before, ID3D12Resource* change) {
  if (output == nullptr || TypedFormat(output->GetDesc().Format) == DXGI_FORMAT_UNKNOWN) return;
  if (guide >= 5) {
    const SIZE_T base =
        g_pass.heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(set) * kSetSize * g_pass.increment;
    D3D12_SHADER_RESOURCE_VIEW_DESC v = {};
    v.Format = TypedFormat(color->GetDesc().Format);
    v.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    v.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    v.Texture2D.MipLevels = 1;
    g_pass.device->CreateShaderResourceView(color, &v, {base + 10 * SIZE_T(g_pass.increment)});
    const bool changes = guide == 6 || guide == 8;
    if (changes) v.Format = DXGI_FORMAT_R16_FLOAT;
    g_pass.device->CreateShaderResourceView(changes ? change : before, &v, {base + 11 * SIZE_T(g_pass.increment)});
  }
  const D3D12_RESOURCE_DESC d = output->GetDesc();
  GuideConstants c = {};
  c.size[0] = width;
  c.size[1] = height;
  c.output_size[0] = static_cast<uint32_t>(d.Width);
  c.output_size[1] = d.Height;
  c.guide = static_cast<uint32_t>(guide);
  c.given = (guide == 6 || guide == 8) && change != nullptr ? 1 : 0;
  D3D12_RESOURCE_BARRIER uav = {};
  uav.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  uav.UAV.pResource = output;
  list->ResourceBarrier(1, &uav);
  ID3D12DescriptorHeap* heaps[] = {g_pass.heap.Get()};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(g_pass.root.Get());
  list->SetPipelineState(g_pass.show.Get());
  list->SetComputeRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
  list->SetComputeRootDescriptorTable(
      1, {g_pass.heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(set) * kSetSize * g_pass.increment});
  list->Dispatch((c.output_size[0] + 7) / 8, (c.output_size[1] + 7) / 8, 1);
  list->ResourceBarrier(1, &uav);
}

}  // namespace npcmotion::rr::guides
