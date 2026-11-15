// SPDX-License-Identifier: MIT

#include "sun_pass.hpp"

#include "compute.hpp"
#include "kSunPS.h"
#include "kSunVS.h"

namespace ff7rt::sun {

DXGI_FORMAT TargetFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS: return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R8G8_TYPELESS: return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default: return format;
  }
}

bool Pass::Initialize(ID3D12Device* device, std::string* error) {
  device_ = device;
  // Root signature (sun_shadow.hlsl, PIXEL): t0-t2 one-descriptor tables (the game's scene depth, G-buffer A and B),
  // t3 the TLAS, t4-t6 records, UV soup and masks as root views, b1 the game's View, b2 its DeferredLightUniforms,
  // b0 space99 our constants. The game's descriptors are its own: volatile.
  D3D12_DESCRIPTOR_RANGE1 ranges[3] = {};
  for (UINT i = 0; i < 3; ++i)
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0};
  D3D12_ROOT_PARAMETER1 params[10] = {};
  for (UINT i = 0; i < 3; ++i) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[i].DescriptorTable = {1, &ranges[i]};
    params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  }
  for (UINT i = 3; i < 7; ++i) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[i].Descriptor = {i, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE};
    params[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  }
  params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  params[7].Descriptor = {1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
  params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  params[8].Descriptor = {2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE};
  params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[9].Constants = {0, 99, 8};
  params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc = {};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
  desc.Desc_1_1.NumParameters = 10;
  desc.Desc_1_1.pParameters = params;
  desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                        D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                        D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
  ID3DBlob* blob = nullptr;
  ID3DBlob* message = nullptr;
  if (FAILED(D3D12SerializeVersionedRootSignature(&desc, &blob, &message))) {
    *error = std::string("sun pass root signature: ") +
             (message != nullptr ? static_cast<const char*>(message->GetBufferPointer()) : "serialize failed");
    compute::Release(message);
    return false;
  }
  const HRESULT hr =
      device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_));
  blob->Release();
  if (FAILED(hr)) {
    *error = "the sun pass root signature failed";
    return false;
  }
  const D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kTargets, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets_)))) {
    *error = "the sun pass render target heap failed";
    return false;
  }
  target_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  // The pipeline of the game's own format now, so the first frame does not wait for it.
  return PipelineFor(DXGI_FORMAT_B8G8R8A8_UNORM, error) != nullptr;
}

void Pass::Shutdown() {
  for (auto& [format, pipeline] : pipelines_) compute::Release(pipeline);
  pipelines_.clear();
  compute::Release(root_);
  compute::Release(targets_);
  root_ = nullptr;
  targets_ = nullptr;
  for (Target& t : views_) t = Target{};
}

ID3D12PipelineState* Pass::PipelineFor(DXGI_FORMAT format, std::string* why) {
  for (const auto& [f, pipeline] : pipelines_)
    if (f == format) return pipeline;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = root_;
  pso.VS = {kSunVS, sizeof(kSunVS)};
  pso.PS = {kSunPS, sizeof(kSunPS)};
  pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN;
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
    *why = "no sun pass pipeline for format " + std::to_string(static_cast<int>(format));
    pipelines_.push_back({format, nullptr});  // not again
    return nullptr;
  }
  pipelines_.push_back({format, pipeline});
  return pipeline;
}

D3D12_CPU_DESCRIPTOR_HANDLE Pass::TargetFor(ID3D12Resource* texture, DXGI_FORMAT format) {
  D3D12_CPU_DESCRIPTOR_HANDLE handle = targets_->GetCPUDescriptorHandleForHeapStart();
  for (uint32_t i = 0; i < kTargets; ++i)
    if (views_[i].texture == texture && views_[i].format == format) {
      handle.ptr += size_t{i} * target_increment_;
      return handle;
    }
  // A new view in the next slot (a list recorded earlier with the slot's old view has its handle's contents copied
  // at OMSetRenderTargets, so the slot can be written now).
  const uint32_t i = next_view_;
  next_view_ = (next_view_ + 1) % kTargets;
  handle.ptr += size_t{i} * target_increment_;
  D3D12_RENDER_TARGET_VIEW_DESC rtv = {};
  rtv.Format = format;
  rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
  device_->CreateRenderTargetView(texture, &rtv, handle);
  views_[i] = {texture, format};
  return handle;
}

bool Pass::Record(ID3D12GraphicsCommandList* list, const Inputs& in, const GameState& game, std::string* why) {
  if (root_ == nullptr || in.attenuation == nullptr) {
    *why = "no sun pass";
    return false;
  }
  const D3D12_RESOURCE_DESC desc = in.attenuation->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1) {
    *why = "the light attenuation texture is not a plain 2D texture";
    return false;
  }
  const DXGI_FORMAT format = TargetFormat(desc.Format);
  ID3D12PipelineState* pipeline = PipelineFor(format, why);
  if (pipeline == nullptr) return false;
  const D3D12_CPU_DESCRIPTOR_HANDLE target = TargetFor(in.attenuation, format);

  if (in.attenuation_state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    compute::Transition(list, in.attenuation, in.attenuation_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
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
  list->SetGraphicsRootConstantBufferView(8, in.light);
  float constants[8] = {in.normal_bias, in.normal_scale, in.light_bias, in.hair_bias, 0, 0, 0, 0};
  list->SetGraphicsRoot32BitConstants(9, 8, constants, 0);
  list->SetPipelineState(pipeline);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(3, 1, 0, 0);
  if (in.attenuation_state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    compute::Transition(list, in.attenuation, D3D12_RESOURCE_STATE_RENDER_TARGET, in.attenuation_state);

  // The game's state back.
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

}  // namespace ff7rt::sun
