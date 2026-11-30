// SPDX-License-Identifier: MIT

#include "screen_pass.hpp"

#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kAoPS.h"
#include "kSectionEmissive.h"
#include "kSunPS.h"
#include "kSunVS.h"

namespace ff7rt::screen {

DXGI_FORMAT TargetFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R8G8_TYPELESS: return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R8_TYPELESS: return DXGI_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default: return format;
  }
}

void PackConstants(const Inputs& in, uint32_t constants[kConstants]) {
  memset(constants, 0, sizeof(uint32_t) * kConstants);
  if (in.kind == Kind::kSun) {
    const float biases[4] = {in.normal_bias, in.normal_scale, in.light_bias, in.hair_bias};
    memcpy(constants, biases, sizeof(biases));
    constants[8] = in.sun_disc ? 1u : 0u;
    constants[9] = in.sun_frame;
  } else {
    memcpy(constants + 0, &in.ao_normal_bias, 4);
    memcpy(constants + 1, &in.ao_normal_scale, 4);
    constants[2] = (in.ao_rays & 0x7FFFu) | (in.ao_white ? 0x8000u : 0u) | (in.ao_frame << 16);
    memcpy(constants + 3, &in.ao_radius, 4);
    memcpy(constants + 8, &in.ao_strength, 4);
    memcpy(constants + 9, &in.ao_power, 4);
    memcpy(constants + 12, &in.ao_probe_spacing_factor, 4);
    memcpy(constants + 13, in.ao_probe_spacings, 12);
    memcpy(constants + 16, in.ao_probe_reach, 12);
    constants[19] = in.ao_trace_mask;
    memcpy(constants + 20, in.ao_probe_z_shift, 12);
  }
  memcpy(constants + 5, in.alpha_limits, sizeof(in.alpha_limits));
  constants[10] = in.sample_cell;
  constants[11] = in.section_slots;
}

bool Pass::Initialize(ID3D12Device* device, std::string* error) {
  device_ = device;
  // Root signature (sun_shadow.hlsl and ao.hlsl, PIXEL): t0-t2 one-descriptor tables (the game's scene depth, G-buffer
  // A and B), t3 the TLAS, t4-t6 records, UV soup and masks as root views, b1 the game's View, b2 its
  // DeferredLightUniforms (the sun's; the AO reads none), b0 space99 our constants; then the sections' sampling (stage
  // 4): t7 a one-descriptor table (the game's G-buffer C), t8 the albedo records, u2 the sections' slots; then u3 the
  // scene's fit (scene_fit.hpp). The game's descriptors are its own: volatile.
  D3D12_DESCRIPTOR_RANGE1 ranges[4] = {};
  for (UINT i = 0; i < 4; ++i)
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i < 3 ? i : 7, 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0};
  const auto pixel = D3D12_SHADER_VISIBILITY_PIXEL;
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 3; ++i) params.push_back(compute::RootTable(&ranges[i], pixel));
  for (UINT i = 3; i < 7; ++i)
    params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0,
                                       D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, pixel));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(compute::RootConstants(0, 99, kConstants, pixel));
  params.push_back(compute::RootTable(&ranges[3], pixel));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 8, 0,
                                     D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  root_ = compute::MakeRootSignature(device, params, "screen pass", error,
                                     D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                                         D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                                         D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS);
  if (root_ == nullptr) return false;
  const D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kTargets, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets_)))) {
    *error = "the screen pass render target heap failed";
    return false;
  }
  target_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  // Pre-lamp SceneColor emissive sampling compute pass (section_albedo.hlsl SampleEmissiveCS): t0 Depth table (game's
  // already-bound heap), t1 SceneColorRows root SRV, t3 TLAS, t4-t6 alpha buffers, t8 AlbedoRecords, u2 SectionAlbedo,
  // u3 Fit, b1 View, b0 space99 9 constants.
  D3D12_DESCRIPTOR_RANGE1 em_depth = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
      D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0};
  const auto srv_static = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  const auto volatile_data = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  emissive_root_ = compute::MakeRootSignature(
      device,
      {compute::RootTable(&em_depth), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 3, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 4, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 6, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 8, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data), compute::RootConstants(0, 99, 9)},
      "section emissive", error);
  if (emissive_root_ == nullptr) return false;
  emissive_pso_ = compute::MakePipeline(device, emissive_root_, kSectionEmissive, sizeof(kSectionEmissive),
                                        "section emissive", error);
  if (emissive_pso_ == nullptr) return false;
  // The pipelines of the game's own formats now, so the first frame does not wait for them.
  return PipelineFor(Kind::kSun, DXGI_FORMAT_B8G8R8A8_UNORM, error) != nullptr &&
         PipelineFor(Kind::kAo, DXGI_FORMAT_R8_UNORM, error) != nullptr;
}

void Pass::Shutdown() {
  for (Pipeline& p : pipelines_) compute::Release(p.pso);
  pipelines_.clear();
  compute::Release(emissive_pso_);
  compute::Release(emissive_root_);
  compute::Release(emissive_rows_);
  for (ID3D12Resource* r : old_emissive_rows_) compute::Release(r);
  old_emissive_rows_.clear();
  emissive_pso_ = nullptr;
  emissive_root_ = nullptr;
  emissive_rows_ = nullptr;
  emissive_rows_bytes_ = 0;
  compute::Release(root_);
  compute::Release(targets_);
  root_ = nullptr;
  targets_ = nullptr;
}

ID3D12Resource* Pass::EmissiveRowsFor(uint64_t bytes) {
  if (emissive_rows_ != nullptr && bytes <= emissive_rows_bytes_) return emissive_rows_;
  ID3D12Resource* made = compute::MakeBuffer(device_, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_NONE,
                                             D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) return nullptr;
  made->SetName(L"FF7RT emissive scene color rows");
  if (emissive_rows_ != nullptr) old_emissive_rows_.push_back(emissive_rows_);
  emissive_rows_ = made;
  emissive_rows_bytes_ = bytes;
  return made;
}

bool Pass::RecordEmissive(ID3D12GraphicsCommandList* list, const Inputs& in, ID3D12Resource* scene_color,
                          D3D12_RESOURCE_STATES scene_color_state, float inv_pre_exposure, uint32_t emissive_cell) {
  if (emissive_root_ == nullptr || emissive_pso_ == nullptr || scene_color == nullptr || in.depth.ptr == 0 ||
      in.tlas == 0 || in.records == 0 || in.uv_soup == 0 || in.masks == 0 || in.albedo_records == 0 ||
      in.sections == 0 || in.fit == 0 || in.view == 0 || in.section_slots == 0 || !(inv_pre_exposure > 0.0f) ||
      emissive_cell == 0xFFFFFFFFu)
    return false;
  const D3D12_RESOURCE_DESC desc = scene_color->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 || desc.DepthOrArraySize != 1 ||
      (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS) ||
      desc.Width == 0 || desc.Height == 0 || desc.Width > 0xFFFF || desc.Height > 0xFFFF)
    return false;
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const uint32_t pitch =
      (width * 8 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  ID3D12Resource* rows = EmissiveRowsFor(uint64_t{pitch} * height);
  if (rows == nullptr) return false;
  auto barrier2 = [&](D3D12_RESOURCE_STATES s0, D3D12_RESOURCE_STATES s1, D3D12_RESOURCE_STATES r0,
                      D3D12_RESOURCE_STATES r1) {
    D3D12_RESOURCE_BARRIER b[2] = {};
    UINT n = 0;
    if (s0 != s1) {
      b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      b[n].Transition = {scene_color, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, s0, s1};
      ++n;
    }
    if (r0 != r1) {
      b[n].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      b[n].Transition = {rows, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, r0, r1};
      ++n;
    }
    if (n > 0) list->ResourceBarrier(n, b);
  };
  barrier2(scene_color_state, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON,
           D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION src = {};
  src.pResource = scene_color;
  src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  src.SubresourceIndex = 0;
  D3D12_TEXTURE_COPY_LOCATION dst = {};
  dst.pResource = rows;
  dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  dst.PlacedFootprint.Offset = 0;
  dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, pitch};
  list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  barrier2(D3D12_RESOURCE_STATE_COPY_SOURCE, scene_color_state, D3D12_RESOURCE_STATE_COPY_DEST,
           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  list->SetComputeRootSignature(emissive_root_);
  list->SetPipelineState(emissive_pso_);
  list->SetComputeRootDescriptorTable(0, in.depth);
  list->SetComputeRootShaderResourceView(1, rows->GetGPUVirtualAddress());
  list->SetComputeRootShaderResourceView(2, in.tlas);
  list->SetComputeRootShaderResourceView(3, in.records);
  list->SetComputeRootShaderResourceView(4, in.uv_soup);
  list->SetComputeRootShaderResourceView(5, in.masks);
  list->SetComputeRootShaderResourceView(6, in.albedo_records);
  list->SetComputeRootUnorderedAccessView(7, in.sections);
  list->SetComputeRootUnorderedAccessView(8, in.fit);
  list->SetComputeRootConstantBufferView(9, in.view);
  uint32_t constants[9] = {in.alpha_limits[0], in.alpha_limits[1], in.alpha_limits[2],
                           emissive_cell,      in.section_slots,   0,
                           pitch,              width | (height << 16), 0};
  memcpy(constants + 8, &inv_pre_exposure, 4);
  list->SetComputeRoot32BitConstants(10, 9, constants, 0);
  const uint32_t gw = (width + 3) / 4, gh = (height + 3) / 4;
  list->Dispatch((gw + 7) / 8, (gh + 7) / 8, 1);
  compute::UavBarrier(list);
  compute::Transition(list, rows, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

ID3D12PipelineState* Pass::PipelineFor(Kind kind, DXGI_FORMAT format, std::string* why) {
  for (const Pipeline& p : pipelines_)
    if (p.kind == kind && p.format == format) return p.pso;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = root_;
  pso.VS = {kSunVS, sizeof(kSunVS)};
  pso.PS = kind == Kind::kSun ? D3D12_SHADER_BYTECODE{kSunPS, sizeof(kSunPS)}
                              : D3D12_SHADER_BYTECODE{kAoPS, sizeof(kAoPS)};
  pso.BlendState.RenderTarget[0].RenderTargetWriteMask =
      static_cast<UINT8>(kind == Kind::kSun ? D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN
                                            : D3D12_COLOR_WRITE_ENABLE_RED);
  pso.SampleMask = 0xFFFFFFFFu;
  pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  pso.RasterizerState.DepthClipEnable = TRUE;
  pso.DepthStencilState.DepthEnable = FALSE;
  pso.DepthStencilState.StencilEnable = FALSE;
  pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  pso.NumRenderTargets = 1;
  pso.RTVFormats[0] = format;
  pso.SampleDesc.Count = 1;
  ID3D12PipelineState* pipeline = nullptr;
  if (FAILED(device_->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline)))) {
    *why = std::string("no ") + (kind == Kind::kSun ? "sun" : "AO") + " pass pipeline for format " +
           std::to_string(static_cast<int>(format));
    pipelines_.push_back({kind, format, nullptr});  // not again
    return nullptr;
  }
  pipelines_.push_back({kind, format, pipeline});
  return pipeline;
}

D3D12_CPU_DESCRIPTOR_HANDLE Pass::TargetFor(ID3D12Resource* texture, DXGI_FORMAT format) {
  // A new view every time, in the next slot of a ring: a view kept by the texture's pointer could outlive the texture
  // (the game makes new render targets when the resolution changes, and a new one can land at a freed one's address).
  // A list recorded earlier with the slot's old view has its contents copied at OMSetRenderTargets.
  D3D12_CPU_DESCRIPTOR_HANDLE handle = targets_->GetCPUDescriptorHandleForHeapStart();
  handle.ptr += size_t{next_view_} * target_increment_;
  next_view_ = (next_view_ + 1) % kTargets;
  D3D12_RENDER_TARGET_VIEW_DESC rtv = {};
  rtv.Format = format;
  rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
  device_->CreateRenderTargetView(texture, &rtv, handle);
  return handle;
}

bool Pass::Record(ID3D12GraphicsCommandList* list, const Inputs& in, const GameState& game, std::string* why) {
  const char* texture_name = in.kind == Kind::kSun ? "the light attenuation texture" : "the AO texture";
  if (root_ == nullptr || in.target == nullptr) {
    *why = "no screen pass";
    return false;
  }
  if (in.fit == 0) {
    *why = "no verdict on whether our scene fits the view";
    return false;
  }
  const D3D12_RESOURCE_DESC desc = in.target->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1) {
    *why = std::string(texture_name) + " is not a plain 2D texture";
    return false;
  }
  const DXGI_FORMAT format = TargetFormat(desc.Format);
  ID3D12PipelineState* pipeline = PipelineFor(in.kind, format, why);
  if (pipeline == nullptr) return false;
  if (in.own_rect && (game.viewport_count == 0 || game.scissor_count == 0)) {
    *why = "the draw's viewport or scissor was not set in its list, so it could not be put back";
    return false;
  }
  const D3D12_CPU_DESCRIPTOR_HANDLE target = TargetFor(in.target, format);

  if (in.own_rect) {
    const D3D12_RECT scissor = {static_cast<LONG>(in.viewport.TopLeftX), static_cast<LONG>(in.viewport.TopLeftY),
                                static_cast<LONG>(in.viewport.TopLeftX + in.viewport.Width),
                                static_cast<LONG>(in.viewport.TopLeftY + in.viewport.Height)};
    list->RSSetViewports(1, &in.viewport);
    list->RSSetScissorRects(1, &scissor);
  }
  if (in.target_state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    compute::Transition(list, in.target, in.target_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
  list->OMSetRenderTargets(1, &target, FALSE, nullptr);
  list->SetGraphicsRootSignature(root_);
  list->SetGraphicsRootDescriptorTable(0, in.depth);
  list->SetGraphicsRootDescriptorTable(1, in.gbuffer_a);
  list->SetGraphicsRootDescriptorTable(2, in.gbuffer_b);
  list->SetGraphicsRootShaderResourceView(3, in.tlas);
  list->SetGraphicsRootShaderResourceView(4, in.records);
  list->SetGraphicsRootShaderResourceView(5, in.uv_soup);
  list->SetGraphicsRootShaderResourceView(6, in.masks);
  list->SetGraphicsRootConstantBufferView(7, in.view);
  list->SetGraphicsRootConstantBufferView(8, in.light != 0 ? in.light : in.view);  // the AO reads no b2: any buffer
  uint32_t constants[kConstants];
  PackConstants(in, constants);
  // Without G-buffer C or the sections' buffers no sampling (their parameters set all the same, never read).
  const bool sampling = in.gbuffer_c.ptr != 0 && in.albedo_records != 0 && in.sections != 0;
  if (!sampling) constants[10] = 0xFFFFFFFFu;
  list->SetGraphicsRoot32BitConstants(9, kConstants, constants, 0);
  list->SetGraphicsRootDescriptorTable(10, sampling ? in.gbuffer_c : in.gbuffer_b);
  list->SetGraphicsRootShaderResourceView(11, sampling ? in.albedo_records : in.records);
  list->SetGraphicsRootUnorderedAccessView(12, sampling ? in.sections : in.records);
  list->SetGraphicsRootUnorderedAccessView(13, in.fit);
  list->SetPipelineState(pipeline);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(3, 1, 0, 0);
  if (in.target_state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    compute::Transition(list, in.target, D3D12_RESOURCE_STATE_RENDER_TARGET, in.target_state);

  // The game's state back.
  if (in.own_rect) {
    list->RSSetViewports(game.viewport_count, game.viewports);
    list->RSSetScissorRects(game.scissor_count, game.scissors);
  }
  list->OMSetRenderTargets(game.render_target_count, game.render_target_count != 0 ? game.render_targets : nullptr,
                           FALSE, game.depth_stencil.ptr != 0 ? &game.depth_stencil : nullptr);
  if (game.root_signature != nullptr) {
    list->SetGraphicsRootSignature(game.root_signature);
    for (UINT i = 0; i < game.args.size(); ++i) {
      const GameState::RootArg& a = game.args[i];
      switch (a.kind) {
        case GameState::RootArg::Kind::kTable:
          list->SetGraphicsRootDescriptorTable(i, D3D12_GPU_DESCRIPTOR_HANDLE{a.value});
          break;
        case GameState::RootArg::Kind::kCbv: list->SetGraphicsRootConstantBufferView(i, a.value); break;
        case GameState::RootArg::Kind::kSrv: list->SetGraphicsRootShaderResourceView(i, a.value); break;
        case GameState::RootArg::Kind::kUav: list->SetGraphicsRootUnorderedAccessView(i, a.value); break;
        case GameState::RootArg::Kind::kConstants:
          if (!a.constants.empty())
            list->SetGraphicsRoot32BitConstants(i, static_cast<UINT>(a.constants.size()), a.constants.data(), 0);
          break;
        case GameState::RootArg::Kind::kNone: break;
      }
    }
  }
  if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);
  if (game.topology != D3D_PRIMITIVE_TOPOLOGY_UNDEFINED) list->IASetPrimitiveTopology(game.topology);
  return true;
}

}  // namespace ff7rt::screen
