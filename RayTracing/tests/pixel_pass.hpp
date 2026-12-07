// The offline tests' check of our screen passes in game form (src/screen_pass.cpp) at a stand-in for the game's light
// draw (tests/fake_sun.hlsl), shared by tests/sun_shadow_test.cpp and tests/albedo_test.cpp.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#include "compute.hpp"
#include "gpu.hpp"
#include "kFakeSunPS.h"
#include "kFakeSunVS.h"
#include "screen_pass.hpp"

namespace ff7rt::test {

// The pass in game form against the compute form, and the game's draw after it. Two runs of the same command list,
// each with the stand-in for the game's light draw (tests/fake_sun.hlsl) set up as the game sets up its own (its root
// signature and every root argument, pipeline, topology, render target and depth, viewport and scissor), then its draw:
//   ours:      the game's texture (the light attenuation texture, B8G8R8A8, or the AO texture, R8) as the game left it
//              (`texture.start`), our pass (src/screen_pass.cpp), the draw;
//   reference: the texture already holding what our pass left in the first run, the draw.
// The texture after our pass is compared with the expected one (`texture.expected`) texel by texel, and the two
// pictures must be equal bit for bit (the game's state put back). `scissor` (when given) is the game's scissor at its
// draw: smaller than the texture, it shows that a pass with a rectangle of its own (the AO's) covers the texture all
// the same and puts the game's scissor back.
struct PassTexture {
  DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
  uint32_t texel_bytes = 4;
  const std::vector<uint8_t>* start = nullptr;     // width x height texels
  const std::vector<uint8_t>* expected = nullptr;
};

struct PixelPassResult {
  bool ran = false;
  uint64_t differ = 0;        // texels unlike the expected ones
  uint64_t over_one = 0;      // of them, by more than 1 in a byte
  uint64_t draw_differs = 0;  // pixels of the game's draw after our pass unlike its draw over what our pass left
  std::vector<uint8_t> after;  // the texture after our pass
};

// `stand_in`: 4 descriptors in the game's heap (5 with `gbuffer_c`, which the pass then samples the sections' albedo
// from when `given` names the sections' buffers and a cell). `prepare` (when given) runs in the "ours" run's list just
// before our pass and may fill in the scene's addresses (the manager's AtLightDraw); `finish` runs after the game's
// draw in that list.
using PassHook = std::function<bool(ID3D12GraphicsCommandList*, ff7rt::screen::Inputs*)>;

inline PixelPassResult CheckPixelPass(Gpu& gpu, const DescriptorArena& arena, uint32_t stand_in,
                                      const ff7rt::screen::Inputs& given, ID3D12Resource* depth,
                                      ID3D12Resource* gbuffer_a, ID3D12Resource* gbuffer_b, ID3D12Resource* gbuffer_c,
                                      const PassTexture& texture_in, uint32_t width, uint32_t height, std::string* why,
                                      const PassHook& prepare = nullptr, const PassHook& finish = nullptr,
                                      const D3D12_RECT* scissor = nullptr) {
  PixelPassResult result;
  ID3D12Device* device = gpu.device;
  const uint32_t bytes = texture_in.texel_bytes;
  // The game's textures: the pass's texture (a render target, in ALL_SHADER_RESOURCE at the draw, as in game), its
  // scene colour (R32G32B32A32_FLOAT) and its depth buffer (D32: 0 on the left half, 1 on the right).
  const auto texture = [&](DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state,
                           const D3D12_CLEAR_VALUE* clear) {
    D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_DEFAULT};
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Flags = flags;
    ID3D12Resource* t = nullptr;
    device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear, IID_PPV_ARGS(&t));
    return t;
  };
  const D3D12_RESOURCE_STATES kShaderResource =
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  ID3D12Resource* target = texture(texture_in.format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                   D3D12_RESOURCE_STATE_COPY_DEST, nullptr);
  ID3D12Resource* color = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                  D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr);
  D3D12_CLEAR_VALUE depth_clear = {DXGI_FORMAT_D32_FLOAT, {}};
  ID3D12Resource* zbuffer = texture(DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                    D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear);
  // The game's descriptors: one table of the scene depth, G-buffers A and B and the pass's texture, at `stand_in` in
  // the game's heap, which the characters' and props' descriptors share (in game its one online heap); then
  // G-buffer C's (its own format's view: an sRGB texture's, as the game views it) when given.
  ID3D12DescriptorHeap* heap = arena.heap;
  ID3D12DescriptorHeap* rtvs = nullptr;
  ID3D12DescriptorHeap* dsvs = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
  hd = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvs));
  const UINT increment = arena.increment;
  uint32_t at = stand_in;
  for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b, target})
    device->CreateShaderResourceView(r, nullptr, arena.Cpu(at++));
  if (gbuffer_c != nullptr) device->CreateShaderResourceView(gbuffer_c, nullptr, arena.Cpu(at));
  // The scene depth and G-buffers, readable by pixel shaders at the light draws in game.
  std::vector<ID3D12Resource*> readable = {depth, gbuffer_a, gbuffer_b};
  if (gbuffer_c != nullptr) readable.push_back(gbuffer_c);
  const D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
  device->CreateRenderTargetView(color, nullptr, rtv);
  const D3D12_CPU_DESCRIPTOR_HANDLE dsv = dsvs->GetCPUDescriptorHandleForHeapStart();
  device->CreateDepthStencilView(zbuffer, nullptr, dsv);
  // Its root signature: the table (t0-t3), a root SRV (t4), a root CBV (b0), root constants (b1).
  D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 4, 0, 0,
                                   D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  namespace compute = ff7rt::compute;
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::string root_error;
  ID3D12RootSignature* game_root = compute::MakeRootSignature(
      device,
      {compute::RootTable(&range), compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 4, 0, none),
       compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0, 0, none), compute::RootConstants(1, 0, 2)},
      "the stand-in light draw", &root_error);
  D3D12_GRAPHICS_PIPELINE_STATE_DESC pso = {};
  pso.pRootSignature = game_root;
  pso.VS = {kFakeSunVS, sizeof(kFakeSunVS)};
  pso.PS = {kFakeSunPS, sizeof(kFakeSunPS)};
  pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  pso.SampleMask = 0xFFFFFFFFu;
  pso.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  pso.RasterizerState.DepthClipEnable = TRUE;
  pso.DepthStencilState.DepthEnable = TRUE;
  pso.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
  pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
  pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  pso.NumRenderTargets = 1;
  pso.RTVFormats[0] = DXGI_FORMAT_R32G32B32A32_FLOAT;
  pso.DSVFormat = DXGI_FORMAT_D32_FLOAT;
  pso.SampleDesc.Count = 1;
  ID3D12PipelineState* game_pso = nullptr;
  if (game_root != nullptr) device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&game_pso));
  const float light0[64] = {1.5f, 2.25f};
  ID3D12Resource* light = gpu.Upload(light0, sizeof(light0));
  const float extra_value = 0.125f;
  ID3D12Resource* extra = gpu.Upload(&extra_value, 4);
  ff7rt::screen::Pass pass;
  // The verdict on our scene's fit (scene_fit.hpp), unless the test gives one: a zeroed buffer, our scene fits.
  ID3D12Resource* fits = given.fit == 0 ? gpu.Uav(64) : nullptr;
  const D3D12_VIEWPORT viewport = {0, 0, float(width), float(height), 0, 1};
  const D3D12_RECT full = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
  const D3D12_RECT game_scissor = scissor != nullptr ? *scissor : full;
  if (game_pso == nullptr || target == nullptr || color == nullptr || zbuffer == nullptr || extra == nullptr ||
      texture_in.start == nullptr || texture_in.expected == nullptr ||
      texture_in.start->size() < size_t{width} * height * bytes ||
      texture_in.expected->size() < size_t{width} * height * bytes || !pass.Initialize(device, why)) {
    if (why->empty()) *why = "the stand-in for the game's draw could not be made";
  } else {
    // The game's state as it sets it before its draw.
    ff7rt::screen::GameState game;
    game.root_signature = game_root;
    game.args.resize(4);
    game.args[0] = {ff7rt::screen::GameState::RootArg::Kind::kTable, arena.Gpu(stand_in).ptr, {}};
    game.args[1] = {ff7rt::screen::GameState::RootArg::Kind::kSrv, extra->GetGPUVirtualAddress(), {}};
    game.args[2] = {ff7rt::screen::GameState::RootArg::Kind::kCbv, light->GetGPUVirtualAddress(), {}};
    float k[2] = {0.75f, 0.0625f};
    uint32_t k_bits[2];
    memcpy(k_bits, k, 8);
    game.args[3] = {ff7rt::screen::GameState::RootArg::Kind::kConstants, 0, {k_bits[0], k_bits[1]}};
    game.pipeline = game_pso;
    game.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    game.render_target_count = 1;
    game.render_targets[0] = rtv;
    game.depth_stencil = dsv;
    game.viewport_count = game.scissor_count = 1;
    game.viewports[0] = viewport;
    game.scissors[0] = game_scissor;
    ff7rt::screen::Inputs in = given;
    if (fits != nullptr) in.fit = fits->GetGPUVirtualAddress();
    in.target = target;
    in.target_state = kShaderResource;
    in.depth = arena.Gpu(stand_in);
    in.gbuffer_a = {in.depth.ptr + increment};
    in.gbuffer_b = {in.depth.ptr + 2 * increment};
    if (gbuffer_c != nullptr) in.gbuffer_c = {in.depth.ptr + 4 * increment};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT64 total = 0;
    const D3D12_RESOURCE_DESC desc = target->GetDesc();
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
    const size_t row = size_t{width} * bytes;
    const auto run = [&](const std::vector<uint8_t>& start, bool ours, std::vector<uint8_t>* texture_after,
                         std::vector<float>* picture) {
      std::vector<uint8_t> pixels(static_cast<size_t>(total));
      for (uint32_t y = 0; y < height; ++y)
        memcpy(pixels.data() + size_t{y} * footprint.Footprint.RowPitch, start.data() + size_t{y} * row, row);
      ID3D12Resource* upload = gpu.Upload(pixels);
      ID3D12Resource* back = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(total), D3D12_RESOURCE_FLAG_NONE);
      D3D12_RESOURCE_DESC color_desc = color->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT color_footprint = {};
      UINT64 color_total = 0;
      device->GetCopyableFootprints(&color_desc, 0, 1, 0, &color_footprint, nullptr, nullptr, &color_total);
      ID3D12Resource* color_back =
          gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(color_total), D3D12_RESOURCE_FLAG_NONE);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        D3D12_TEXTURE_COPY_LOCATION dst = {target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        src.PlacedFootprint = footprint;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        ff7rt::compute::Transition(list, target, D3D12_RESOURCE_STATE_COPY_DEST, kShaderResource);
        // In game the scene depth and G-buffers are readable by pixel shaders at the light draws.
        for (ID3D12Resource* r : readable)
          ff7rt::compute::Transition(list, r, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kShaderResource);
        const float clear[4] = {-1, -1, -1, -1};
        list->ClearRenderTargetView(rtv, clear, 0, nullptr);
        const D3D12_RECT left = {0, 0, static_cast<LONG>(width / 2), static_cast<LONG>(height)};
        const D3D12_RECT right = {static_cast<LONG>(width / 2), 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 1, &left);
        list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 1, &right);
        // The game sets its state, then (ours) our pass runs at its draw, then its draw.
        list->SetDescriptorHeaps(1, &heap);
        list->SetGraphicsRootSignature(game_root);
        list->SetGraphicsRootDescriptorTable(0, arena.Gpu(stand_in));
        list->SetGraphicsRootShaderResourceView(1, extra->GetGPUVirtualAddress());
        list->SetGraphicsRootConstantBufferView(2, light->GetGPUVirtualAddress());
        list->SetGraphicsRoot32BitConstants(3, 2, k_bits, 0);
        list->SetPipelineState(game_pso);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &game_scissor);
        list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        if (ours) {
          ff7rt::screen::Inputs here = in;
          result.ran = (!prepare || prepare(list, &here)) && pass.Record(list, here, game, why);
          if (!result.ran && why->empty()) *why = "the scene was not there at the light draw";
        }
        list->DrawInstanced(4, 1, 0, 0);
        if (ours && finish) finish(list, nullptr);
        for (ID3D12Resource* r : readable)
          ff7rt::compute::Transition(list, r, kShaderResource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ff7rt::compute::Transition(list, target, kShaderResource, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from = {target, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION to = {back, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        ff7rt::compute::Transition(list, target, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        ff7rt::compute::Transition(list, color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION color_from = {color, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION color_to = {color_back, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        color_to.PlacedFootprint = color_footprint;
        list->CopyTextureRegion(&color_to, 0, 0, 0, &color_from, nullptr);
        ff7rt::compute::Transition(list, color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
      });
      uint8_t* mapped = nullptr;
      texture_after->assign(size_t{width} * height * bytes, 0);
      if (SUCCEEDED(back->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
        for (uint32_t y = 0; y < height; ++y)
          memcpy(texture_after->data() + size_t{y} * row, mapped + size_t{y} * footprint.Footprint.RowPitch, row);
        back->Unmap(0, nullptr);
      }
      picture->assign(size_t{width} * height * 4, 0);
      if (SUCCEEDED(color_back->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
        for (uint32_t y = 0; y < height; ++y)
          memcpy(picture->data() + size_t{y} * width * 4, mapped + size_t{y} * color_footprint.Footprint.RowPitch,
                 width * 16);
        color_back->Unmap(0, nullptr);
      }
      upload->Release();
      back->Release();
      color_back->Release();
    };
    std::vector<uint8_t> ours_texture, reference_texture;
    std::vector<float> ours_picture, reference_picture;
    run(*texture_in.start, true, &ours_texture, &ours_picture);
    run(ours_texture, false, &reference_texture, &reference_picture);
    const std::vector<uint8_t>& expected = *texture_in.expected;
    for (size_t i = 0; i < size_t{width} * height; ++i) {
      int most = 0;
      for (uint32_t b = 0; b < bytes; ++b)
        most = std::max(most, std::abs(int(ours_texture[i * bytes + b]) - int(expected[i * bytes + b])));
      result.differ += most != 0;
      result.over_one += most > 1;
      result.draw_differs += memcmp(&ours_picture[i * 4], &reference_picture[i * 4], 16) != 0;
    }
    result.after = std::move(ours_texture);
  }
  pass.Shutdown();
  for (IUnknown* u : std::initializer_list<IUnknown*>{target, color, zbuffer, rtvs, dsvs, game_root, game_pso, light,
                                                      extra, fits})
    ff7rt::compute::Release(u);
  return result;
}

}  // namespace ff7rt::test
