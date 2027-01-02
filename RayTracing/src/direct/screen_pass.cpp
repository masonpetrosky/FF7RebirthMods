// SPDX-License-Identifier: MIT

#include "direct/screen_pass.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

#include "capture/native_leaf.hpp"
#include "gpu/compute.hpp"
#include "kAoPS.h"
#include "kLampPatternPS.h"
#include "kLocalCompositePS.h"
#include "kLocalShadowPS.h"
#include "kSectionArrival.h"
#include "kSectionEmissive.h"
#include "kSectionEmissiveUav.h"
#include "kSectionMeans.h"
#include "kSunPS.h"
#include "kSunVS.h"
#include "lamps/lamp_pattern.h"

namespace ff7rt::screen {

namespace {

const char* KindName(Kind kind) {
  switch (kind) {
    case Kind::kSun:
      return "sun";
    case Kind::kAo:
      return "AO";
    case Kind::kLocal:
      return "local shadow";
    case Kind::kLocalComposite:
      return "local shadow composite";
  }
  return "screen";
}

}  // namespace

void RestoreGame(ID3D12GraphicsCommandList* list, const GameState& game, bool restore_viewports,
                 bool restore_scissors) {
  if (restore_viewports && game.viewport_count > 0) list->RSSetViewports(game.viewport_count, game.viewports);
  if (restore_scissors && game.scissor_count > 0) list->RSSetScissorRects(game.scissor_count, game.scissors);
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
        case GameState::RootArg::Kind::kCbv:
          list->SetGraphicsRootConstantBufferView(i, a.value);
          break;
        case GameState::RootArg::Kind::kSrv:
          list->SetGraphicsRootShaderResourceView(i, a.value);
          break;
        case GameState::RootArg::Kind::kUav:
          list->SetGraphicsRootUnorderedAccessView(i, a.value);
          break;
        case GameState::RootArg::Kind::kConstants:
          if (!a.constants.empty())
            list->SetGraphicsRoot32BitConstants(i, static_cast<UINT>(a.constants.size()), a.constants.data(), 0);
          break;
        case GameState::RootArg::Kind::kNone:
          break;
      }
    }
  }
  if (game.pipeline != nullptr) list->SetPipelineState(game.pipeline);
  if (game.topology != D3D_PRIMITIVE_TOPOLOGY_UNDEFINED) list->IASetPrimitiveTopology(game.topology);
}

DXGI_FORMAT TargetFormat(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
      return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
      return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R16G16_TYPELESS:
      return DXGI_FORMAT_R16G16_FLOAT;
    case DXGI_FORMAT_R8G8_TYPELESS:
      return DXGI_FORMAT_R8G8_UNORM;
    case DXGI_FORMAT_R8_TYPELESS:
      return DXGI_FORMAT_R8_UNORM;
    case DXGI_FORMAT_R16_TYPELESS:
      return DXGI_FORMAT_R16_FLOAT;
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
      return DXGI_FORMAT_R32G32B32A32_FLOAT;
    default:
      return format;
  }
}

// Bits 5 and 13 of the sun's and the lamps' flags: G-buffer D is bound; hair's highlight is ours, with C bound too
// (hair_gleam.hlsli).
static uint32_t HairBits(const Inputs& in) {
  return in.gbuffer_d.ptr == 0 ? 0u : in.gbuffer_c.ptr == 0 || !in.hair_gleam ? 1u << 5 : 1u << 5 | 1u << 13;
}

// Bits 8-12 of the sun's and the lamps' flags and of the AO's trace mask (surface_rays.hlsli, PassRaysOf).
static uint32_t BodyBits(const Inputs& in) {
  return (std::min(in.skin_rays_shift, 3u) << 8) | (in.skin_white ? 1u << 10 : 0u) | (std::min(in.pairs, 3u) << 11);
}

void PackConstants(const Inputs& in, uint32_t constants[kConstants]) {
  memset(constants, 0, sizeof(uint32_t) * kConstants);
  if (in.kind == Kind::kSun) {
    const float biases[3] = {in.normal_bias, in.normal_scale, in.light_bias};
    memcpy(constants, biases, sizeof(biases));
    constants[3] = HairWord(in.hair_bias, in.hair_lets);
    constants[8] = (in.sun_disc ? (in.shadow_pair ? 5u : 1u) : 0u) | (in.sun_scaled ? 2u : 0u) |
                   (in.level_map != nullptr ? (in.level_alone ? 24u : 8u) : 0u) | HairBits(in) | BodyBits(in);
    constants[9] = in.sun_frame;
    constants[12] = in.leaf_positions ? in.leaf_limit : 0;
    constants[10] = in.sample_cell;
    constants[11] = in.section_slots;
  } else if (in.kind == Kind::kLocal || in.kind == Kind::kLocalComposite) {
    const float biases[3] = {in.normal_bias, in.normal_scale, in.light_bias};
    memcpy(constants, biases, sizeof(biases));
    constants[3] = HairWord(in.hair_bias, in.hair_lets);
    constants[8] = (in.local_soft ? (in.shadow_pair ? 5u : 1u) : 0u) | HairBits(in) | BodyBits(in);
    constants[9] = in.local_frame;
    memcpy(constants + 10, &in.local_clearance, 4);
    memcpy(constants + 15, &in.local_sure_light, 4);
  } else {
    memcpy(constants + 0, &in.ao_normal_bias, 4);
    memcpy(constants + 1, &in.ao_normal_scale, 4);
    constants[2] = (in.ao_rays & 0x7FFFu) | (in.ao_white ? 0x8000u : 0u) | (in.ao_frame << 16);
    memcpy(constants + 3, &in.ao_radius, 4);
    memcpy(constants + 8, &in.ao_strength, 4);
    memcpy(constants + 9, &in.ao_power, 4);
    constants[10] = in.sample_cell;
    constants[11] = in.section_slots;
    memcpy(constants + 12, &in.ao_probe_spacing_factor, 4);
    memcpy(constants + 13, in.ao_probe_spacings, 12);
    memcpy(constants + 16, in.ao_probe_reach, 12);
    constants[19] = (in.ao_trace_mask & 0xFFu) | BodyBits(in) | HairLetsByte(in.hair_lets);
    memcpy(constants + 20, in.ao_probe_z_shift, 12);
  }
  memcpy(constants + 5, in.alpha_limits, sizeof(in.alpha_limits));
}

bool Pass::Initialize(ID3D12Device* device, std::string* error) {
  device_ = device;
  // Root signature (sun_shadow.hlsl and ao.hlsl, PIXEL): t0-t2 one-descriptor tables (the game's scene depth, G-buffer
  // A and B), t3 the TLAS, t4-t6 records, UV soup and masks as root views, b1 the game's View, b2 its
  // DeferredLightUniforms (the sun's; the AO reads none), b0 space99 our constants; then the sections' sampling (stage
  // 4): t7 a one-descriptor table (the game's G-buffer C), t8 a root view (the local shadows' composite: its rows), u2
  // the sections' slots; then u3 the scene's fit (scene_fit.hpp), u5 the albedo records and t9 the sky's buffer (the
  // sun's: the level's shadow map in it); t10 a one-descriptor table (the game's G-buffer D, for hair). The game's
  // descriptors are its own: volatile.
  constexpr UINT kRegisters[5] = {0, 1, 2, 7, 10};
  D3D12_DESCRIPTOR_RANGE1 ranges[5] = {};
  for (UINT i = 0; i < 5; ++i)
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 kRegisters[i],
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
  const auto pixel = D3D12_SHADER_VISIBILITY_PIXEL;
  std::vector<D3D12_ROOT_PARAMETER1> params;
  for (UINT i = 0; i < 3; ++i) params.push_back(compute::RootTable(&ranges[i], pixel));
  for (UINT i = 3; i < 7; ++i)
    params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0,
                                       D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(compute::RootConstants(0, 99, kConstants, pixel));
  params.push_back(compute::RootTable(&ranges[3], pixel));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 8, 0,
                                     D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  // u5 the albedo records (the sections' sampling learns an environment mesh's colour into them: learned_albedo.hlsli).
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 5, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 9, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  params.push_back(compute::RootTable(&ranges[4], pixel));
  params.push_back(
      compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 11, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel));
  leaf::Append(params);
  root_ = compute::MakeRootSignature(device, params, "screen pass", error,
                                     D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                                         D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                                         D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS,
                                     &leaf::sampler);
  if (root_ == nullptr) return false;
  pattern_root_ = compute::MakeRootSignature(
      device,
      {compute::RootTable(&ranges[0], pixel),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE, pixel),
       compute::RootConstants(0, 0, 7, pixel)},
      "lamp pattern", error);
  if (pattern_root_ == nullptr) return false;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pattern = {};
  pattern.pRootSignature = pattern_root_;
  pattern.VS = {kSunVS, sizeof(kSunVS)};
  pattern.PS = {kLampPatternPS, sizeof(kLampPatternPS)};
  pattern.SampleMask = 0xFFFFFFFFu;
  pattern.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  pattern.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  pattern.RasterizerState.DepthClipEnable = TRUE;
  pattern.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  pattern.SampleDesc.Count = 1;
  if (FAILED(device->CreateGraphicsPipelineState(&pattern, IID_PPV_ARGS(&pattern_pso_)))) {
    *error = "no lamp pattern pipeline";
    return false;
  }
  const D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kTargets, D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
                                           0};
  if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&targets_)))) {
    *error = "the screen pass render target heap failed";
    return false;
  }
  target_increment_ = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  // Pre-lamp SceneColor emissive sampling compute pass (section_albedo.hlsl SampleEmissiveCS): t0 Depth table (game's
  // already-bound heap), t1 SceneColorRows root SRV, t3 TLAS, t4-t6 alpha buffers, t8 AlbedoRecords, u2 SectionAlbedo,
  // u3 Fit, b1 View, b0 space99 9 constants.
  D3D12_DESCRIPTOR_RANGE1 em_depth = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
      1,
      0,
      0,
      D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
      0};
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
  // Zero-copy PathTraced emissive + section-albedo pass (section_albedo.hlsl SampleEmissiveUavCS):
  // t0 Depth, t2 GBufferB, t7 GBufferC, u4 SceneColorUav (1-descriptor tables on game's already-bound heap),
  // t3 TLAS, t4-t6 alpha buffers, u5 AlbedoRecords (an environment mesh's colour learned into them), u2 SectionAlbedo,
  // u3 Fit, b1 View, b0 space99 9 constants.
  D3D12_DESCRIPTOR_RANGE1 em_uav_ranges[4] = {
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 2, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 7, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
      {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 4, 0,
       D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0},
  };
  emissive_uav_root_ = compute::MakeRootSignature(
      device,
      {compute::RootTable(&em_uav_ranges[0]), compute::RootTable(&em_uav_ranges[1]),
       compute::RootTable(&em_uav_ranges[2]), compute::RootTable(&em_uav_ranges[3]),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 3, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 4, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 5, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 6, 0, srv_static),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 5, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, volatile_data),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, volatile_data), compute::RootConstants(0, 99, 9)},
      "section emissive UAV", error);
  if (emissive_uav_root_ == nullptr) return false;
  emissive_uav_pso_ = compute::MakePipeline(device, emissive_uav_root_, kSectionEmissiveUav,
                                            sizeof(kSectionEmissiveUav), "section emissive UAV", error);
  if (emissive_uav_pso_ == nullptr) return false;
  arrival_pso_ = compute::MakePipeline(device, emissive_uav_root_, kSectionArrival, sizeof(kSectionArrival),
                                       "section arrival", error);
  if (arrival_pso_ == nullptr) return false;
  arrival_means_ = compute::MakePipeline(device, emissive_uav_root_, kSectionMeans, sizeof(kSectionMeans),
                                         "environment colour means", error);
  if (arrival_means_ == nullptr) return false;
  // The pipelines of the game's own formats now, so the first frame does not wait for them.
  return PipelineFor(Kind::kSun, DXGI_FORMAT_B8G8R8A8_UNORM, error) != nullptr &&
         PipelineFor(Kind::kAo, DXGI_FORMAT_R8_UNORM, error) != nullptr &&
         PipelineFor(Kind::kLocal, DXGI_FORMAT_B8G8R8A8_UNORM, error) != nullptr &&
         PipelineFor(Kind::kLocalComposite, DXGI_FORMAT_R16G16B16A16_FLOAT, error) != nullptr;
}

void Pass::Shutdown() {
  for (Pipeline& p : pipelines_) compute::Release(p.pso);
  pipelines_.clear();
  compute::Release(pattern_pso_);
  compute::Release(pattern_root_);
  compute::Release(emissive_pso_);
  compute::Release(emissive_root_);
  compute::Release(arrival_means_);
  arrival_means_ = nullptr;
  compute::Release(arrival_pso_);
  arrival_pso_ = nullptr;
  compute::Release(emissive_uav_pso_);
  compute::Release(emissive_uav_root_);
  compute::Release(emissive_rows_);
  for (ID3D12Resource* r : old_emissive_rows_) compute::Release(r);
  old_emissive_rows_.clear();
  emissive_pso_ = nullptr;
  emissive_root_ = nullptr;
  emissive_uav_pso_ = nullptr;
  emissive_uav_root_ = nullptr;
  emissive_rows_ = nullptr;
  emissive_rows_bytes_ = 0;
  compute::Release(local_rt_);
  for (ID3D12Resource* r : old_local_rts_) compute::Release(r);
  old_local_rts_.clear();
  local_rt_ = nullptr;
  local_rt_width_ = local_rt_height_ = 0;
  local_rt_format_ = DXGI_FORMAT_UNKNOWN;
  compute::Release(local_rows_);
  for (ID3D12Resource* r : old_local_rows_) compute::Release(r);
  old_local_rows_.clear();
  local_rows_ = nullptr;
  local_rows_bytes_ = 0;
  compute::Release(root_);
  compute::Release(targets_);
  root_ = nullptr;
  targets_ = nullptr;
}

ID3D12Resource* Pass::EmissiveRowsFor(uint64_t bytes) {
  if (emissive_rows_ != nullptr && bytes <= emissive_rows_bytes_) return emissive_rows_;
  ID3D12Resource* made = compute::MakeBuffer(device_, D3D12_HEAP_TYPE_DEFAULT, bytes,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) return nullptr;
  made->SetName(L"FF7RT scene color rows and environment sums");
  if (emissive_rows_ != nullptr) old_emissive_rows_.push_back(emissive_rows_);
  emissive_rows_ = made;
  emissive_rows_bytes_ = bytes;
  return made;
}

ID3D12Resource* Pass::LocalRtFor(uint32_t width, uint32_t height, DXGI_FORMAT format) {
  if (local_rt_ != nullptr && local_rt_width_ == width && local_rt_height_ == height && local_rt_format_ == format)
    return local_rt_;
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = format;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  D3D12_CLEAR_VALUE clear = {};
  clear.Format = format;
  ID3D12Resource* made = nullptr;
  if (FAILED(device_->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                              &clear, IID_PPV_ARGS(&made))))
    return nullptr;
  made->SetName(L"FF7RT local light temp RT");
  if (local_rt_ != nullptr) old_local_rts_.push_back(local_rt_);
  local_rt_ = made;
  local_rt_width_ = width;
  local_rt_height_ = height;
  local_rt_format_ = format;
  return made;
}

ID3D12Resource* Pass::LocalRowsFor(uint64_t bytes) {
  if (local_rows_ != nullptr && bytes <= local_rows_bytes_) return local_rows_;
  ID3D12Resource* made = compute::MakeBuffer(device_, D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_NONE,
                                             D3D12_RESOURCE_STATE_COMMON);
  if (made == nullptr) return nullptr;
  made->SetName(L"FF7RT local light rows");
  if (local_rows_ != nullptr) old_local_rows_.push_back(local_rows_);
  local_rows_ = made;
  local_rows_bytes_ = bytes;
  return made;
}

bool Pass::RecordEmissive(ID3D12GraphicsCommandList* list, const Inputs& in, ID3D12Resource* scene_color,
                          D3D12_RESOURCE_STATES scene_color_state, float inv_pre_exposure, uint32_t emissive_cell,
                          const ReadsRows& also) {
  if (emissive_root_ == nullptr || emissive_pso_ == nullptr || scene_color == nullptr || in.depth.ptr == 0 ||
      in.tlas == 0 || in.records == 0 || in.uv_soup == 0 || in.masks == 0 || in.albedo_records == 0 ||
      in.sections == 0 || in.fit == 0 || in.view == 0 || in.section_slots == 0 || !(inv_pre_exposure > 0.0f) ||
      emissive_cell == 0xFFFFFFFFu)
    return false;
  const D3D12_RESOURCE_DESC desc = scene_color->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
      desc.DepthOrArraySize != 1 ||
      (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS) ||
      desc.Width == 0 || desc.Height == 0 || desc.Width > 0xFFFF || desc.Height > 0xFFFF)
    return false;
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const uint32_t pitch =
      (width * 8 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  // Allow a cut in the same view without allocating a second buffer just for the environment sums.
  ID3D12Resource* rows = EmissiveRowsFor(std::max(uint64_t{pitch} * height, uint64_t{in.alpha_limits[0]} * 16));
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
  uint32_t constants[9] = {in.alpha_limits[0],
                           in.alpha_limits[1],
                           in.alpha_limits[2],
                           emissive_cell,
                           in.section_slots,
                           0,
                           pitch,
                           width | (height << 16),
                           0};
  memcpy(constants + 8, &inv_pre_exposure, 4);
  list->SetComputeRoot32BitConstants(10, 9, constants, 0);
  const uint32_t gw = (width + 3) / 4, gh = (height + 3) / 4;
  list->Dispatch((gw + 7) / 8, (gh + 7) / 8, 1);
  compute::UavBarrier(list);
  if (also) also(rows->GetGPUVirtualAddress(), pitch, width, height);
  compute::Transition(list, rows, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  return true;
}

bool Pass::RecordEnvironmentAtCut(ID3D12GraphicsCommandList* list, const EmissiveUavInputs& in) {
  return RecordMaterials(list, in, true);
}

bool Pass::RecordEmissiveUav(ID3D12GraphicsCommandList* list, const EmissiveUavInputs& in) {
  return RecordMaterials(list, in, false);
}

bool Pass::RecordMaterials(ID3D12GraphicsCommandList* list, const EmissiveUavInputs& in, bool at_cut) {
  ID3D12PipelineState* pso = at_cut ? arrival_pso_ : emissive_uav_pso_;
  if (emissive_uav_root_ == nullptr || pso == nullptr || in.depth.ptr == 0 || in.gbuffer_b.ptr == 0 ||
      in.gbuffer_c.ptr == 0 || in.tlas == 0 || in.records == 0 || in.uv_soup == 0 || in.masks == 0 ||
      in.albedo_records == 0 || in.fit == 0 || in.view == 0 || in.width == 0 || in.height == 0)
    return false;
  if (!at_cut &&
      (in.scene_color.ptr == 0 || in.sections == 0 || in.section_slots == 0 || !(in.inv_pre_exposure > 0.0f) ||
       in.emissive_cell == 0xFFFFFFFFu || (!in.sample_emissive && !in.sample_albedo)))
    return false;
  // At a cut u2 holds sums for the environment. RecordEmissive finishes reading the rows before returning
  // them to COMMON. Reuse that scratch buffer between passes without touching the character sections.
  const uint32_t records = in.alpha_limits[0];
  ID3D12Resource* sums = nullptr;
  if (at_cut) {
    if (records == 0 || records > 256u * D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION) return false;
    sums = EmissiveRowsFor(uint64_t{records} * 16);
    if (sums == nullptr) return false;
    compute::Transition(list, sums, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  }
  list->SetComputeRootSignature(emissive_uav_root_);
  list->SetComputeRootDescriptorTable(0, in.depth);
  list->SetComputeRootDescriptorTable(1, in.gbuffer_b);
  list->SetComputeRootDescriptorTable(2, in.gbuffer_c);
  if (!at_cut) list->SetComputeRootDescriptorTable(3, in.scene_color);
  list->SetComputeRootShaderResourceView(4, in.tlas);
  list->SetComputeRootShaderResourceView(5, in.records);
  list->SetComputeRootShaderResourceView(6, in.uv_soup);
  list->SetComputeRootShaderResourceView(7, in.masks);
  list->SetComputeRootUnorderedAccessView(8, in.albedo_records);
  list->SetComputeRootUnorderedAccessView(9, at_cut ? sums->GetGPUVirtualAddress() : in.sections);
  list->SetComputeRootUnorderedAccessView(10, in.fit);
  list->SetComputeRootConstantBufferView(11, in.view);
  const uint32_t grid = at_cut ? 8u : 4u;
  const uint32_t flags = (in.sample_emissive ? 1u : 0u) | (in.sample_albedo ? 2u : 0u);
  uint32_t constants[9] = {in.alpha_limits[0],
                           in.alpha_limits[1],
                           in.alpha_limits[2],
                           at_cut ? grid : in.emissive_cell,
                           in.section_slots,
                           in.albedo_subcell,
                           flags,
                           (in.width & 0xFFFFu) | ((in.height & 0xFFFFu) << 16),
                           0};
  memcpy(constants + 8, &in.inv_pre_exposure, 4);
  list->SetComputeRoot32BitConstants(12, 9, constants, 0);
  const uint32_t groups = (records + 255u) / 256u;
  if (at_cut) {
    list->SetPipelineState(arrival_means_);
    list->SetComputeRoot32BitConstant(12, 0, 3);
    list->Dispatch(groups, 1u, 1u);
    compute::UavBarrier(list);
    list->SetComputeRoot32BitConstant(12, grid, 3);
  }
  list->SetPipelineState(pso);
  const uint32_t gw = (in.width + grid - 1) / grid, gh = (in.height + grid - 1) / grid;
  list->Dispatch((gw + 7u) / 8u, (gh + 7u) / 8u, 1u);
  compute::UavBarrier(list);
  if (at_cut) {
    list->SetPipelineState(arrival_means_);
    list->Dispatch(groups, 1u, 1u);
    compute::UavBarrier(list);
    compute::Transition(list, sums, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
  }
  return true;
}

void Pass::RecordLampPattern(ID3D12GraphicsCommandList* list, const GameState& game, D3D12_GPU_DESCRIPTOR_HANDLE source,
                             D3D12_GPU_VIRTUAL_ADDRESS target, const float axis[3], const float tangent[3],
                             uint32_t key) {
  const D3D12_VIEWPORT viewport = {0, 0, FF7RT_PATTERN_EDGE, FF7RT_PATTERN_EDGE, 0, 1};
  const D3D12_RECT rect = {0, 0, FF7RT_PATTERN_EDGE, FF7RT_PATTERN_EDGE};
  list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
  list->RSSetViewports(1, &viewport);
  list->RSSetScissorRects(1, &rect);
  list->SetPipelineState(pattern_pso_);
  list->SetGraphicsRootSignature(pattern_root_);
  list->SetGraphicsRootDescriptorTable(0, source);
  list->SetGraphicsRootUnorderedAccessView(1, target);
  list->SetGraphicsRoot32BitConstants(2, 3, axis, 0);
  list->SetGraphicsRoot32BitConstant(2, key, 3);
  list->SetGraphicsRoot32BitConstants(2, 3, tangent, 4);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(3, 1, 0, 0);
  RestoreGame(list, game, true, true);
}

ID3D12PipelineState* Pass::PipelineFor(Kind kind, DXGI_FORMAT format, std::string* why) {
  for (const Pipeline& p : pipelines_)
    if (p.kind == kind && p.format == format) return p.pso;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = root_;
  pso.VS = {kSunVS, sizeof(kSunVS)};
  switch (kind) {
    case Kind::kSun:
      pso.PS = {kSunPS, sizeof(kSunPS)};
      pso.BlendState.RenderTarget[0].RenderTargetWriteMask =
          D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN;
      break;
    case Kind::kAo:
      pso.PS = {kAoPS, sizeof(kAoPS)};
      pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED;
      break;
    case Kind::kLocal:
      pso.PS = {kLocalShadowPS, sizeof(kLocalShadowPS)};
      pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
      break;
    case Kind::kLocalComposite:
      pso.PS = {kLocalCompositePS, sizeof(kLocalCompositePS)};
      pso.BlendState.RenderTarget[0].BlendEnable = TRUE;
      pso.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
      pso.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
      pso.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
      pso.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
      pso.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
      pso.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
      pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
      break;
  }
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
    *why =
        std::string("no ") + KindName(kind) + " pass pipeline for format " + std::to_string(static_cast<int>(format));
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
  const char* texture_name = in.kind == Kind::kAo ? "the AO texture" : "the light attenuation texture";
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
  const bool narrow_scissor = !in.own_rect && in.own_scissor && game.scissor_count > 0 &&
                              in.scissor.right > in.scissor.left && in.scissor.bottom > in.scissor.top;

  if (in.own_rect) {
    const D3D12_RECT scissor = {static_cast<LONG>(in.viewport.TopLeftX), static_cast<LONG>(in.viewport.TopLeftY),
                                static_cast<LONG>(in.viewport.TopLeftX + in.viewport.Width),
                                static_cast<LONG>(in.viewport.TopLeftY + in.viewport.Height)};
    list->RSSetViewports(1, &in.viewport);
    list->RSSetScissorRects(1, &scissor);
  } else if (narrow_scissor) {
    list->RSSetScissorRects(1, &in.scissor);
  }
  if (in.target_state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    compute::Transition(list, in.target, in.target_state, D3D12_RESOURCE_STATE_RENDER_TARGET);
  ID3D12Resource* const level_map = in.kind == Kind::kSun ? in.level_map : nullptr;
  if (level_map != nullptr)
    compute::Transition(list, level_map, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
  list->OMSetRenderTargets(1, &target, FALSE, nullptr);
  list->SetGraphicsRootSignature(root_);
  leaf::Pass native(list);
  if (in.kind == Kind::kSun)
    native.Bind(2,
                {in.depth, in.gbuffer_a, in.gbuffer_b, in.gbuffer_c.ptr != 0 ? in.gbuffer_c : in.gbuffer_b,
                 in.gbuffer_d.ptr != 0 ? in.gbuffer_d : in.gbuffer_b},
                18, in.leaf_positions != 0);
  list->SetGraphicsRootDescriptorTable(0, native.Use(0, in.depth));
  list->SetGraphicsRootDescriptorTable(1, native.Use(1, in.gbuffer_a));
  list->SetGraphicsRootDescriptorTable(2, native.Use(2, in.gbuffer_b));
  list->SetGraphicsRootShaderResourceView(3, in.tlas);
  list->SetGraphicsRootShaderResourceView(4, in.records);
  list->SetGraphicsRootShaderResourceView(5, in.uv_soup);
  list->SetGraphicsRootShaderResourceView(6, in.masks);
  list->SetGraphicsRootConstantBufferView(7, in.view);
  list->SetGraphicsRootConstantBufferView(8, in.light != 0 ? in.light : in.view);  // the AO reads no b2: any buffer
  uint32_t constants[kConstants];
  PackConstants(in, constants);
  // Without G-buffer C or the sections' buffers no sampling (their parameters set all the same, never read).
  const bool section_pass = in.kind == Kind::kSun || in.kind == Kind::kAo;
  const bool sampling = section_pass && in.gbuffer_c.ptr != 0 && in.albedo_records != 0 && in.sections != 0;
  if (section_pass && !sampling) constants[10] = 0xFFFFFFFFu;
  list->SetGraphicsRoot32BitConstants(9, kConstants, constants, 0);
  list->SetGraphicsRootDescriptorTable(10, native.Use(3, in.gbuffer_c.ptr != 0 ? in.gbuffer_c : in.gbuffer_b));
  list->SetGraphicsRootShaderResourceView(11, in.records);  // the composite's rows: none read here
  list->SetGraphicsRootUnorderedAccessView(12, sampling ? in.sections : in.fit);
  list->SetGraphicsRootUnorderedAccessView(13, in.fit);
  list->SetGraphicsRootUnorderedAccessView(14, sampling ? in.albedo_records : in.fit);
  // (Without the map any buffer: nothing reads it then.)
  list->SetGraphicsRootShaderResourceView(15, level_map != nullptr ? level_map->GetGPUVirtualAddress() : in.records);
  list->SetGraphicsRootShaderResourceView(17, in.leaf_positions ? in.leaf_positions : in.records);
  list->SetGraphicsRootDescriptorTable(16, native.Use(4, in.gbuffer_d.ptr != 0 ? in.gbuffer_d : in.gbuffer_b));
  list->SetPipelineState(pipeline);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(3, 1, 0, 0);
  native.Finish();
  if (level_map != nullptr)
    compute::Transition(list, level_map, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  if (in.target_state != D3D12_RESOURCE_STATE_RENDER_TARGET)
    compute::Transition(list, in.target, D3D12_RESOURCE_STATE_RENDER_TARGET, in.target_state);

  RestoreGame(list, game, in.own_rect, in.own_rect || narrow_scissor);
  return true;
}

bool Pass::RecordLocalUnshadowed(ID3D12GraphicsCommandList* list, const Inputs& in, const GameState& game,
                                 ID3D12Resource* scene_color, const D3D12_RECT& box, const DrawCall& draw,
                                 std::string* why) {
  if (root_ == nullptr || scene_color == nullptr) {
    *why = "no screen pass or scene color";
    return false;
  }
  if (in.fit == 0 || in.view == 0 || in.light == 0) {
    *why = "missing fit, view or light buffer";
    return false;
  }
  if (game.render_target_count == 0 || game.render_targets[0].ptr == 0 || game.pipeline == nullptr) {
    *why = "no game SceneColor RTV or pipeline";
    return false;
  }
  const D3D12_RESOURCE_DESC desc = scene_color->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1 ||
      desc.DepthOrArraySize != 1 ||
      (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT && desc.Format != DXGI_FORMAT_R16G16B16A16_TYPELESS) ||
      desc.Width == 0 || desc.Height == 0 || desc.Width > 0xFFFF || desc.Height > 0xFFFF) {
    *why = "SceneColor is not a plain 2D R16G16B16A16_FLOAT texture";
    return false;
  }
  const uint32_t width = static_cast<uint32_t>(desc.Width), height = desc.Height;
  const LONG x0 = std::clamp<LONG>(box.left, 0, static_cast<LONG>(width));
  const LONG y0 = std::clamp<LONG>(box.top, 0, static_cast<LONG>(height));
  const LONG x1 = std::clamp<LONG>(box.right, x0, static_cast<LONG>(width));
  const LONG y1 = std::clamp<LONG>(box.bottom, y0, static_cast<LONG>(height));
  if (x1 <= x0 || y1 <= y0) {
    *why = "empty light box";
    return false;
  }
  const uint32_t box_w = static_cast<uint32_t>(x1 - x0), box_h = static_cast<uint32_t>(y1 - y0);
  const uint32_t row_pitch =
      (box_w * 8 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  const DXGI_FORMAT rt_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  ID3D12PipelineState* composite_pso = PipelineFor(Kind::kLocalComposite, rt_format, why);
  if (composite_pso == nullptr) return false;
  ID3D12Resource* temp_rt = LocalRtFor(width, height, rt_format);
  if (temp_rt == nullptr) {
    *why = "local light temp RT allocation failed";
    return false;
  }
  // (As large as the whole target: sized by its box, a lamp the camera walks toward asked for a larger one in every
  // frame, and the old ones are kept until the pass ends.)
  constexpr uint32_t kPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
  ID3D12Resource* rows = LocalRowsFor(uint64_t{(width * 8 + kPitch - 1) & ~(kPitch - 1)} * height);
  if (rows == nullptr) {
    *why = "local light row buffer allocation failed";
    return false;
  }

  const D3D12_RECT clamped_box = {x0, y0, x1, y1};
  const D3D12_CPU_DESCRIPTOR_HANDLE temp_rtv = TargetFor(temp_rt, rt_format);
  const float zero[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  // 1. Clear only the light's bounding box in our scratch RT and run the game's own light draw into it (keeping the
  //    game's exact root signature, descriptors, VB/IB, read-only DSV, depth bounds, viewport and scissor; restoring
  //    game.pipeline in case AtLightDraw / JudgeFit ran a compute pass right before us).
  list->ClearRenderTargetView(temp_rtv, zero, 1, &clamped_box);
  list->OMSetRenderTargets(1, &temp_rtv, FALSE, game.depth_stencil.ptr != 0 ? &game.depth_stencil : nullptr);
  list->SetPipelineState(game.pipeline);
  if (draw.indexed)
    list->DrawIndexedInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.vertex_offset,
                               draw.first_instance);
  else list->DrawInstanced(draw.index_count, draw.instance_count, draw.first_index, draw.first_instance);

  // 2. Copy only `clamped_box` from scratch RT into linear buffer `rows` so LocalCompositePS reads it via root SRV t8
  //    without switching descriptor heaps.
  auto barrier2 = [&](ID3D12Resource* a, D3D12_RESOURCE_STATES a0, D3D12_RESOURCE_STATES a1, ID3D12Resource* b,
                      D3D12_RESOURCE_STATES b0, D3D12_RESOURCE_STATES b1) {
    D3D12_RESOURCE_BARRIER barriers[2] = {};
    barriers[0].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[0].Transition = {a, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a0, a1};
    barriers[1].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barriers[1].Transition = {b, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, b0, b1};
    list->ResourceBarrier(2, barriers);
  };
  barrier2(temp_rt, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE, rows,
           D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION src = {};
  src.pResource = temp_rt;
  src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  src.SubresourceIndex = 0;
  D3D12_TEXTURE_COPY_LOCATION dst = {};
  dst.pResource = rows;
  dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  dst.PlacedFootprint.Offset = 0;
  dst.PlacedFootprint.Footprint = {rt_format, box_w, box_h, 1, row_pitch};
  const D3D12_BOX src_box = {static_cast<UINT>(x0), static_cast<UINT>(y0), 0,
                             static_cast<UINT>(x1), static_cast<UINT>(y1), 1};
  list->CopyTextureRegion(&dst, 0, 0, 0, &src, &src_box);
  barrier2(temp_rt, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET, rows,
           D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

  // 3. Additively composite lit, unshadowed pixels onto the game's SceneColor (RTV0).
  const bool narrow_scissor = game.scissor_count > 0;
  if (narrow_scissor) list->RSSetScissorRects(1, &clamped_box);
  list->OMSetRenderTargets(1, &game.render_targets[0], FALSE, nullptr);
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
  Inputs composite_in = in;
  composite_in.kind = Kind::kLocalComposite;
  uint32_t constants[kConstants];
  PackConstants(composite_in, constants);
  constants[4] = row_pitch;
  constants[11] = static_cast<uint32_t>(x0);
  constants[12] = static_cast<uint32_t>(y0);
  constants[13] = box_w;
  constants[14] = box_h;
  list->SetGraphicsRoot32BitConstants(9, kConstants, constants, 0);
  list->SetGraphicsRootDescriptorTable(10, in.gbuffer_c.ptr != 0 ? in.gbuffer_c : in.gbuffer_b);
  list->SetGraphicsRootShaderResourceView(11, rows->GetGPUVirtualAddress());
  list->SetGraphicsRootUnorderedAccessView(12, in.fit);
  list->SetGraphicsRootUnorderedAccessView(13, in.fit);
  list->SetGraphicsRootUnorderedAccessView(14, in.fit);  // the albedo records: none learned here
  list->SetGraphicsRootDescriptorTable(16, in.gbuffer_d.ptr != 0 ? in.gbuffer_d : in.gbuffer_b);
  list->SetPipelineState(composite_pso);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(3, 1, 0, 0);

  compute::Transition(list, rows, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON);
  RestoreGame(list, game, false, narrow_scissor);
  return true;
}

}  // namespace ff7rt::screen
