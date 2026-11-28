// SPDX-License-Identifier: MIT

#include "screen_pass.hpp"

#include <cstring>
#include <vector>

#include "compute.hpp"
#include "kAoPS.h"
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
  // The pipelines of the game's own formats now, so the first frame does not wait for them.
  return PipelineFor(Kind::kSun, DXGI_FORMAT_B8G8R8A8_UNORM, error) != nullptr &&
         PipelineFor(Kind::kAo, DXGI_FORMAT_R8_UNORM, error) != nullptr;
}

void Pass::Shutdown() {
  for (Pipeline& p : pipelines_) compute::Release(p.pso);
  pipelines_.clear();
  compute::Release(root_);
  compute::Release(targets_);
  root_ = nullptr;
  targets_ = nullptr;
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
