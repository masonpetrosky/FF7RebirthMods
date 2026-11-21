// Offline test of the sun's visibility by ray tracing (src/sun_shadow.hlsl; docs/plan.md, "Stage 2 design") on the
// Kalm frame: the capture builds Kalm's groups 12-13 and its characters and props (as tests/manager_test.cpp does), the
// check's TLAS holds them, and one ray per pixel goes toward the sun (DeferredLightUniforms_Direction of the sun's
// draw 14481) from the scene depth, with G-buffer A's normals and G-buffer B's shading models (src/sun_shadow.hlsl: hair,
// skin and foliage get their own rays). Against the game's shadows (LightAttenuationTexture .x
// just before 14481: its static shadow map and cascades, docs/recon.md "The sun's shadow texture"): our scene is only
// part of Kalm's, so a shadow the game has and we lack says nothing here. What we check (docs/recon.md, "Our sun
// shadows against the game's"):
//  - where the game is fully lit (.x >= 250) with no shadow of its own within 6 pixels, at least 99.8% of our pixels
//    are lit: acne from our ray offsets or occluders the game does not cast with would show here (the rest is contact
//    shadows the game's depth bias loses);
//  - of the pixels facing the sun that we shadow, at most 2.5% are lit in the game (.x >= 128): the game's shadows are
//    blurred over several pixels and ours are sharp, so thin occluders and shadow edges differ by that much.
// The sections the game does not cast with (casters.txt in the draws reference, tools/export_casters.py) are left out
// of the sun's rays as the add-on leaves them out.
// The same counts per shading model (Kalm: default lit, preintegrated skin, hair, cloth, eye) are printed, and for hair
// and skin, which get a ray whatever they face, the counts of those facing away.
// With the sun's shadow passes' draws (stage 2 build 3, casters out of view: docs/recon.md, "The sun's shadow passes'
// draws"), the scene traced again with them: the pixels only they shadow, nearly all in the game's shadow too, and no
// pixel lit that was shadowed; the rest of the test then traces with them.
// sun_shadow_test <survey reference> <depth folder> <View cbuffer> <draws reference> <G-buffer A raw>
//                 <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> [--gbv] [--image <file>]
//                 [--detail <file>] [--hair-bias <cm>] [--shadow-draws <shadow passes' draws reference>]
//   The raws are tools/rdc_textures.py's mip 0 of G-buffer A (R10G10B10A2), G-buffer B (B8G8R8A8) and
//   LightAttenuationTexture (B8G8R8A8).
//   --image: the game's .x, ours and where they differ, side by side (grayscale).
// The masked characters' and props' masks (draws reference: casters.txt, masks.txt) are checked against a decode of
// their BC4 mip: the copy keeps a cell where the mip sampled bilinearly at its centre is at least one half.
//   --detail: for the diagnosis, the rays' hits (sun_shadow.hlsl, DETAIL) and the TLAS's instances: uint32 width,
//   height, environment instances, character and prop instances, then 32 bytes a pixel, then 64 bytes an instance.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "compute.hpp"
#include "fake_draws.hpp"
#include "fake_frames.hpp"
#include "fake_game.hpp"
#include "gpu.hpp"
#include "kFakeSunPS.h"
#include "kFakeSunVS.h"
#include "kAoTrace.h"
#include "kSunVisibility.h"
#include "kSunVisibilityDetail.h"
#include "sun_pass.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace {

using ff7rt::PassKind;

// The pass in game form against the compute form (`expected`: 255 lit, 0 shadowed, 2 facing away, 3 sky per pixel), and
// the game's draw after it. Two runs of the same command list, each with the stand-in for the game's sun draw
// (tests/fake_sun.hlsl) set up as the game sets up its own (its root signature and every root argument, pipeline,
// topology, render target and depth), then its draw:
//   ours:      the game's light attenuation texture as the game left it, our pass (src/sun_pass.cpp), the draw;
//   reference: the texture already holding what our pass should write (.x and .y ours, .z and .w the game's), the draw.
// Both pictures must be equal bit for bit, and the texture after our pass equal to the reference's.
struct PixelPassResult {
  bool ran = false;
  uint64_t xy_differ = 0, zw_changed = 0, draw_differs = 0;
};

// `prepare` (when given) runs in the "ours" run's list just before our pass and may fill in the scene's addresses (the
// manager's AtSunDraw); `finish` runs after the game's draw in that list.
using PassHook = std::function<bool(ID3D12GraphicsCommandList*, ff7rt::sun::Inputs*)>;

PixelPassResult CheckPixelPass(ff7rt::test::Gpu& gpu, const ff7rt::test::DescriptorArena& arena, uint32_t stand_in,
                               const ff7rt::sun::Inputs& given, ID3D12Resource* depth,
                               ID3D12Resource* gbuffer_a, ID3D12Resource* gbuffer_b,
                               const std::vector<uint8_t>& attenuation, const std::vector<uint32_t>& expected,
                               uint32_t width, uint32_t height, std::string* why, const PassHook& prepare = nullptr,
                               const PassHook& finish = nullptr) {
  PixelPassResult result;
  ID3D12Device* device = gpu.device;
  // The game's textures: the attenuation texture (a render target, in ALL_SHADER_RESOURCE at the draw, as in game),
  // its scene colour (R32G32B32A32_FLOAT) and its depth buffer (D32: 0 on the left half, 1 on the right).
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
  ID3D12Resource* atten = texture(DXGI_FORMAT_B8G8R8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                  D3D12_RESOURCE_STATE_COPY_DEST, nullptr);
  ID3D12Resource* color = texture(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                  D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr);
  D3D12_CLEAR_VALUE depth_clear = {DXGI_FORMAT_D32_FLOAT, {}};
  ID3D12Resource* zbuffer = texture(DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
                                    D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth_clear);
  // The game's descriptors: one table of the scene depth, G-buffers A and B and the attenuation texture, at `stand_in`
  // in the game's heap, which the characters' and props' descriptors share (in game its one online heap).
  ID3D12DescriptorHeap* heap = arena.heap;
  ID3D12DescriptorHeap* rtvs = nullptr;
  ID3D12DescriptorHeap* dsvs = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&rtvs));
  hd = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&dsvs));
  const UINT increment = arena.increment;
  uint32_t at = stand_in;
  for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b, atten}) device->CreateShaderResourceView(r, nullptr, arena.Cpu(at++));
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
      "the stand-in sun draw", &root_error);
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
  ff7rt::sun::Pass pass;
  if (game_pso == nullptr || atten == nullptr || color == nullptr || zbuffer == nullptr || extra == nullptr ||
      !pass.Initialize(device, why)) {
    if (why->empty()) *why = "the stand-in for the game's draw could not be made";
  } else {
    // The game's state as it sets it before its draw.
    ff7rt::sun::GameState game;
    game.root_signature = game_root;
    game.args.resize(4);
    game.args[0] = {ff7rt::sun::GameState::RootArg::Kind::kTable, arena.Gpu(stand_in).ptr, {}};
    game.args[1] = {ff7rt::sun::GameState::RootArg::Kind::kSrv, extra->GetGPUVirtualAddress(), {}};
    game.args[2] = {ff7rt::sun::GameState::RootArg::Kind::kCbv, light->GetGPUVirtualAddress(), {}};
    float k[2] = {0.75f, 0.0625f};
    uint32_t k_bits[2];
    memcpy(k_bits, k, 8);
    game.args[3] = {ff7rt::sun::GameState::RootArg::Kind::kConstants, 0, {k_bits[0], k_bits[1]}};
    game.pipeline = game_pso;
    game.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    game.render_target_count = 1;
    game.render_targets[0] = rtv;
    game.depth_stencil = dsv;
    ff7rt::sun::Inputs in = given;
    in.attenuation = atten;
    in.attenuation_state = kShaderResource;
    in.depth = arena.Gpu(stand_in);
    in.gbuffer_a = {in.depth.ptr + increment};
    in.gbuffer_b = {in.depth.ptr + 2 * increment};
    // The reference texture: .x and .y what the pass should write, .z and .w the game's.
    std::vector<uint8_t> reference = attenuation;
    for (size_t i = 0; i < size_t{width} * height; ++i) {
      const uint8_t v = expected[i] == 255 || expected[i] == 3 ? 255 : 0;
      reference[i * 4 + 2] = v;  // R (.x)
      reference[i * 4 + 1] = v;  // G (.y)
    }
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint = {};
    UINT64 total = 0;
    const D3D12_RESOURCE_DESC desc = atten->GetDesc();
    device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &total);
    const auto run = [&](const std::vector<uint8_t>& start, bool ours, std::vector<uint8_t>* texture_after,
                         std::vector<float>* picture) {
      std::vector<uint8_t> pixels(static_cast<size_t>(total));
      for (uint32_t y = 0; y < height; ++y)
        memcpy(pixels.data() + size_t{y} * footprint.Footprint.RowPitch, start.data() + size_t{y} * width * 4,
               width * 4);
      ID3D12Resource* upload = gpu.Upload(pixels);
      ID3D12Resource* back = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(total), D3D12_RESOURCE_FLAG_NONE);
      D3D12_RESOURCE_DESC color_desc = color->GetDesc();
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT color_footprint = {};
      UINT64 color_total = 0;
      device->GetCopyableFootprints(&color_desc, 0, 1, 0, &color_footprint, nullptr, nullptr, &color_total);
      ID3D12Resource* color_back =
          gpu.Buffer(D3D12_HEAP_TYPE_READBACK, static_cast<size_t>(color_total), D3D12_RESOURCE_FLAG_NONE);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        D3D12_TEXTURE_COPY_LOCATION dst = {atten, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION src = {upload, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        src.PlacedFootprint = footprint;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        ff7rt::compute::Transition(list, atten, D3D12_RESOURCE_STATE_COPY_DEST, kShaderResource);
        // In game the scene depth and G-buffers are readable by pixel shaders at the sun's draw.
        for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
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
        const D3D12_VIEWPORT viewport = {0, 0, float(width), float(height), 0, 1};
        const D3D12_RECT scissor = {0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &scissor);
        list->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        if (ours) {
          ff7rt::sun::Inputs here = in;
          result.ran = (!prepare || prepare(list, &here)) && pass.Record(list, here, game, why);
          if (!result.ran && why->empty()) *why = "the scene was not there at the sun's draw";
        }
        list->DrawInstanced(4, 1, 0, 0);
        if (ours && finish) finish(list, nullptr);
        for (ID3D12Resource* r : {depth, gbuffer_a, gbuffer_b})
          ff7rt::compute::Transition(list, r, kShaderResource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        ff7rt::compute::Transition(list, atten, kShaderResource, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION from = {atten, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION to = {back, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        to.PlacedFootprint = footprint;
        list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        ff7rt::compute::Transition(list, atten, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        ff7rt::compute::Transition(list, color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION color_from = {color, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION color_to = {color_back, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {}};
        color_to.PlacedFootprint = color_footprint;
        list->CopyTextureRegion(&color_to, 0, 0, 0, &color_from, nullptr);
        ff7rt::compute::Transition(list, color, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
      });
      uint8_t* mapped = nullptr;
      texture_after->assign(size_t{width} * height * 4, 0);
      if (SUCCEEDED(back->Map(0, nullptr, reinterpret_cast<void**>(&mapped)))) {
        for (uint32_t y = 0; y < height; ++y)
          memcpy(texture_after->data() + size_t{y} * width * 4, mapped + size_t{y} * footprint.Footprint.RowPitch,
                 width * 4);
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
    run(attenuation, true, &ours_texture, &ours_picture);
    run(reference, false, &reference_texture, &reference_picture);
    for (size_t i = 0; i < size_t{width} * height; ++i) {
      result.xy_differ += ours_texture[i * 4 + 2] != reference[i * 4 + 2] || ours_texture[i * 4 + 1] != reference[i * 4 + 1];
      result.zw_changed += ours_texture[i * 4 + 0] != attenuation[i * 4 + 0] || ours_texture[i * 4 + 3] != attenuation[i * 4 + 3];
      result.draw_differs += memcmp(&ours_picture[i * 4], &reference_picture[i * 4], 16) != 0;
    }
  }
  pass.Shutdown();
  for (IUnknown* u : std::initializer_list<IUnknown*>{atten, color, zbuffer, rtvs, dsvs, game_root, game_pso, light,
                                                      extra})
    ff7rt::compute::Release(u);
  return result;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // a crash keeps the lines before it
  if (argc < 9) {
    std::printf("usage: sun_shadow_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
                "<G-buffer A raw> <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> [--gbv] "
                "[--image <file>] [--detail <file>] [--hair-bias <cm>] [--shadow-draws <folder>] "
                "[--ao <the game's AO, R8 raw> [--ao-images <prefix>]]\n");
    return 2;
  }
  bool gbv = false, timing = false;  // --timing: no debug layer, for the GPU times as in the game
  std::string image, detail, shadow_folder, game_ao_path, ao_images;
  float hair_bias = 8.0f;
  for (int i = 9; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--timing") timing = true;
    if (std::string(argv[i]) == "--image" && i + 1 < argc) image = argv[++i];
    if (std::string(argv[i]) == "--detail" && i + 1 < argc) detail = argv[++i];
    if (std::string(argv[i]) == "--hair-bias" && i + 1 < argc) hair_bias = std::stof(argv[++i]);
    if (std::string(argv[i]) == "--shadow-draws" && i + 1 < argc) shadow_folder = argv[++i];
    if (std::string(argv[i]) == "--ao" && i + 1 < argc) game_ao_path = argv[++i];
    if (std::string(argv[i]) == "--ao-images" && i + 1 < argc) ao_images = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv, !timing)) {
    std::printf("no device\n");
    return 2;
  }
  ff7rt::test::FakeGame game;
  ff7rt::test::SharedPrimitives primitives;  // the base pass's and the shadow passes' draws of a character share one
  ff7rt::test::FakeDraws draws, shadow_draws;
  std::string error;
  // Every descriptor in the game's heap, as in game (its one online heap): the characters' and props', and the stand-in
  // sun draw's four (CheckPixelPass).
  uint32_t stand_in = 0;
  if (!game.Build(gpu, argv[1], &error) || !draws.Load(gpu, argv[4], &error, &primitives, false, &game.arena) ||
      (!shadow_folder.empty() && !shadow_draws.Load(gpu, shadow_folder, &error, &primitives, true, &game.arena)) ||
      !game.arena.Take(4, &stand_in)) {
    std::printf("fake game: %s\n", error.empty() ? "no room in the game's heap" : error.c_str());
    return 2;
  }
  const int kB = static_cast<int>(PassKind::kBase);
  // The scene: Kalm's groups and its characters and props (in frames as the game draws them: tests/fake_frames.hpp),
  // in the check's TLAS.
  ff7rt::test::Checks check;
  ff7rt::capture::Manager manager;
  ff7rt::test::FakeFrames frames(gpu, game, manager, check, &draws);
  const bool loaded = frames.Load(argv[2], argv[3]);
  const uint32_t width = frames.width, height = frames.height;
  ID3D12Resource* const depth = frames.depth;
  ID3D12Resource* const view = frames.view;
  const std::vector<uint8_t>& view_bytes = frames.view_bytes;
  ID3D12Resource* gbuffer =
      ff7rt::test::PixelTexture(gpu, ff7rt::test::ReadFile(argv[5]), width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  const std::vector<uint8_t> gbuffer_b_raw = ff7rt::test::ReadFile(argv[6]);
  ID3D12Resource* gbuffer_b = ff7rt::test::PixelTexture(gpu, gbuffer_b_raw, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  const std::vector<uint8_t> attenuation = ff7rt::test::ReadFile(argv[7]);
  const std::vector<uint8_t> light = ff7rt::test::ReadFile(argv[8]);
  if (!loaded || gbuffer == nullptr || gbuffer_b == nullptr || attenuation.size() < size_t{width} * height * 4 ||
      light.size() < 64) {
    std::printf("missing inputs\n");
    return 2;
  }
  float to_sun[3];
  memcpy(to_sun, light.data() + 48, 12);  // DeferredLightUniforms_Direction
  if (!manager.Initialize(gpu.device, ff7rt::test::FakeSettings(), &error)) {
    std::printf("manager: %s\n", error.c_str());
    return 2;
  }
  const auto& elements = game.expected[static_cast<int>(PassKind::kCulling)].elements;
  const auto all_ready = [&]() {
    for (const auto& [e, x] : elements)
      if (!manager.Ready(x.fingerprint)) return false;
    return true;
  };
  frames.RunUntil(all_ready, 300, "the groups built");
  // Checks until every masked draw's mask is in (the add-on copies a few a list, and draws are taken in a check's
  // frame): the rays use the last check's TLAS.
  const auto masks_in = [&]() {
    for (const ff7rt::test::FakeDraw& f : draws.draws)
      if (f.masked() && manager.DrawMaskSlot(ff7rt::test::FakeDraws::Section(f)) == ~0u) return false;
    return true;
  };
  for (int round = 0; round < 8; ++round) {
    const size_t before = frames.checks.size();
    frames.Check("a check with the characters and props");
    if (masks_in() && frames.checks.size() > before) break;
  }
  std::vector<ff7rt::capture::CheckResult>& checks = frames.checks;
  check(!checks.empty() && checks.back().draw_instances != 0, "no check with the characters and props");

  // The masked draws' masks: each cell against the spec's decode of the mip, sampled bilinearly (wrapping) at the
  // cell's centre; cells within 0.02 of one half are left out (the GPU's BC4 decode and filter differ a little).
  {
    const std::vector<uint8_t> pool = gpu.Read(manager.masks(), manager.masks()->GetDesc().Width);
    uint32_t masked_draws = 0, copied = 0;
    uint64_t cells = 0, differ = 0, near_half = 0;
    for (const ff7rt::test::FakeDraw& f : draws.draws) {
      if (!f.masked()) continue;
      ++masked_draws;
      const uint32_t slot = manager.DrawMaskSlot(ff7rt::test::FakeDraws::Section(f));
      if (slot == ~0u) continue;
      ++copied;
      const uint32_t w = f.mask_width, h = f.mask_height;
      const auto texel = [&](int x, int y) {
        return ff7rt::test::Bc4Texel(f.mask, w, static_cast<uint32_t>((x % int(w) + int(w)) % int(w)),
                                     static_cast<uint32_t>((y % int(h) + int(h)) % int(h)));
      };
      for (uint32_t y = 0; y < ff7rt::draws::kMaskGrid; ++y)
        for (uint32_t x = 0; x < ff7rt::draws::kMaskGrid; ++x) {
          const float u = (x + 0.5f) / ff7rt::draws::kMaskGrid * w - 0.5f,
                      v = (y + 0.5f) / ff7rt::draws::kMaskGrid * h - 0.5f;
          const int x0 = static_cast<int>(std::floor(u)), y0 = static_cast<int>(std::floor(v));
          const float fx = u - x0, fy = v - y0;
          const float value = (texel(x0, y0) * (1 - fx) + texel(x0 + 1, y0) * fx) * (1 - fy) +
                              (texel(x0, y0 + 1) * (1 - fx) + texel(x0 + 1, y0 + 1) * fx) * fy;
          if (std::fabs(value - 0.5f) < 0.02f) {
            ++near_half;
            continue;
          }
          const uint32_t t = y * ff7rt::draws::kMaskGrid + x;
          const size_t at = size_t{slot} * 32768 + (t >> 5) * 4;
          uint32_t word = 0;
          memcpy(&word, pool.data() + at, 4);
          ++cells;
          differ += ((word >> (t & 31)) & 1u) != (value >= 0.5f ? 1u : 0u);
        }
    }
    std::printf("masked draws %u, masks copied %u: %llu cells checked, %llu differ (%llu within 0.02 of a half left "
                "out)\n",
                masked_draws, copied, static_cast<unsigned long long>(cells), static_cast<unsigned long long>(differ),
                static_cast<unsigned long long>(near_half));
    check(masked_draws == 0 || copied == masked_draws, "masked draws without their mask copied");
    check(differ <= cells / 1000, "mask cells differ from the decode: " + std::to_string(differ));
  }

  // The rays: right after the check, while its characters' BLASes are still in their quarantine.
  D3D12_DESCRIPTOR_RANGE1 range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0,
                                   D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(&range)};
  for (UINT i = 1; i <= 4; ++i) params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i + 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, 8));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));  // DETAIL's u1
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));  // DeferredLightUniforms
  ID3D12RootSignature* root = ff7rt::compute::MakeRootSignature(gpu.device, params, "sun visibility", &error);
  if (root == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ID3D12PipelineState* pso =
      detail.empty()
          ? ff7rt::compute::MakePipeline(gpu.device, root, kSunVisibility, sizeof(kSunVisibility), "sun visibility",
                                         &error)
          : ff7rt::compute::MakePipeline(gpu.device, root, kSunVisibilityDetail, sizeof(kSunVisibilityDetail),
                                         "sun visibility (detail)", &error);
  if (pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu);
  ID3D12Resource* out = gpu.Uav(size_t{width} * height * 4);
  ID3D12Resource* hits = gpu.Uav(detail.empty() ? 256 : size_t{width} * height * 32);
  // Biases: along the normal 2 cm + 0.002 per cm of distance, toward the sun 1 cm; hair toward the sun only.
  const float biases[4] = {2.0f, 0.002f, 1.0f, hair_bias};
  ID3D12Resource* light_cb = gpu.Upload(light);
  // One ray a pixel against the last check's TLAS: per pixel 0 shadowed, 255 lit, 2 facing away (no ray), 3 the sky.
  const auto trace = [&]() {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      list->SetComputeRootSignature(root);
      list->SetPipelineState(pso);
      list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
      list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(8, hits->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(9, light_cb->GetGPUVirtualAddress());
      uint32_t constants[8] = {};
      memcpy(constants, biases, 16);
      constants[4] = width;
      manager.AlphaLimits(constants + 5);
      list->SetComputeRoot32BitConstants(7, 8, constants, 0);
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
    return gpu.ReadArray<uint32_t>(out, size_t{width} * height);
  };
  std::vector<uint32_t> ours = trace();

  // Stage 3 (docs/plan.md): ray-traced AO through the same scene, at 2 rays a pixel (one frame, and 16 frames' mean:
  // what the temporal pass converges to with a still camera) against a reference of 1,024 rays a pixel, and the
  // game's AO of the same frame (--ao). The sky (the sun's rays found it) is left out of the numbers.
  if (!game_ao_path.empty()) {
    ID3D12PipelineState* ao_pso = ff7rt::compute::MakePipeline(gpu.device, root, kAoTrace, sizeof(kAoTrace), "ao", &error);
    const std::vector<uint8_t> game_ao_raw = ff7rt::test::ReadFile(game_ao_path);
    check(ao_pso != nullptr && game_ao_raw.size() == size_t{width} * height, "the AO pass or the game's AO");
    // AO's biases: along the normal 4 cm + 0.004 per cm of distance (twice the sun's: an AO ray grazes the surface's
    // neighbours in every direction, a sun ray in one).
    const float ao_bias[2] = {4.0f, 0.004f};
    const auto ao_trace = [&](uint32_t rays, uint32_t frame) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->SetDescriptorHeaps(1, &heap);
        list->SetComputeRootSignature(root);
        list->SetPipelineState(ao_pso);
        list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(8, hits->GetGPUVirtualAddress());
        list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
        list->SetComputeRootConstantBufferView(9, light_cb->GetGPUVirtualAddress());
        uint32_t constants[8] = {};
        const float normal_bias = ao_bias[0], normal_scale = ao_bias[1], radius = 500.0f;
        memcpy(constants + 0, &normal_bias, 4);
        memcpy(constants + 1, &normal_scale, 4);
        constants[2] = rays | (frame << 16);
        memcpy(constants + 3, &radius, 4);
        constants[4] = width;
        manager.AlphaLimits(constants + 5);
        list->SetComputeRoot32BitConstants(7, 8, constants, 0);
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
      });
      return gpu.ReadArray<float>(out, size_t{width} * height);
    };
    const size_t pixels = size_t{width} * height;
    std::vector<double> reference(pixels, 0.0), mean16(pixels, 0.0);
    for (uint32_t f = 0; f < 32; ++f) {  // 32 dispatches of 32 rays: 1,024 a pixel, each its own part of the sequence
      const std::vector<float> a = ao_trace(32, f);
      for (size_t i = 0; i < pixels; ++i) reference[i] += a[i] / 32.0;
    }
    std::vector<float> one;
    for (uint32_t f = 0; f < 16; ++f) {
      const std::vector<float> a = ao_trace(2, f);
      if (f == 0) one = a;
      for (size_t i = 0; i < pixels; ++i) mean16[i] += a[i] / 16.0;
    }
    std::vector<double> d1, d16, dgame;
    double sum_ref = 0, sum_game = 0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;  // the game's AO against the reference: a least-squares line
    uint32_t surface = 0;
    for (size_t i = 0; i < pixels; ++i) {
      if (ours[i] == 3) continue;  // the sky
      ++surface;
      const double game = game_ao_raw[i] / 255.0;
      d1.push_back(std::fabs(one[i] - reference[i]));
      d16.push_back(std::fabs(mean16[i] - reference[i]));
      dgame.push_back(game - reference[i]);
      sum_ref += reference[i];
      sum_game += game;
      sx += reference[i];
      sy += game;
      sxx += reference[i] * reference[i];
      sxy += reference[i] * game;
    }
    const auto mean_of = [](const std::vector<double>& v) {
      double s = 0;
      for (const double x : v) s += x;
      return v.empty() ? 0.0 : s / v.size();
    };
    const auto percentile = [](std::vector<double> v, double p) {
      if (v.empty()) return 0.0;
      std::sort(v.begin(), v.end());
      return v[std::min(v.size() - 1, static_cast<size_t>(p * v.size()))];
    };
    const double m1 = mean_of(d1), m16 = mean_of(d16), p16 = percentile(d16, 0.99);
    const double fit_n = surface, slope = (fit_n * sxy - sx * sy) / std::max(1e-9, fit_n * sxx - sx * sx),
                 intercept = (sy - slope * sx) / std::max(1.0, fit_n);
    std::printf("AO: the game's against the reference as a line: game = %.3f + %.3f x ours (at ours 1: %.3f); ours "
                "over 0.95 on %.1f%% of the surface, the game's on %.1f%%\n",
                intercept, slope, intercept + slope,
                100.0 * std::count_if(reference.begin(), reference.end(), [](double v) { return v > 0.95; }) / pixels,
                100.0 * std::count_if(game_ao_raw.begin(), game_ao_raw.end(), [](uint8_t v) { return v > 242; }) /
                    pixels);
    std::printf("AO (stage 3): %u surface pixels; the reference (1,024 rays a pixel, 500 cm) mean %.3f, the game's "
                "%.3f (the game's minus the reference: mean %+.3f, median %+.3f); 2 rays a pixel: one frame's "
                "|difference| mean %.3f (99th percentile %.3f), 16 frames' mean %.3f (99th percentile %.3f)\n",
                surface, surface ? sum_ref / surface : 0.0, surface ? sum_game / surface : 0.0, mean_of(dgame),
                percentile(dgame, 0.5), m1, percentile(d1, 0.99), m16, p16);
    check(m16 <= 0.02 && p16 <= 0.10, "the AO's 16 frames against the reference: mean " + std::to_string(m16) +
                                          ", 99th percentile " + std::to_string(p16));
    if (!ao_images.empty()) {  // the AO as 8-bit grayscale raw (width x height), for tools/ao_images.py
      const auto save = [&](const char* suffix, const auto& v) {
        std::vector<uint8_t> bytes(pixels);
        for (size_t i = 0; i < pixels; ++i)
          bytes[i] = static_cast<uint8_t>(std::clamp(double(v[i]), 0.0, 1.0) * 255 + 0.5);
        std::ofstream(ao_images + suffix, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), pixels);
      };
      save("_reference.raw", reference);
      save("_one.raw", one);
      save("_mean16.raw", mean16);
    }
    ao_pso->Release();
  }
  // The sun's shadow passes' casters (stage 2 build 3): a check with them too (their masked ones' masks in), traced
  // again. What only they shadow are the casters the base pass does not draw (Kalm: 54 characters and 26 props out of
  // its view); every pixel shadowed without them stays shadowed (the same characters, through the other pass's draw).
  if (!shadow_folder.empty()) {
    const std::vector<uint32_t> without = std::move(ours);
    const uint32_t without_instances = checks.empty() ? 0 : checks.back().draw_instances;
    frames.shadow_draws = &shadow_draws;
    const auto shadow_masks_in = [&]() {
      for (const ff7rt::test::FakeDraw& f : shadow_draws.draws)
        if (f.masked() && manager.DrawMaskSlot(ff7rt::test::FakeDraws::Section(f)) == ~0u) return false;
      return true;
    };
    for (int round = 0; round < 8; ++round) {
      const size_t before = frames.checks.size();
      frames.Check("a check with the shadow passes' casters");
      if (shadow_masks_in() && frames.checks.size() > before) break;
    }
    check(shadow_masks_in(), "the shadow passes' masked casters without their masks");
    ours = trace();
    uint64_t newly = 0, newly_game = 0, lost = 0;
    for (size_t i = 0; i < ours.size(); ++i) {
      const bool game_shadow = attenuation[i * 4 + 2] < 128;
      if (without[i] == 255 && ours[i] == 0) {
        ++newly;
        newly_game += game_shadow;
      }
      lost += without[i] == 0 && ours[i] == 255;
    }
    const uint32_t with_instances = checks.empty() ? 0 : checks.back().draw_instances;
    std::printf("the shadow passes' casters (%zu draws): the check's scene %u character and prop instances (%u "
                "without them); %llu pixels newly shadowed, %llu of them in the game's shadow too (%.2f%%); %llu "
                "shadowed before and lit now\n",
                shadow_draws.draws.size(), with_instances, without_instances, static_cast<unsigned long long>(newly),
                static_cast<unsigned long long>(newly_game), newly != 0 ? 100.0 * newly_game / newly : 0.0,
                static_cast<unsigned long long>(lost));
    check(newly != 0, "the shadow passes' casters shadow no pixel");
    check(newly_game * 100 >= newly * 95, "of the pixels the shadow passes' casters shadow, too many are lit in the "
                                          "game: " + std::to_string(newly - newly_game) + " of " +
                                          std::to_string(newly));
    check(lost == 0, "pixels shadowed without the shadow passes' casters and lit with them: " + std::to_string(lost));
    // What they change against the game's shadows (pixels facing the sun).
    uint64_t missed[2] = {}, false_shadows[2] = {};
    for (size_t i = 0; i < ours.size(); ++i) {
      const bool lit = attenuation[i * 4 + 2] >= 128;
      const uint32_t v[2] = {without[i], ours[i]};
      for (int k = 0; k < 2; ++k) {
        missed[k] += v[k] == 255 && !lit;
        false_shadows[k] += v[k] == 0 && lit;
      }
    }
    std::printf("  with them: the game's shadows we lack %llu (%llu without), our shadows the game lights %llu (%llu "
                "without)\n",
                static_cast<unsigned long long>(missed[1]), static_cast<unsigned long long>(missed[0]),
                static_cast<unsigned long long>(false_shadows[1]), static_cast<unsigned long long>(false_shadows[0]));
    // The rest of the test as before, with the base pass's draws only (its frames and views by themselves), from a
    // check of those again.
    ours = without;
    frames.shadow_draws = nullptr;
    frames.Check("a check with the base pass's draws again");
  }
  if (!detail.empty()) {  // the rays and the instances of the last check's scene, before others are built
    const uint32_t environment = checks.empty() ? 0 : checks.back().instances;
    const uint32_t others = checks.empty() ? 0 : checks.back().draw_instances;
    const std::vector<uint8_t> rays = gpu.Read(hits, size_t{width} * height * 32);
    const size_t first = manager.instances_offset();
    const std::vector<uint8_t> all = gpu.Read(manager.instances(), first + size_t{environment + others} * 64);
    const std::vector<uint8_t> descs(all.begin() + static_cast<ptrdiff_t>(first), all.end());
    std::ofstream file(detail, std::ios::binary);
    const uint32_t head[4] = {width, height, environment, others};
    file.write(reinterpret_cast<const char*>(head), 16);
    file.write(reinterpret_cast<const char*>(rays.data()), rays.size());
    file.write(reinterpret_cast<const char*>(descs.data()), descs.size());
  }


  // The pass in game form (src/sun_pass.cpp) against the compute form, inside a stand-in for the game's sun draw.
  {
    ff7rt::sun::Inputs in;
    in.depth = heap->GetGPUDescriptorHandleForHeapStart();
    in.gbuffer_a = {in.depth.ptr + increment};
    in.gbuffer_b = {in.depth.ptr + 2 * increment};
    in.view = view->GetGPUVirtualAddress();
    in.light = light_cb->GetGPUVirtualAddress();
    in.tlas = manager.tlas()->GetGPUVirtualAddress();
    in.records = manager.records()->GetGPUVirtualAddress();
    in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
    in.masks = manager.masks()->GetGPUVirtualAddress();
    manager.AlphaLimits(in.alpha_limits);
    in.hair_bias = hair_bias;
    std::string why;
    const PixelPassResult r = CheckPixelPass(gpu, game.arena, stand_in, in, depth, gbuffer, gbuffer_b, attenuation,
                                             ours, width, height,
                                             &why);
    std::printf("pass in game form: %s; .x and .y differ from the compute form on %llu pixels, .z and .w changed on "
                "%llu; the game's draw after it differs from its draw over the expected texture on %llu pixels\n",
                r.ran ? "ran" : why.c_str(), static_cast<unsigned long long>(r.xy_differ),
                static_cast<unsigned long long>(r.zw_changed), static_cast<unsigned long long>(r.draw_differs));
    check(r.ran, "the pass in game form did not run: " + why);
    check(r.xy_differ == 0, "the pass in game form differs from the compute form");
    check(r.zw_changed == 0, "the pass changed the game's .z or .w");
    check(r.draw_differs == 0, "the game's draw after our pass is not the one over the expected texture");

    // The same in a frame of its own, as in game: the frame's environment instances at its base pass close, its
    // characters and props at their list's close, then in a "lighting" list the frame's TLAS at the sun's draw
    // (AtSunDraw) and our pass with it.
    ff7rt::capture::ListWork sun_work;
    ff7rt::capture::Manager::SceneView scene;
    PixelPassResult framed;
    std::string framed_why;
    uint32_t framed_instances = 0;  // the frame's scene, once its list is submitted
    frames.lighting = [&]() {
      const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, frames.frame_index);
      framed = CheckPixelPass(
          gpu, game.arena, stand_in, in, depth, gbuffer, gbuffer_b, attenuation, ours, width, height, &framed_why,
          [&](ID3D12GraphicsCommandList* list, ff7rt::sun::Inputs* pass_in) {
            if (!manager.AtSunDraw(list, &sun_work, in.view, key, &scene, &framed_why)) return false;
            pass_in->tlas = scene.tlas;
            pass_in->records = scene.records;
            pass_in->uv_soup = scene.uv_soup;
            pass_in->masks = scene.masks;
            memcpy(pass_in->alpha_limits, scene.alpha_limits, sizeof(scene.alpha_limits));
            return true;
          },
          [&](ID3D12GraphicsCommandList* list, ff7rt::sun::Inputs*) {
            manager.AtSunPassDone(list, &sun_work);
            manager.AtClose(list, &sun_work);
            manager.AtExecute(gpu.queue(), &sun_work);  // as the list is submitted: its scene's characters chosen
            return true;
          });
      framed_instances = framed.ran ? manager.SceneInstances(key) : 0;
    };
    frames.Run();
    frames.lighting = nullptr;
    for (int i = 0; i < 4; ++i) frames.Run();  // the timings read back
    const ff7rt::capture::Manager::Stats st = manager.stats();
    std::printf("pass in a frame of its own: %s; the frame's TLAS %u instances; .x and .y differ from the compute form "
                "on %llu pixels, .z and .w changed on %llu; the game's draw after it differs on %llu pixels. Scene: "
                "sections built %llu, refit %llu, kept %llu, waiting %llu; environment instances %llu, TLASes %llu; "
                "GPU: characters and props %.3f ms, scene %.3f ms, sun pass %.3f ms (whole run)\n",
                framed.ran ? "ran" : framed_why.c_str(), framed_instances,
                static_cast<unsigned long long>(framed.xy_differ), static_cast<unsigned long long>(framed.zw_changed),
                static_cast<unsigned long long>(framed.draw_differs), static_cast<unsigned long long>(st.sections_built),
                static_cast<unsigned long long>(st.sections_refit), static_cast<unsigned long long>(st.sections_kept),
                static_cast<unsigned long long>(st.sections_waiting),
                static_cast<unsigned long long>(st.scene_environments), static_cast<unsigned long long>(st.scene_tlases),
                st.gpu_ns[ff7rt::capture::Manager::kDraws] / 1e6, st.gpu_ns[ff7rt::capture::Manager::kScene] / 1e6,
                st.gpu_ns[ff7rt::capture::Manager::kSunPass] / 1e6);
    check(framed.ran, "the pass in a frame of its own did not run: " + framed_why);
    check(framed.xy_differ == 0, "the frame's TLAS gives other shadows than the check's");
    check(framed.zw_changed == 0 && framed.draw_differs == 0, "the game's state or texture after the framed pass");
    check(st.sections_refit != 0, "no character was refit");
    check(st.gpu_ns[ff7rt::capture::Manager::kSunPass] != 0 && st.gpu_ns[ff7rt::capture::Manager::kScene] != 0,
          "the scene's or the pass's timings were not read back");

    // Frames and views by the View's contents (docs/plan.md, "Stage 2 in game"), in lists as Unreal records them.
    {
      struct Recorded {
        ID3D12CommandAllocator* allocator = nullptr;
        ID3D12GraphicsCommandList* list = nullptr;
        ff7rt::capture::ListWork work;
        // At its close (its submission clears the work): its serial when its draws were kept for its view's batch,
        // else its own block of the draw ring.
        uint64_t kept = 0;
        ff7rt::capture::Manager::ListBlock own;
        void Closed() {
          kept = work.kept_serial;
          own = {work.draw_first, work.draw_count};
        }
      };
      std::vector<Recorded*> recorded;  // submitted: released at the next present, once the GPU is done
      struct ViewOf {
        ID3D12Resource* buffer;
        const std::vector<uint8_t>* bytes;
      };
      const ViewOf view_a = {view, &view_bytes};
      // A second view (as a scene capture draws one), its View 10 m off (PreViewTranslation).
      std::vector<uint8_t> b_bytes = ff7rt::test::ReadFile(std::filesystem::path(argv[4]) / "view.bin");
      {
        float t[3];
        memcpy(t, b_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, 12);
        t[0] += 1000.0f;
        memcpy(b_bytes.data() + FF7RT_VIEW_PRE_VIEW_TRANSLATION, t, 12);
      }
      ID3D12Resource* b_view = gpu.Upload(b_bytes);
      const ViewOf view_b = {b_view, &b_bytes};
      // A list of frame `view_frame` in view `v`: its base pass when `base`, then `count` draws from draw `first` on drawn
      // in that view, then the first `others` draws drawn in view `o` (left out: a list is a pass of one view).
      const auto record = [&](bool base, size_t count, uint32_t view_frame, Recorded* r, ViewOf v, size_t others = 0,
                              ViewOf o = {}, size_t first = 0) {
        gpu.NewList(&r->allocator, &r->list);
        r->list->SetDescriptorHeaps(1, &game.heap);
        ff7rt::capture::DepthInfo d_info = frames.depth_info;
        d_info.view = v.buffer->GetGPUVirtualAddress();
        d_info.view_frame = view_frame;
        d_info.view_key = ff7rt::test::FakeViewKey(*v.bytes, view_frame);
        if (base) manager.AtBaseDispatch(&r->work, game.bindings[kB], game.heap, d_info);
        const auto draw = [&](size_t i, ViewOf in_view) {
          ff7rt::capture::DrawRecord d = draws.Record(draws.draws[i]);
          if (in_view.buffer != view) d.view = in_view.buffer->GetGPUVirtualAddress();  // (view A: the draws' own)
          d.view_frame = view_frame;
          d.view_key = ff7rt::test::FakeViewKey(*in_view.bytes, view_frame);
          manager.AtDraw(&r->work, d);
        };
        for (size_t i = first; i < draws.draws.size() && i - first < count; ++i) draw(i, v);
        for (size_t i = 0; i < draws.draws.size() && i < others; ++i) draw(i, o);
        manager.AtClose(r->list, &r->work);
        r->Closed();
        r->list->Close();
      };
      // A list's character and prop instances, a block of the draw ring: placed at its close (a list of a view whose
      // scene is recorded: the fallback) or by its view's batch (build 3 (5b), at the sun's draw); count 0 until then.
      const auto placed = [&](const Recorded& r) { return r.kept != 0 ? manager.KeptBlock(r.kept) : r.own; };
      // Submitted together, in one ExecuteCommandLists.
      const auto submit = [&](std::initializer_list<Recorded*> rs) {
        std::vector<ID3D12CommandList*> lists;
        for (Recorded* r : rs) {
          manager.AtExecute(gpu.queue(), &r->work);
          lists.push_back(r->list);
          recorded.push_back(r);
        }
        gpu.queue()->ExecuteCommandLists(static_cast<UINT>(lists.size()), lists.data());
      };
      uint32_t instances[2] = {};
      uint64_t differ[2] = {};
      bool ran[2] = {};
      std::string frames_why;
      // A lighting list with the sun's draw for frame `view_frame` of view A: the pass against the compute form, and
      // its scene's instances once the list is submitted. `between`, when given, runs after the lighting is recorded
      // and before it is submitted (lists the game submits then).
      const auto light_frame = [&](int i, uint32_t view_frame, const std::function<void()>& between = nullptr) {
        ff7rt::capture::ListWork w;
        ff7rt::capture::Manager::SceneView sv;
        const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, view_frame);
        const PixelPassResult r = CheckPixelPass(
            gpu, game.arena, stand_in, in, depth, gbuffer, gbuffer_b, attenuation, ours, width, height, &frames_why,
            [&](ID3D12GraphicsCommandList* list, ff7rt::sun::Inputs* pass_in) {
              if (!manager.AtSunDraw(list, &w, in.view, key, &sv, &frames_why)) return false;
              pass_in->tlas = sv.tlas;
              pass_in->records = sv.records;
              pass_in->uv_soup = sv.uv_soup;
              pass_in->masks = sv.masks;
              memcpy(pass_in->alpha_limits, sv.alpha_limits, sizeof(sv.alpha_limits));
              return true;
            },
            [&](ID3D12GraphicsCommandList* list, ff7rt::sun::Inputs*) {
              manager.AtSunPassDone(list, &w);
              manager.AtClose(list, &w);
              if (between) between();
              manager.AtExecute(gpu.queue(), &w);  // as the list is submitted: its scene's characters chosen
              return true;
            });
        ran[i] = r.ran;
        differ[i] = r.xy_differ + r.draw_differs;
        instances[i] = r.ran ? manager.SceneInstances(key) : 0;
      };
      // A lighting list with only the scene (any view): its instances once submitted, ~0 when it has none. `between`,
      // when given, runs after the list is recorded and before it is submitted.
      std::vector<std::unique_ptr<Recorded>> made;  // scene_only's
      const auto scene_only = [&](ID3D12Resource* sun_view, uint64_t key, const std::function<void()>& between = nullptr) {
        made.push_back(std::make_unique<Recorded>());
        Recorded* r = made.back().get();
        gpu.NewList(&r->allocator, &r->list);
        r->list->SetDescriptorHeaps(1, &game.heap);  // the game's heap, bound as in its lighting list
        ff7rt::capture::Manager::SceneView sv;
        const bool built = manager.AtSunDraw(r->list, &r->work, sun_view->GetGPUVirtualAddress(), key, &sv, &frames_why);
        manager.AtSunPassDone(r->list, &r->work);
        manager.AtClose(r->list, &r->work);
        r->list->Close();
        if (between) between();
        submit({r});
        return built ? manager.SceneInstances(key) : ~0u;
      };
      const auto present = [&]() {
        frames.Present();
        for (Recorded* r : recorded) {
          r->list->Release();
          r->allocator->Release();
          r->list = nullptr;
          r->allocator = nullptr;
        }
        recorded.clear();
      };
      const auto generated = [&]() { manager.AtPresent(); };  // a generated frame's present: no game frame
      const auto stats = [&]() { return manager.stats(); };
      const uint32_t environment = checks.empty() ? 0 : checks.back().instances;
      // A frame's scene in these scenarios (the base pass's draws only, and no check: the sections that cast nothing
      // in the game are left out, build 3): the environment and the casting draws' instances, from one list (build 3
      // (5d): a character's sections one instance, FakeDraws::BatchInstances).
      const auto batch_instances = [&](const std::vector<std::pair<size_t, size_t>>& lists, bool noncasters) {
        return draws.BatchInstances(lists, noncasters);
      };
      const uint32_t casting = draws.BatchInstances(false), all = draws.BatchInstances(true);
      const uint32_t a_frame = environment + casting;
      const uint32_t a_check_frame = environment + all;  // a frame recorded while a check is wanted: every draw

      // 1. Frames that overlap, as Unreal's worker threads record them: frame F's list closes, then frame F+1's
      // character list closes before F's lighting is recorded and F is presented. F's scene must hold F's characters
      // and props only (F+1's list is not submitted yet), and F+1's scene its own, from the list closed early, once it
      // is submitted. Presents of generated frames come in between (with frame generation ReShade sees every shown
      // frame); F+1's two lists go in one ExecuteCommandLists (no buffer state of ours may carry from one to the next:
      // GPU-based validation checks that); and a check sampled in F's list traces F's scene, the TLAS the pass traces,
      // with the same numbers as the last check, which built its own. F's scene has every draw, the sections that cast
      // nothing in the game too (its batch comes while the check is wanted); F+1's the casters only, as any frame's (its
      // batch, build 3 (5b), comes after F's check was traced; before it, F+1's list took them all at its close).
      {
        const ff7rt::capture::CheckResult own = checks.empty() ? ff7rt::capture::CheckResult{} : checks.back();
        const ff7rt::capture::Manager::Stats before = stats();
        manager.RequestCheck();
        generated();  // the manager's wants follow at a present: a check samples a frame begun after its request
        Recorded a, b, c;
        const uint32_t f0 = frames.game_frame + 1;  // two past the newest frame submitted (check_first_frame_)
        frames.game_frame += 3;
        record(true, ~size_t{0}, f0, &a, view_a);       // frame F: its base pass (the check's sample), characters
        record(false, ~size_t{0}, f0 + 1, &b, view_a);  // frame F+1's characters and props, closed early
        submit({&a});
        generated();                                    // a generated frame's present before F's lighting
        light_frame(0, f0);                             // F's lighting
        present();
        generated();
        record(true, 0, f0 + 1, &c, view_a);            // frame F+1's base pass
        submit({&c, &b});
        light_frame(1, f0 + 1);                         // F+1's lighting
        present();
        for (int i = 0; i < 4; ++i) frames.Run();  // the check read back
        const ff7rt::capture::Manager::Stats after = stats();
        const uint64_t late = after.late_draw_lists - before.late_draw_lists;
        const ff7rt::capture::CheckResult traced = checks.empty() ? ff7rt::capture::CheckResult{} : checks.back();
        std::printf("overlapping frames: frame F's scene %u instances (a check's frame: %u), F+1's %u (a frame's: %u); "
                    "they differ from the compute form on %llu and %llu pixels; lists submitted after their view's "
                    "scene %llu; the check of F against its scene: within 1%% %u, farther %u, nearer %u (the last check, "
                    "against its own scene: %u, %u, %u)\n",
                    instances[0], a_check_frame, instances[1], a_frame, static_cast<unsigned long long>(differ[0]),
                    static_cast<unsigned long long>(differ[1]), static_cast<unsigned long long>(late), traced.within,
                    traced.farther, traced.nearer, own.within, own.farther, own.nearer);
        check(ran[0] && ran[1], "overlapping frames: a pass did not run: " + frames_why);
        check(instances[0] == a_check_frame && instances[1] == a_frame,
              "overlapping frames: a frame's scene holds another frame's characters, or misses its own");
        check(differ[0] == 0 && differ[1] == 0, "overlapping frames: the shadows differ");
        check(late == 0, "overlapping frames: lists counted late");
        check(after.checks_sun_scene == before.checks_sun_scene + 1 && after.checks_own_scene == before.checks_own_scene,
              "overlapping frames: the check did not trace F's scene");
        check(traced.samples == own.samples && traced.within == own.within && traced.farther == own.farther &&
                  traced.nearer == own.nearer && traced.sky_both == own.sky_both &&
                  traced.instances + traced.draw_instances == a_check_frame,
              "overlapping frames: the check against F's scene differs from the last one against its own");
      }

      // 2. A second view in a frame (as a scene capture draws one), its View 10 m off (PreViewTranslation): its lists'
      // characters and props go into its own scene only, and a draw of it in a list of the first view is left out.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f2 = frames.game_frame++;
        Recorded a, b;
        record(true, ~size_t{0}, f2, &a, view_a, 1, view_b);  // view A's list, with one draw of view B in it
        record(false, 10, f2, &b, view_b);                    // view B's list: ten draws
        submit({&a, &b});
        light_frame(0, f2);
        const uint32_t in_b = scene_only(b_view, ff7rt::test::FakeViewKey(b_bytes, f2));
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const uint32_t b_placed = placed(b).count;
        std::printf("a second view: view A's scene %u instances (a frame's %u), view B's %u (the environment %u and the "
                    "%u instances of its ten draws); draws of another view than their list's %llu\n",
                    instances[0], a_frame, in_b, environment, b_placed,
                    static_cast<unsigned long long>(after.draws_other_view - before.draws_other_view));
        check(ran[0] && differ[0] == 0 && instances[0] == a_frame,
              "a second view: view A's scene or shadows changed: " + frames_why);
        check(b_placed != 0 && in_b == environment + b_placed, "a second view: view B's scene is not its own");
        check(after.draws_other_view == before.draws_other_view + 1, "a second view: the draw of view B in view A's list");
      }

      // 3. Sections new to the scene (dropped while not drawn, built anew) while frames overlap, as in 1: frame F+1's
      // character list closes first, then F's. Since build 3 (5b) a list only keeps its draws at its close, so nothing
      // is built there and no list of the view waits for another's builds: F's batch at its sun's draw builds them (the
      // frame's budget of builds) and F's scene has them, F+1's batch builds the rest. (Before it, F+1's list built them
      // at its close and F's, which runs before it on the GPU, had to leave them out.) What still races is a second
      // view's lighting (a scene capture's) recorded after F's sun's draw and submitted before F's lighting list: it runs
      // first on the GPU, so its batch may not place or refit a section F's batch builds, and with no BLAS before of a
      // new one it leaves each of them out.
      {
        frames.draws = false;
        for (int i = 0; i < 160; ++i) frames.Run();  // not drawn for kSectionUnseenFrames and a sweep after: dropped
        frames.draws = true;
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f3 = frames.game_frame;
        frames.game_frame += 2;
        Recorded a, b, c, d;
        record(false, ~size_t{0}, f3 + 1, &b, view_a);  // F+1's characters and props, closed first
        record(true, ~size_t{0}, f3, &a, view_a);       // F's base pass, characters and props
        record(false, ~size_t{0}, f3, &d, view_b);      // F's second view's characters and props
        const ff7rt::capture::Manager::Stats closed = stats();
        submit({&a, &d});
        ff7rt::capture::Manager::Stats f_batch, b_batch;  // once F's batch is recorded, once the second view's is
        uint32_t in_b = 0;
        const uint32_t in_f = scene_only(view, ff7rt::test::FakeViewKey(view_bytes, f3), [&]() {
          f_batch = stats();
          in_b = scene_only(b_view, ff7rt::test::FakeViewKey(b_bytes, f3));  // submitted first
          b_batch = stats();
        });
        present();
        record(true, 0, f3 + 1, &c, view_a);
        submit({&c, &b});
        const uint32_t in_f1 = scene_only(view, ff7rt::test::FakeViewKey(view_bytes, f3 + 1));
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const uint64_t at_close = closed.sections_built - before.sections_built;
        const uint64_t f_built = f_batch.sections_built - closed.sections_built;
        const uint64_t f_taken = f_batch.draws - closed.draws;  // the draws F's batch placed
        const uint64_t b_waited = b_batch.sections_pending - f_batch.sections_pending;
        const uint64_t a_waited = after.sections_pending - before.sections_pending - b_waited;
        const uint32_t a_placed = placed(a).count, b_placed = placed(b).count, d_placed = placed(d).count;
        std::printf("a later frame's list closed first, with sections new to the scene: built at the lists' closes %llu, "
                    "by F's batch %llu (%u instances), by F+1's %llu (%u); the second view's batch, run before F's on the "
                    "GPU, waited for %llu sections of the %llu draws F's batch placed and placed %u instances; view A's "
                    "lists waited for %llu; F's scene %u instances, the second view's %u, F+1's %u (the environment %u, "
                    "a frame's %u)\n",
                    static_cast<unsigned long long>(at_close), static_cast<unsigned long long>(f_built), a_placed,
                    static_cast<unsigned long long>(after.sections_built - b_batch.sections_built), b_placed,
                    static_cast<unsigned long long>(b_waited), static_cast<unsigned long long>(f_taken), d_placed,
                    static_cast<unsigned long long>(a_waited), in_f, in_b, in_f1, environment, a_frame);
        check(at_close == 0 && f_built != 0 && a_waited == 0,
              "a later frame's BLAS builds: built at a list's close, or a list of view A waited for another's builds");
        check(b_waited == f_taken && d_placed == 0 && in_b == environment,
              "a later frame's BLAS builds: the second view's batch took a section F's batch builds after it");
        check(a_placed != 0 && in_f == environment + a_placed && in_f1 == environment + b_placed && in_f1 == a_frame,
              "a later frame's BLAS builds: a scene misses the sections its batch built");
        for (int i = 0; i < 8; ++i) frames.Run();  // everything built again
      }

      // 4. Sections built AGAIN (each character every 64 frames) while frames overlap, as in 3: F's batch rebuilds the
      // due ones and F+1's batch refits the new BLASes, so both scenes have every character with the same shadows, and
      // no list of the view keeps to a BLAS before or leaves one out. (Before build 3 (5b) F+1's early list rebuilt them
      // and F's kept to the BLAS before; session 14: 19-148 sections a window were left out until it did.) The second
      // view's batch, recorded after F's sun's draw and run before it on the GPU, refits each of them from the BLAS
      // before, so its scene has every character too. Frames until F's batch rebuilds one.
      {
        bool seen = false;
        for (int attempt = 0; attempt < 80 && !seen; ++attempt) {
          const ff7rt::capture::Manager::Stats before = stats();
          const uint32_t f4 = frames.game_frame;
          frames.game_frame += 2;
          Recorded a, b, c, d;
          record(false, ~size_t{0}, f4 + 1, &b, view_a);  // F+1's characters and props, closed first
          record(true, ~size_t{0}, f4, &a, view_a);       // F's
          record(false, ~size_t{0}, f4, &d, view_b);      // F's second view's
          const ff7rt::capture::Manager::Stats closed = stats();
          submit({&a, &d});
          ff7rt::capture::Manager::Stats f_batch, b_batch;
          uint32_t in_b = 0;
          light_frame(0, f4, [&]() {  // F's batch rebuilds the due ones
            f_batch = stats();
            in_b = scene_only(b_view, ff7rt::test::FakeViewKey(b_bytes, f4));  // submitted first
            b_batch = stats();
          });
          present();
          record(true, 0, f4 + 1, &c, view_a);
          submit({&c, &b});
          light_frame(1, f4 + 1);
          present();
          const ff7rt::capture::Manager::Stats after = stats();
          const uint64_t rebuilt = f_batch.sections_built - closed.sections_built;
          if (rebuilt == 0) continue;
          seen = true;
          const uint64_t at_close = closed.sections_built - before.sections_built;
          const uint64_t b_prior = b_batch.sections_prior - f_batch.sections_prior;
          const uint64_t b_left_out = b_batch.sections_pending - f_batch.sections_pending;
          const uint64_t a_prior = after.sections_prior - before.sections_prior - b_prior;
          const uint64_t a_left_out = after.sections_pending - before.sections_pending - b_left_out;
          const uint32_t frame_draws = a_frame - environment;
          const uint32_t a_placed = placed(a).count, b_placed = placed(b).count, d_placed = placed(d).count;
          std::printf("a later frame's rebuilds: F's batch built %llu sections again (after %d frames), %llu at the "
                      "lists' closes; view A's lists took the BLAS before for %llu, left out %llu; the second view's "
                      "batch took the BLAS before for %llu, left out %llu; placed F %u, F+1 %u, the second view %u "
                      "instances (a frame's %u); F's scene %u instances, F+1's %u, the second view's %u; they differ "
                      "from the compute form on %llu and %llu pixels\n",
                      static_cast<unsigned long long>(rebuilt), attempt + 1, static_cast<unsigned long long>(at_close),
                      static_cast<unsigned long long>(a_prior), static_cast<unsigned long long>(a_left_out),
                      static_cast<unsigned long long>(b_prior), static_cast<unsigned long long>(b_left_out), a_placed,
                      b_placed, d_placed, frame_draws, instances[0], instances[1], in_b,
                      static_cast<unsigned long long>(differ[0]), static_cast<unsigned long long>(differ[1]));
          check(at_close == 0 && a_prior == 0 && a_left_out == 0,
                "a later frame's rebuilds: a list of view A kept to a BLAS before or left a section out");
          check(b_prior == rebuilt && b_left_out == 0,
                "a later frame's rebuilds: the second view's batch did not keep to the BLAS before for every section F's "
                "batch built again");
          check(a_placed == frame_draws && b_placed == frame_draws && d_placed == frame_draws && in_b == a_frame &&
                    instances[0] == framed_instances && instances[1] == framed_instances,
                "a later frame's rebuilds: a scene misses a section");
          check(ran[0] && ran[1] && differ[0] == 0 && differ[1] == 0,
                "a later frame's rebuilds: the shadows differ: " + frames_why);
        }
        check(seen, "a later frame's rebuilds: no section was due in 80 frames");
      }

      // Whether the log notes a late list since the last Report.
      const auto late_noted = [&]() {
        bool noted = false;
        for (const std::string& line : manager.Report()) noted = noted || line.find("Late list:") != std::string::npos;
        return noted;
      };

      // 5. A frame whose sun's draw, and with it the scene, is recorded before its character and prop list is
      // submitted (session 15's late lists: in menus, while loading, at moments while walking): that list runs before
      // the lighting on the queue, and the scene takes its characters and props when the lighting is submitted (build
      // 3 (2)), so it has them all, with the same shadows, and nothing is late.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();  // the notes so far
        const uint32_t f5 = frames.game_frame++;
        Recorded a, b;
        record(true, 0, f5, &a, view_a);            // F's base pass, no characters
        record(false, ~size_t{0}, f5, &b, view_a);  // F's characters and props, closed but not yet submitted
        submit({&a});
        light_frame(0, f5, [&]() { submit({&b}); });  // F's lighting recorded, its characters' list submitted, then it
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t b_placed = placed(b).count;
        std::printf("a frame's lighting recorded before its characters' list is submitted: the scene %u instances "
                    "(a frame's %u; the list placed %u); it differs from the compute form on %llu pixels; lists counted "
                    "late %llu, noted: %s\n",
                    instances[0], a_frame, b_placed, static_cast<unsigned long long>(differ[0]),
                    static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists),
                    noted ? "yes" : "no");
        check(ran[0] && b_placed == a_frame - environment && instances[0] == a_frame && differ[0] == 0,
              "a frame's lighting recorded first: its scene misses the characters' list submitted before it: " +
                  frames_why);
        check(after.late_draw_lists == before.late_draw_lists && !noted,
              "a frame's lighting recorded first: its characters' list counted late");
      }

      // 6. A frame's character and prop list closed and submitted after its lighting (its scene's characters already
      // chosen): closed after the sun's draw, it is processed in itself (the fallback of build 3 (5b)); it runs after
      // the lighting on the queue, so it is left out of the scene, counted late and noted.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();
        const uint32_t f6 = frames.game_frame++;
        Recorded a, b;
        record(true, 0, f6, &a, view_a);  // F's base pass, no characters
        submit({&a});
        light_frame(0, f6);                         // F's lighting, no characters submitted yet
        record(false, ~size_t{0}, f6, &b, view_a);  // F's characters and props, after it
        submit({&b});
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t b_placed = placed(b).count;
        std::printf("a frame's characters submitted after its lighting: the scene %u instances (the environment %u); "
                    "the list placed %u in itself (%llu), lists counted late %llu, noted: %s\n",
                    instances[0], environment, b_placed,
                    static_cast<unsigned long long>(after.draw_lists_in_place - before.draw_lists_in_place),
                    static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists),
                    noted ? "yes" : "no");
        check(ran[0] && instances[0] == environment && b_placed == a_frame - environment &&
                  after.draw_lists_in_place == before.draw_lists_in_place + 1 &&
                  after.late_draw_lists == before.late_draw_lists + 1 && noted,
              "a frame's characters submitted after its lighting: not left out, counted late and noted");
      }

      // 7. The gather itself (scene_gather.hlsl): a frame's view with two character and prop lists, both submitted
      // before its lighting. The scene's character and prop slots hold the two lists' blocks of the draw ring byte for
      // byte, in the batch's order (the lists'), and every slot after them an inactive instance (all zeros). (The
      // scenarios above compare our pass with the compute form, which traces a scene gathered the same way.)
      {
        const uint32_t f7 = frames.game_frame++;
        Recorded a, b;
        record(true, 20, f7, &a, view_a);           // F's base pass and its first 20 draws
        record(false, ~size_t{0}, f7, &b, view_a);  // all its draws: the characters a took are left out
        submit({&a, &b});
        light_frame(0, f7);
        present();
        ff7rt::capture::Manager::SceneCounts sc;
        const bool found = manager.SceneOf(ff7rt::test::FakeViewKey(view_bytes, f7), &sc);
        constexpr uint32_t kSlots = ff7rt::capture::Manager::kSceneDrawSlots;
        const size_t at = (size_t{sc.first} + sc.environment) * 64;
        const ff7rt::capture::Manager::ListBlock pa = placed(a), pb = placed(b);
        const std::vector<uint8_t> slots = gpu.Read(manager.instances(), at + size_t{kSlots} * 64);
        const std::vector<uint8_t> ring =
            gpu.Read(manager.draw_ring(), size_t{std::max(pa.first + pa.count, pb.first + pb.count)} * 64);
        size_t unlike = 0, not_inactive = 0;
        const auto compare = [&](uint32_t slot, const ff7rt::capture::Manager::ListBlock& block) {
          for (uint32_t i = 0; i < block.count; ++i)
            unlike += memcmp(slots.data() + at + (size_t{slot} + i) * 64, ring.data() + (size_t{block.first} + i) * 64,
                             64) != 0;
        };
        compare(0, pa);
        compare(pa.count, pb);
        for (uint32_t i = pa.count + pb.count; i < kSlots; ++i) {
          const uint8_t* d = slots.data() + at + size_t{i} * 64;
          not_inactive += std::any_of(d, d + 64, [](uint8_t x) { return x != 0; });
        }
        std::printf("the gather: a frame's two lists placed %u and %u instances, its scene holds %u in its %u character "
                    "and prop slots; %zu of them unlike their list's in the draw ring, %zu slots after them not "
                    "inactive\n",
                    pa.count, pb.count, sc.draws, kSlots, unlike, not_inactive);
        check(found && ran[0] && pa.count != 0 && pb.count != 0 && sc.draws == pa.count + pb.count && unlike == 0 &&
                  not_inactive == 0,
              "the gather: the scene's character and prop slots are not the lists' blocks, then inactive");
      }

      // 8. A list of a frame's view closed after its sun's draw (the scene and the frame's batch recorded) but submitted
      // before the lighting, as a worker thread's list can be: processed in itself (the fallback of build 3 (5b), its
      // own block of the draw ring), it runs before the lighting on the queue, and the scene takes its block when the
      // lighting is submitted. Its characters already in the batch are left out (taken there), its props placed again.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();
        const uint32_t f8 = frames.game_frame++;
        Recorded a, b;
        record(true, 20, f8, &a, view_a);  // F's base pass and its first 20 draws: kept for the batch
        submit({&a});
        light_frame(0, f8, [&]() {
          record(false, ~size_t{0}, f8, &b, view_a);  // all its draws, closed after the sun's draw
          submit({&b});
        });
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t a_placed = placed(a).count, b_placed = placed(b).count;
        std::printf("a list closed after its frame's sun's draw and submitted before the lighting: batches at the sun's "
                    "draw %llu, lists processed in themselves %llu; the batch placed %u instances, the list %u; the "
                    "scene %u (the environment %u); it differs from the compute form on %llu pixels; lists counted late "
                    "%llu, noted: %s\n",
                    static_cast<unsigned long long>(after.batches_sun - before.batches_sun),
                    static_cast<unsigned long long>(after.draw_lists_in_place - before.draw_lists_in_place), a_placed,
                    b_placed, instances[0], environment, static_cast<unsigned long long>(differ[0]),
                    static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists),
                    noted ? "yes" : "no");
        check(after.batches_sun == before.batches_sun + 1 && after.draw_lists_in_place == before.draw_lists_in_place + 1,
              "a list closed after the sun's draw: not processed in itself after the frame's batch");
        check(ran[0] && a_placed != 0 && b_placed != 0 && instances[0] == environment + a_placed + b_placed &&
                  differ[0] == 0,
              "a list closed after the sun's draw: the scene misses its block, or the shadows differ: " + frames_why);
        check(after.late_draw_lists == before.late_draw_lists && !noted,
              "a list closed after the sun's draw: counted late");
      }

      // 9. A frame's characters and props in two lists closed before its sun's draw, the first submitted only after the
      // lighting, the second before it: the batch at the sun's draw takes both (when a list will be submitted is not
      // known then), each character from the second (a list submitted already runs before the lighting), and the
      // first's block never joins the scene: the scene has the frame's characters and props once, from the second, and
      // the first is counted late and noted.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        manager.Report();
        const uint32_t f9 = frames.game_frame++;
        Recorded a, x, y;
        record(true, 0, f9, &a, view_a);            // F's base pass, no characters
        record(false, ~size_t{0}, f9, &x, view_a);  // F's characters and props, submitted after the lighting
        record(false, ~size_t{0}, f9, &y, view_a);  // again (as a shadow pass draws them), submitted before it
        submit({&a, &y});
        light_frame(0, f9);
        submit({&x});
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        const bool noted = late_noted();
        const uint32_t x_placed = placed(x).count, y_placed = placed(y).count;
        std::printf("a frame's characters in a list submitted after the lighting and in one submitted before it: the "
                    "batch placed %u and %u instances; the scene %u (a frame's %u); it differs from the compute form on "
                    "%llu pixels; lists counted late %llu, noted: %s\n",
                    x_placed, y_placed, instances[0], a_frame, static_cast<unsigned long long>(differ[0]),
                    static_cast<unsigned long long>(after.late_draw_lists - before.late_draw_lists),
                    noted ? "yes" : "no");
        check(ran[0] && x_placed != 0 && y_placed == a_frame - environment && instances[0] == a_frame &&
                  differ[0] == 0,
              "lists closed before the sun's draw: the scene does not have the frame's characters once, from the list "
              "submitted before the lighting: " + frames_why);
        check(after.late_draw_lists == before.late_draw_lists + 1 && noted,
              "lists closed before the sun's draw: the one submitted after the lighting not counted late and noted");
      }

      // 10. A frame's characters and props in 16 lists (consecutive shares of its draws, as Unreal's worker threads
      // record a pass in several lists), each closed and submitted before the lighting: one batch at the sun's draw
      // takes them all (build 3 (5a): a list's work cost about 0.1 ms of GPU time each), a block per list, consecutive
      // and in the lists' order, and the scene and the shadows are one list's.
      {
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f10 = frames.game_frame++;
        constexpr size_t kLists = 16;
        std::vector<Recorded> shares(kLists);
        Recorded a;
        record(true, 0, f10, &a, view_a);
        const size_t n = draws.draws.size();
        for (size_t k = 0; k < kLists; ++k)
          record(false, n * (k + 1) / kLists - n * k / kLists, f10, &shares[k], view_a, 0, {}, n * k / kLists);
        submit({&a});
        for (Recorded& share : shares) submit({&share});
        light_frame(0, f10);
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        uint32_t sum = 0, next = ~0u, blocks = 0;
        bool consecutive = true;
        for (const Recorded& share : shares) {
          const ff7rt::capture::Manager::ListBlock block = placed(share);
          if (block.count == 0) continue;
          consecutive = consecutive && (next == ~0u || block.first == next);
          next = block.first + block.count;
          sum += block.count;
          ++blocks;
        }
        std::vector<std::pair<size_t, size_t>> share_draws;
        for (size_t k = 0; k < kLists; ++k)
          share_draws.push_back({n * k / kLists, n * (k + 1) / kLists - n * k / kLists});
        const uint32_t shares_frame = environment + batch_instances(share_draws, false);
        std::printf("a frame's characters and props in %zu lists: batches at the sun's draw %llu, lists processed in "
                    "themselves %llu; %u blocks, %u instances (consecutive, in the lists' order: %s); the scene %u "
                    "(these lists' %u, a frame's in one list %u); it differs from the compute form on %llu pixels\n",
                    kLists, static_cast<unsigned long long>(after.batches_sun - before.batches_sun),
                    static_cast<unsigned long long>(after.draw_lists_in_place - before.draw_lists_in_place), blocks, sum,
                    consecutive ? "yes" : "no", instances[0], shares_frame, a_frame,
                    static_cast<unsigned long long>(differ[0]));
        check(after.batches_sun == before.batches_sun + 1 && after.draw_lists_in_place == before.draw_lists_in_place,
              "16 lists: not one batch at the sun's draw");
        check(ran[0] && blocks > 1 && consecutive && sum == shares_frame - environment &&
                  instances[0] == shares_frame && differ[0] == 0,
              "16 lists: the scene or the shadows are not one list's: " + frames_why);
      }

      // 11. The game draws with descriptors in several shader-visible heaps (docs/recon.md, "Session 18"): a frame's
      // characters and props in three lists, each list's descriptors in a heap of its own, none of them the one the
      // lighting list has bound. What the batch reads was staged at each list's close, with that list's heap bound, so
      // the scene and the shadows are one heap's, and the game's heap stays bound in the lighting list. (The batch as
      // session 18 ran it read the draws' descriptors at the sun's draw and left out every draw of another heap than
      // the lighting list's: most of the shadows were missing, and some flickered.) The bone rows of every character's
      // section are learned as its view holds them.
      {
        int heaps[3] = {};
        std::string heap_error;
        for (int& k : heaps) k = draws.AddHeap(gpu, &heap_error);
        check(heaps[0] > 0 && heaps[1] > 0 && heaps[2] > 0, "lists in three heaps: no heap: " + heap_error);
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f11 = frames.game_frame++;
        const uint64_t key = ff7rt::test::FakeViewKey(view_bytes, f11);
        Recorded a, thirds[3];
        record(true, 0, f11, &a, view_a);
        const size_t n = draws.draws.size();
        for (int k = 0; k < 3 && heaps[k] > 0; ++k) {  // the k-th third of the draws, its descriptors in heap heaps[k]
          Recorded* third = &thirds[k];
          gpu.NewList(&third->allocator, &third->list);
          ID3D12DescriptorHeap* h = draws.HeapAt(heaps[k]);
          third->list->SetDescriptorHeaps(1, &h);
          for (size_t i = n * k / 3; i < n * (k + 1) / 3; ++i) {
            ff7rt::capture::DrawRecord d = draws.Record(draws.draws[i], heaps[k]);
            d.view_frame = f11;
            d.view_key = key;
            manager.AtDraw(&third->work, d);
          }
          manager.AtClose(third->list, &third->work);
          third->Closed();
          third->list->Close();
        }
        submit({&a});
        for (Recorded& third : thirds) submit({&third});
        light_frame(0, f11);
        present();
        const ff7rt::capture::Manager::Stats after = stats();
        uint32_t sum = 0;
        for (const Recorded& third : thirds) sum += placed(third).count;
        uint32_t sections = 0, learned = 0;
        for (const ff7rt::test::FakeDraw& f : draws.draws) {
          if (!f.skinned()) continue;
          ++sections;
          learned += manager.BoneRowsOf(ff7rt::test::FakeDraws::Section(f)) == f.bones.size() / 4;
        }
        const size_t n_all = draws.draws.size();
        std::vector<std::pair<size_t, size_t>> third_draws;
        for (size_t k = 0; k < 3; ++k) third_draws.push_back({n_all * k / 3, n_all * (k + 1) / 3 - n_all * k / 3});
        const uint32_t thirds_frame = environment + batch_instances(third_draws, false);
        std::printf("a frame's characters and props in three lists, each in a descriptor heap of its own: they "
                    "placed %u instances, the scene %u (these lists' %u, a frame's in one list %u); it differs from "
                    "the compute form on %llu pixels; draws staged %llu, left out unstaged %llu; bone rows as their "
                    "views hold them for %u of %u character draws\n",
                    sum, instances[0], thirds_frame, a_frame, static_cast<unsigned long long>(differ[0]),
                    static_cast<unsigned long long>(after.draws_staged - before.draws_staged),
                    static_cast<unsigned long long>(after.draws_unstaged - before.draws_unstaged), learned, sections);
        check(ran[0] && sum == thirds_frame - environment && instances[0] == thirds_frame && differ[0] == 0 &&
                  after.draws_unstaged == before.draws_unstaged,
              "lists in three heaps: the scene or the shadows are not one heap's: " + frames_why);
        check(sections != 0 && learned == sections, "lists in three heaps: bone rows not learned as their views hold them");
      }

      // 12. A frame's characters and props in one list closed before its sun's draw and submitted after the lighting,
      // the only list that draws them, their sections new to the scene (dropped while not drawn), and the staging ring
      // first filled with NaNs (a slot's memory may hold anything): the batch reads that list's slots before the list
      // has run. Its block is in no scene (late), and its sections must come out sound: a first build from a slot
      // without its stamp takes the bind pose (built from the NaNs, its triangles would stay inactive through every
      // refit), so the next frame, its list in order, has the compute form's shadows.
      {
        frames.draws = false;
        for (int i = 0; i < 160; ++i) frames.Run();  // not drawn for kSectionUnseenFrames and a sweep after: dropped
        frames.draws = true;
        {
          const uint64_t bytes = manager.stage_ring()->GetDesc().Width;
          ID3D12Resource* nans = gpu.Upload(std::vector<uint8_t>(static_cast<size_t>(bytes), 0xFF));
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(manager.stage_ring(), 0, nans, 0, bytes);
          });
          nans->Release();
        }
        const ff7rt::capture::Manager::Stats before = stats();
        const uint32_t f12 = frames.game_frame++;
        Recorded a, x;
        record(true, 0, f12, &a, view_a);            // F's base pass, no characters
        record(false, ~size_t{0}, f12, &x, view_a);  // F's characters and props: kept, staged in x
        submit({&a});
        light_frame(0, f12);                         // the batch, from x's slots before x has run
        submit({&x});                                // late
        present();
        const ff7rt::capture::Manager::Stats late = stats();
        const uint32_t f13 = frames.game_frame++;
        Recorded b;
        record(true, ~size_t{0}, f13, &b, view_a);  // the next frame, in order
        submit({&b});
        light_frame(1, f13);
        present();
        std::printf("a late list alone with sections new to the scene, the staging filled with NaNs first: its frame's "
                    "batch built %llu sections, its scene %u instances (the environment %u), lists counted late %llu; "
                    "the next frame's scene %u (a frame's %u), it differs from the compute form on %llu pixels\n",
                    static_cast<unsigned long long>(late.sections_built - before.sections_built), instances[0],
                    environment, static_cast<unsigned long long>(late.late_draw_lists - before.late_draw_lists),
                    instances[1], a_frame, static_cast<unsigned long long>(differ[1]));
        check(late.sections_built != before.sections_built && instances[0] == environment &&
                  late.late_draw_lists == before.late_draw_lists + 1,
              "a late list alone: its frame's batch built nothing, or its block was in the scene");
        check(ran[1] && instances[1] == a_frame && differ[1] == 0,
              "a late list alone: a section built from its slots before it ran is not sound: " + frames_why);
      }
      b_view->Release();
    }
  }

  // Against the game's .x (byte 2 of B8G8R8A8). Where the game has a shadow within 6 pixels (a box filter of its
  // shadowed pixels, rows then columns).
  constexpr int kNear = 6;
  std::vector<uint8_t> rows(size_t{width} * height, 0), near_shadow(size_t{width} * height, 0);
  for (uint32_t y = 0; y < height; ++y) {
    int count = 0;
    const auto shadowed = [&](int x) { return attenuation[(size_t{y} * width + x) * 4 + 2] < 128 ? 1 : 0; };
    for (int x = 0; x < kNear && x < static_cast<int>(width); ++x) count += shadowed(x);
    for (int x = 0; x < static_cast<int>(width); ++x) {
      if (x + kNear < static_cast<int>(width)) count += shadowed(x + kNear);
      if (x - kNear - 1 >= 0) count -= shadowed(x - kNear - 1);
      rows[size_t{y} * width + static_cast<size_t>(x)] = count != 0;
    }
  }
  for (uint32_t x = 0; x < width; ++x) {
    int count = 0;
    for (int y = 0; y < kNear && y < static_cast<int>(height); ++y) count += rows[static_cast<size_t>(y) * width + x];
    for (int y = 0; y < static_cast<int>(height); ++y) {
      if (y + kNear < static_cast<int>(height)) count += rows[static_cast<size_t>(y + kNear) * width + x];
      if (y - kNear - 1 >= 0) count -= rows[static_cast<size_t>(y - kNear - 1) * width + x];
      near_shadow[static_cast<size_t>(y) * width + x] = count != 0;
    }
  }
  uint64_t facing = 0, ours_shadowed = 0, false_shadow = 0, missed = 0, both_shadowed = 0, away = 0;
  uint64_t clean = 0, clean_shadowed = 0, false_in_penumbra = 0;
  std::vector<uint8_t> picture(size_t{width} * 3 * height, 0);
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      const size_t i = size_t{y} * width + x;
      const uint8_t value = attenuation[i * 4 + 2];
      const uint32_t v = ours[i];
      picture[size_t{y} * width * 3 + x] = value;
      picture[size_t{y} * width * 3 + width + x] = v == 255 ? 255 : v == 0 ? 0 : v == 2 ? 40 : 128;
      uint8_t diff = 128;  // the sky or facing away
      if (v == 2) ++away;
      if (v == 0 || v == 255) {
        ++facing;
        const bool lit = value >= 128;
        ours_shadowed += v == 0;
        false_shadow += v == 0 && lit;
        false_in_penumbra += v == 0 && lit && value < 250;
        if (value >= 250 && near_shadow[i] == 0) {
          ++clean;
          clean_shadowed += v == 0;
        }
        missed += v == 255 && !lit;
        both_shadowed += v == 0 && !lit;
        diff = v == 0 && lit ? 0 : v == 255 && !lit ? 200 : 255;  // black: ours only; light gray: the game's only
      }
      picture[size_t{y} * width * 3 + 2 * width + x] = diff;
    }
  // Per shading model (G-buffer B alpha's low four bits).
  {
    struct Counts {
      uint64_t pixels = 0, traced = 0, away = 0, ours_shadowed = 0, false_shadow = 0, clean = 0, clean_shadowed = 0;
      uint64_t away_traced = 0, away_ours_lit = 0, away_game_lit = 0, away_both_lit = 0;
    } per[16];
    const std::vector<uint8_t> gbuffer_a_raw = ff7rt::test::ReadFile(argv[5]);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x;
        const uint32_t v = ours[i];
        if (v == 3) continue;  // the sky
        const uint32_t model = gbuffer_b_raw[i * 4 + 3] & 15u;
        Counts& c = per[model];
        ++c.pixels;
        uint32_t packed = 0;
        memcpy(&packed, gbuffer_a_raw.data() + i * 4, 4);
        float n[3] = {(packed & 1023) / 1023.0f * 2 - 1, ((packed >> 10) & 1023) / 1023.0f * 2 - 1,
                      ((packed >> 20) & 1023) / 1023.0f * 2 - 1};
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        const float ndl = length > 0 ? (n[0] * to_sun[0] + n[1] * to_sun[1] + n[2] * to_sun[2]) / length : 0;
        const uint8_t value = attenuation[i * 4 + 2];
        const bool lit = value >= 128;
        if (v == 2) {
          ++c.away;
          continue;
        }
        ++c.traced;
        c.ours_shadowed += v == 0;
        c.false_shadow += v == 0 && lit;
        if (value >= 250 && near_shadow[i] == 0) {
          ++c.clean;
          c.clean_shadowed += v == 0;
        }
        if (ndl <= 0) {
          ++c.away_traced;
          c.away_ours_lit += v == 255;
          c.away_game_lit += lit;
          c.away_both_lit += v == 255 && lit;
        }
      }
    for (uint32_t m = 0; m < 16; ++m) {
      const Counts& c = per[m];
      if (c.pixels == 0) continue;
      std::printf("  shading model %u: %llu pixels, %llu traced (%llu facing away, no ray); we shadow %llu, %llu of "
                  "them lit in the game; fully lit in the game away from its shadows %llu, %llu of them shadowed by "
                  "us",
                  m, static_cast<unsigned long long>(c.pixels), static_cast<unsigned long long>(c.traced),
                  static_cast<unsigned long long>(c.away), static_cast<unsigned long long>(c.ours_shadowed),
                  static_cast<unsigned long long>(c.false_shadow), static_cast<unsigned long long>(c.clean),
                  static_cast<unsigned long long>(c.clean_shadowed));
      if (c.away_traced != 0)
        std::printf("; traced facing away %llu: lit by us %llu, in the game %llu, both %llu",
                    static_cast<unsigned long long>(c.away_traced), static_cast<unsigned long long>(c.away_ours_lit),
                    static_cast<unsigned long long>(c.away_game_lit), static_cast<unsigned long long>(c.away_both_lit));
      std::printf("\n");
    }
    // Hair (7) no longer shadows itself (session of 2026-11-14: 281 pixels with the normal offset on its tangent,
    // 35 now), and skin (3) facing away is lit where the game lights it (0 of 699 before, 633 now).
    const Counts &hair = per[7], &skin = per[3];
    check(hair.pixels == 0 || hair.false_shadow * 100 <= hair.pixels,
          "hair we shadow and the game lights: " + std::to_string(hair.false_shadow) + " of " +
              std::to_string(hair.pixels) + " pixels");
    check(skin.away_game_lit == 0 || skin.away_both_lit * 10 >= skin.away_game_lit * 8,
          "skin facing away that the game lights, lit by us: " + std::to_string(skin.away_both_lit) + " of " +
              std::to_string(skin.away_game_lit));
  }
  const double false_rate = ours_shadowed ? double(false_shadow) / ours_shadowed : 0;
  const double clean_rate = clean ? double(clean_shadowed) / clean : 1;
  check(ours_shadowed != 0, "no pixel shadowed by our scene");
  check(clean > 100000, "too few pixels fully lit in the game away from its shadows");
  check(clean_rate <= 0.002, "where the game is fully lit away from its shadows we shadow " +
                                 std::to_string(clean_shadowed) + " of " + std::to_string(clean) + " pixels");
  check(false_rate <= 0.025, "false shadows: " + std::to_string(false_shadow) + " of our " +
                                 std::to_string(ours_shadowed) + " shadowed pixels are lit in the game");
  std::printf("pixels facing the sun %llu (away %llu): we shadow %llu, %llu of them in the game's shadow too "
              "(%.2f%% lit in the game, %llu of those in its penumbra); the game's shadows we lack: %llu (our scene "
              "is part of Kalm's)\nfully lit in the game with no shadow of its own within %d pixels: %llu, of them "
              "shadowed by us %llu (%.3f%%)\n",
              static_cast<unsigned long long>(facing), static_cast<unsigned long long>(away),
              static_cast<unsigned long long>(ours_shadowed), static_cast<unsigned long long>(both_shadowed),
              100 * false_rate, static_cast<unsigned long long>(false_in_penumbra),
              static_cast<unsigned long long>(missed), kNear, static_cast<unsigned long long>(clean),
              static_cast<unsigned long long>(clean_shadowed), 100 * clean_rate);
  if (!image.empty()) {
    std::ofstream file(image, std::ios::binary);
    const uint32_t size[2] = {width * 3, height};
    file.write(reinterpret_cast<const char*>(size), 8);
    file.write(reinterpret_cast<const char*>(picture.data()), picture.size());
  }

  light_cb->Release();
  hits->Release();
  out->Release();
  heap->Release();
  pso->Release();
  root->Release();
  gbuffer->Release();
  gbuffer_b->Release();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
