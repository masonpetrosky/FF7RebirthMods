// Fixture-free sun, local shadow and AO checks for fit_seen_test's wall. We run the
// compute versions of the same HLSL with the constants packed by the in-game code.
// On skin, which the game blurs before Ray Reconstruction, the error left after such a blur
// is measured too, against the white noise every other pixel takes. On hair and on skin, the
// light that comes through a character's cut-out cards.
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "direct/screen_pass.hpp"
#include "geometry/draws.hpp"
#include "gpu.hpp"
#include "gpu/compute.hpp"
#include "kAoTrace.h"
#include "kLocalVisibility.h"
#include "kSunVisibility.h"
#include "textures.hpp"

namespace ff7rt::test {

struct LightingScenes {
  D3D12_GPU_VIRTUAL_ADDRESS clear, blocked, middle, distant, edge_left, edge_right;
  D3D12_GPU_VIRTUAL_ADDRESS edge_soft;  // the left edge from 180 cm off: some 30 pixels wide
  // A sheet of a character's cut-out cards kCardGaps[0] cm before the wall; three of them; one and a solid sheet past
  // it; a character's solid sheet and a prop's.
  D3D12_GPU_VIRTUAL_ADDRESS card, cards, card_and_sheet, body, prop;
  D3D12_GPU_VIRTUAL_ADDRESS touching;  // a sheet 2 cm before the wall
  D3D12_GPU_VIRTUAL_ADDRESS stale;     // our wall kLiftStale cm before the drawn one (ray_lift.hpp)
  // A card 5 cm before the wall, and two that lie on it as a brow does: 1 cm before skin, and 2 before hair, whose rays
  // to a light start 1.3 to 1.8 cm out at this distance from the camera (HairRayOrigin).
  D3D12_GPU_VIRTUAL_ADDRESS near_card, skin_card, hair_card;
  D3D12_GPU_VIRTUAL_ADDRESS near_body, far_body;  // a character's solid sheet 2 cm before the wall, and 90
  // A prop's face 90 cm before the wall with its back to it, as a hull's skin stands behind a cabin's porthole: drawn
  // from its front alone, and drawn from both sides.
  D3D12_GPU_VIRTUAL_ADDRESS skin, skin_shut;
  // A lining 50 cm before the wall with an opening of 1 m, and one of 7 cm: without that hull and with it
  // (scene_rays.hlsli, ThroughCrack).
  D3D12_GPU_VIRTUAL_ADDRESS window, window_hull, crack, crack_hull;
  D3D12_GPU_VIRTUAL_ADDRESS seam, separate_edges;
  // Missing ground under a ceiling, and the same ceiling ending at the wall.
  D3D12_GPU_VIRTUAL_ADDRESS roof, roof_edge;
  D3D12_GPU_VIRTUAL_ADDRESS beyond;    // sheet 30 m away above a horizontal divider at camera height
  D3D12_GPU_VIRTUAL_ADDRESS no_actor;  // of the moving scenes: without the one that moves
};
// What the rays read of a character's cut-out section that the game does not shade as hair (alpha.hlsli,
// kAlphaClothes): mesh records (two words a mesh, an instance's ID its first) that call instance `instance`'s one, and
// the masks' first word, where every ray meets it (its UVs are all 0): kept whole, as on a hood's cloth, or one texel
// of it, as on a strand of fur or a brow. The passes' alpha_limits with them: kClothesLimits; the UVs any buffer of
// zeros that long.
inline constexpr uint32_t kClothesLimits[3] = {16, 16, 1};
inline constexpr uint32_t kCloth = 0xFFFFFFFFu, kStrand = 1;
inline std::vector<uint32_t> ClothesRecords(uint32_t instance) {
  std::vector<uint32_t> words(size_t{2} * kClothesLimits[0], 0u);
  words[size_t{2} * instance] = 0x80000000u;
  words[size_t{2} * instance + 1] = 0xC0000000u | 31u << 21 | 31u << 12;  // 32 x 32 texels, the first slot
  return words;
}
inline std::vector<uint32_t> ClothesMask(uint32_t word) {
  std::vector<uint32_t> words(64, 0u);
  words[0] = word;
  return words;
}
inline constexpr float kCardGaps[3] = {30, 50, 70};

// `no_sun`: the same view where the game's own scales leave nothing of its sun (sun_scale.hlsli).
inline void CheckLighting(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                          ID3D12Resource* view, ID3D12Resource* no_sun, const LightingScenes& scenes) {
  using Microsoft::WRL::ComPtr;
  using screen::Kind;
  const size_t pixels = size_t{width} * height;
  // GBufferA: the wall's normal points towards the camera (-X). GBufferB: default lit.
  std::vector<uint8_t> bytes(4 * pixels);
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 1] = bytes[4 * i + 2] = 128;
  ComPtr<ID3D12Resource> normal, material, skin, hair, eye, dummy, clothes, cloth, strand, light;
  normal.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 3] = 1;
  material.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 3] = 5;  // the subsurface profile
  skin.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 3] = 7;  // hair
  hair.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  for (size_t i = 0; i < pixels; ++i) bytes[4 * i + 3] = 9;  // eye
  eye.Attach(PixelTexture(gpu, bytes, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  // The meshes are opaque. Bind valid storage for the unused cut-out geometry tables.
  dummy.Attach(gpu.Upload(std::vector<uint32_t>(64)));
  clothes.Attach(gpu.Upload(ClothesRecords(1)));
  cloth.Attach(gpu.Upload(ClothesMask(kCloth)));
  strand.Attach(gpu.Upload(ClothesMask(kStrand)));
  std::vector<float> rows(28);
  rows[7] = 1.0f / 2000;  // a point light at the camera, 20 m radius
  rows[12] = -1;          // a sun in the -X direction
  rows[20] = -2;          // no spot cone
  light.Attach(gpu.Upload(rows));
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 13,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  ComPtr<ID3D12DescriptorHeap> heap;
  if (!normal || !material || !skin || !hair || !eye || !light || !dummy || !clothes || !cloth || !strand ||
      FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
    check(false, "lighting test resources");
    return;
  }
  auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
  const auto increment = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
  enum Surface : uint32_t { kPlain, kSkin, kHair, kEye };  // a table of three each
  static constexpr Surface kBodies[] = {kHair, kSkin};
  static constexpr Surface kReceivers[] = {kSkin, kEye, kHair};
  for (auto* texture : {depth, normal.Get(), material.Get(), depth, normal.Get(), skin.Get(), depth, normal.Get(),
                        hair.Get(), depth, normal.Get(), eye.Get()}) {
    gpu.device->CreateShaderResourceView(texture, nullptr, cpu);
    cpu.ptr += increment;
  }
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  D3D12_DESCRIPTOR_RANGE1 range = {
      D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, 0};
  std::vector<D3D12_ROOT_PARAMETER1> params = {compute::RootTable(&range)};
  for (UINT i = 3; i <= 6; ++i) params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i, 0, none));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(compute::RootConstants(0, 99, screen::kConstants));
  params.push_back(compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));
  std::string error;
  ComPtr<ID3D12RootSignature> root;
  root.Attach(compute::MakeRootSignature(gpu.device, params, "lighting sanity", &error));
  if (!root) {
    check(false, error);
    return;
  }
  // Copy real samples through CopyMask. UV (0,0) lies between the four corners, including the last word of
  // the last slot. Rays at their centres also test each side of the old half-opacity cutoff. Leave slot zero free.
  constexpr uint32_t grid = draws::kMaskGrid, slots = 1 + draws::kHairMaskSlots;
  std::vector<uint8_t> alpha(grid * grid, 0);
  alpha[0] = 204;
  alpha[grid - 1] = 51;
  alpha.back() = 255;
  ComPtr<ID3D12Resource> texture, layers, records;
  texture.Attach(UploadTexture(gpu, DXGI_FORMAT_R8_UNORM, grid, grid, {alpha}));
  layers.Attach(gpu.Uav(size_t{slots} * grid * grid / 8));
  if (!texture || !layers || !draws::Initialize(gpu.device, &error)) {
    check(false, "hair mask: " + error);
    return;
  }
  gpu.device->CreateShaderResourceView(texture.Get(), nullptr, cpu);
  std::vector<uint32_t> sections(kClothesLimits[0] * 2, 0);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    ID3D12DescriptorHeap* heaps[] = {heap.Get()};
    list->SetDescriptorHeaps(1, heaps);
    auto srv = heap->GetGPUDescriptorHandleForHeapStart();
    srv.ptr += 12 * increment;
    draws::StageBatch batch;
    const uint32_t card = draws::RecordCopyMaskBatched(list, &batch, srv, layers->GetGPUVirtualAddress(), 1, true);
    for (int id = 1; id <= 3; ++id) {
      sections[2 * id] = 0x20000000u;  // kAlphaHair
      sections[2 * id + 1] = card;
    }
  });
  draws::Shutdown();
  records.Attach(gpu.Upload(sections));
  const auto test = [&](Kind kind, const auto& shader, const char* name) {
    ComPtr<ID3D12PipelineState> pso;
    pso.Attach(compute::MakePipeline(gpu.device, root.Get(), shader, sizeof(shader), name, &error));
    if (!pso) {
      check(false, error);
      return;
    }
    for (bool soft : {false, true}) {
      screen::Inputs in;
      in.kind = kind;
      in.ao_white = in.sun_disc = in.local_soft = soft;
      in.ao_rays = soft ? 1 : 2;
      in.ao_radius = 500;  // Original long-range stress case, independent of the player's radius.
      std::vector<float> previous;
      uint32_t frame = 0;
      Surface on = kPlain;
      ID3D12Resource* seen = view;
      // The card is of another section than hair, with this mask (null: of hair).
      ID3D12Resource* mask = nullptr;
      ComPtr<ID3D12Resource> uv;
      const auto section = [&](ID3D12Resource* of) {
        mask = of;
        for (int i = 0; i < 3; ++i) in.alpha_limits[i] = of != nullptr ? kClothesLimits[i] : 0;
      };
      const auto run = [&](D3D12_GPU_VIRTUAL_ADDRESS tlas, const char* place, double expected, double tolerance,
                           std::vector<float>* capture = nullptr) {
        in.ao_frame = in.local_frame = in.sun_frame = frame++;
        uint32_t constants[screen::kConstants];
        screen::PackConstants(in, constants);
        constants[4] = width;
        ComPtr<ID3D12Resource> out;
        out.Attach(gpu.Uav(pixels * 4));
        if (!out) {
          check(false, "lighting test output");
          return;
        }
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ID3D12DescriptorHeap* heaps[] = {heap.Get()};
          list->SetDescriptorHeaps(1, heaps);
          list->SetComputeRootSignature(root.Get());
          list->SetPipelineState(pso.Get());
          auto table = heap->GetGPUDescriptorHandleForHeapStart();
          table.ptr += UINT64{on} * 3 * increment;
          list->SetComputeRootDescriptorTable(0, table);
          list->SetComputeRootShaderResourceView(1, tlas);
          for (UINT i = 2; i <= 4; ++i) list->SetComputeRootShaderResourceView(i, dummy->GetGPUVirtualAddress());
          if (mask != nullptr) {
            list->SetComputeRootShaderResourceView(2, (uv ? records : clothes)->GetGPUVirtualAddress());
            if (uv) list->SetComputeRootShaderResourceView(3, uv->GetGPUVirtualAddress());
            list->SetComputeRootShaderResourceView(4, mask->GetGPUVirtualAddress());
          }
          list->SetComputeRootUnorderedAccessView(5, out->GetGPUVirtualAddress());
          list->SetComputeRootConstantBufferView(6, seen->GetGPUVirtualAddress());
          list->SetComputeRoot32BitConstants(7, screen::kConstants, constants, 0);
          list->SetComputeRootConstantBufferView(8, light->GetGPUVirtualAddress());
          list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
        });
        const std::string label = std::string(name) + (soft ? " RR " : " hard ") + place;
        double sum = 0;
        bool valid = true;
        if (kind == Kind::kAo) {
          auto samples = gpu.ReadArray<float>(out.Get(), pixels);
          size_t changed = 0;
          for (size_t i = 0; i < samples.size(); ++i) {
            const float a = samples[i];
            valid &= std::isfinite(a) && a >= 0 && a <= 1;
            sum += a;
            if (!previous.empty() && std::fabs(a - previous[i]) > 0.001f) ++changed;
          }
          if (capture) *capture = samples;
          if (soft && on == kPlain && tlas == scenes.blocked && in.ao_radius == 150) {
            if (!previous.empty()) check(changed > pixels * 0.8, label + " random sequence did not advance");
            previous = std::move(samples);
          }
        } else {
          // The shaders' ShareCode: 255 all of a pixel's rays, 0 none, else 100 + the percentage.
          size_t partial = 0;
          const auto codes = gpu.ReadArray<uint32_t>(out.Get(), pixels);
          std::vector<float> image(codes.size());
          const uint32_t rays = (in.shadow_pair ? 2u : 1u) << (on == kSkin ? in.skin_rays_shift : 0u);
          for (size_t i = 0; i < codes.size(); ++i) {
            const bool some = codes[i] > 100 && codes[i] < 200;
            const bool none = codes[i] == 4;  // (kNoSun: no ray, and lit as the game's own shadow pass writes it)
            valid &= none ? seen == no_sun && in.sun_scaled
                          : codes[i] == 0 || codes[i] == 255 || (some && (rays > 1 || on != kPlain));
            partial += some;
            image[i] = none ? 1.0f : some ? (codes[i] - 100) / 100.0f : codes[i] / 255.0f;
            sum += image[i];
          }
          if (capture) *capture = std::move(image);
          if (in.shadow_pair && tlas == scenes.edge_left) check(partial > 0, label + " no half-lit penumbra");
        }
        const double mean = sum / pixels;
        check(valid && std::abs(mean - expected) <= tolerance, label + " mean " + std::to_string(mean));
      };
      // What a blur leaves of the noise on skin: tiles of 8 x 8 pixels, about the game's blur on a near face,
      // in one frame against the mean of many. Every form keeps the light; a net over the pixels, whose
      // neighbours share the hemisphere or the source out between them, leaves far less in the tiles than
      // white noise with as many rays; and the rays added after a camera cut, less still.
      const auto skin_noise = [&](D3D12_GPU_VIRTUAL_ADDRESS tlas, double expected, double tolerance) {
        constexpr uint32_t kTile = 8, kFrames = 32;
        const size_t wide = width / kTile, tall = height / kTile;
        const auto tiles = [&](const std::vector<float>& image) {
          std::vector<double> mean(wide * tall);
          for (size_t y = 0; y < tall * kTile; ++y)
            for (size_t x = 0; x < wide * kTile; ++x)
              mean[(y / kTile) * wide + x / kTile] += image[y * width + x] / double(kTile * kTile);
          return mean;
        };
        on = kSkin;
        const auto error = [&](bool white, uint32_t shift) {
          in.skin_white = white;
          in.skin_rays_shift = shift;
          std::vector<std::vector<double>> frames;
          std::vector<double> settled(wide * tall);
          for (uint32_t f = 0; f < kFrames; ++f) {
            std::vector<float> image;
            run(tlas, white ? "skin, white" : "skin", expected, tolerance, &image);
            if (image.size() != pixels) return -1.0;
            frames.push_back(tiles(image));
            for (size_t t = 0; t < settled.size(); ++t) settled[t] += frames.back()[t] / kFrames;
          }
          double sum = 0;
          for (const auto& mean : frames)
            for (size_t t = 0; t < settled.size(); ++t) sum += std::pow(mean[t] - settled[t], 2);
          return std::sqrt(sum / double((kFrames - 1) * settled.size()));
        };
        const double white = error(true, 0), net = error(false, 0), twice = error(false, 1), four = error(false, 2);
        on = kPlain;
        in.skin_white = false;
        in.skin_rays_shift = 0;
        std::printf(
            "%s on skin, the error left in 8 x 8 pixels: %.4f white noise, %.4f a net, %.4f and %.4f with "
            "2 and 4 times the rays\n",
            name, white, net, twice, four);
        check(white > 0 && net >= 0 && net < 0.7 * white && twice < net && four < twice,
              std::string(name) + ": skin's rays leave blotches");
      };
      run(scenes.clear, "open", 1, 0);
      run(scenes.blocked, "blocked", 0, kind == Kind::kAo ? 0.08 : 0);
      run(scenes.clear, "open again", 1, 0);
      if (kind == Kind::kSun) {
        std::vector<float> seam, window;
        run(scenes.seam, "a seam across the receiver", 1, 0.02, &seam);
        run(scenes.separate_edges, "different sections beside the ray", 1, 0.02, &window);
        if (seam.size() == pixels && window.size() == pixels) {
          for (uint32_t y = height / 2 - 1; y <= height / 2; ++y)
            for (uint32_t x = width / 2 - 1; x <= width / 2; ++x) {
              const size_t i = y * width + x;
              check(seam[i] == 0 && window[i] == 1, "sun at a lining seam and through a window");
            }
        } else {
          check(false, "no sunlight image for the lining test");
        }
        in.sun_scaled = true;
        run(scenes.blocked, "blocked, the game's scales read", 0, 0);
        seen = no_sun;
        run(scenes.blocked, "where the game has no sun", 1, 0);
        in.sun_scaled = false;
        run(scenes.blocked, "where the game has no sun, its scales not read", 0, 0);
        seen = view;
      }
      if (kind != Kind::kAo) {
        // The 1000 cm wall is lit to the left of the sheet. Perspective moves the point
        // light's edge a little farther from centre. The return trip catches stale visibility.
        run(scenes.edge_left, "edge left", 0.375, 0.02);
        run(scenes.edge_right, "edge right", 0.625, 0.02);
        run(scenes.edge_left, "edge left again", 0.375, 0.02);
        run(scenes.distant, "distant caster", 0, 0);
        // Hair and skin (hair_light.hlsli): each card on the way takes its share of the light, a solid thing all of it.
        // To anything else a card is as solid as the rest.
        run(scenes.card, "behind a card", 0, 0);
        for (const Surface body : kBodies) {
          on = body;
          const std::string what = body == kHair ? "hair" : "skin";
          const auto brow = body == kHair ? scenes.hair_card : scenes.skin_card;
          run(scenes.clear, (what + ", open").c_str(), 1, 0);
          run(scenes.card, (what + " behind a card").c_str(), in.hair_lets, 0.005);
          run(scenes.cards, (what + " behind three cards").c_str(), std::pow(in.hair_lets, 3), 0.005);
          run(scenes.card_and_sheet, (what + " behind a card and a sheet").c_str(), 0, 0);
          run(scenes.blocked, (what + " behind a sheet").c_str(), 0, 0);
          // The sun's rays start 4 cm off the wall (5 m from the camera) and a few millimetres off skin.
          if (body == kSkin) run(scenes.touching, "skin behind a sheet that all but touches it", 0, 0);
          in.hair_lets = 0;
          run(scenes.card, (what + " behind a card that lets nothing past").c_str(), 0, 0);
          in.hair_lets = kHairLets;
          // A cut-out card that the game does not shade as hair is one of strands where its mask is torn, a brow or
          // fur, and as solid as any cloth where all of it is kept, however near it lies.
          run(brow, (what + " under a card that lies on it").c_str(), in.hair_lets, 0.005);
          section(strand.Get());
          run(scenes.card, (what + " behind a card of fur").c_str(), in.hair_lets, 0.005);
          run(brow, (what + " under a brow").c_str(), in.hair_lets, 0.005);
          section(cloth.Get());
          run(scenes.card, (what + " behind cut-out cloth").c_str(), 0, 0);
          run(brow, (what + " under cut-out cloth that lies on it").c_str(), 0, 0);
          section(nullptr);
        }
        // Only sunlight reaching skin and eyes takes coverage. Lamps and hair itself still take the binary mask
        // and the old per-layer scattering approximation. Each UV is constant across both triangles.
        const uint32_t before_coverage = frame;  // keep the existing noise measurements on the same samples
        section(layers.Get());
        in.alpha_limits[2] = slots;
        const auto through = [&](uint32_t half2, double transmission, bool kept) {
          uv.Attach(gpu.Upload(std::vector<uint32_t>(3 * kClothesLimits[1], half2)));
          for (const Surface body : kReceivers) {
            on = body;
            const bool measured = kind == Kind::kSun && on != kHair;
            const double one = measured ? transmission : kept ? in.hair_lets : 1;
            run(scenes.card, "hair coverage", one, 0.0051);
            const double three = std::pow(one, 3);
            run(scenes.cards, "three hair layers", three < 1.0 / 32 ? 0 : three, 0.0051);
            run(scenes.card_and_sheet, "hair and solid sheet", 0, 0);
          }
        };
        // +/- half a texel in half precision: 0x1400, 0x9400.
        through(0x14001400u, 0.2, true);
        through(0x14009400u, 0.8, false);
        through(0x94009400u, 0, true);
        through(0x94001400u, 1, false);
        through(0, 0.5, true);
        in.alpha_limits[2] = slots - 1;
        on = kSkin;
        run(scenes.card, "short coverage pool uses the binary mask", in.hair_lets, 0.005);
        uv.Reset();
        section(nullptr);
        frame = before_coverage;
        on = kPlain;
        if (kind == Kind::kSun) run(scenes.touching, "behind a sheet within its start", 1, 0);
        if (kind == Kind::kLocal) {
          run(scenes.body, "behind a character", 0, 0);
          run(scenes.prop, "behind a prop", 0, 0);
        }
        if (soft) {
          auto area = rows;
          area[24] = kind == Kind::kSun ? 0.25f : 120.0f;
          light.Attach(gpu.Upload(area));
          in.shadow_pair = true;
          run(scenes.clear, "quality open", 1, 0);
          run(scenes.edge_left, "quality edge", 0.375, 0.025);
          run(scenes.blocked, "quality closed", 0, 0);
          // Alternate the occluder between two positions. Accumulate each
          // pose separately, so a moving shadow does not count as noise.
          constexpr uint32_t samples = 24;
          const auto variance = [&](bool pair) {
            in.shadow_pair = pair;
            std::vector<double> sum(pixels * 2), squared(pixels * 2);
            const uint32_t start_frame = frame;
            for (uint32_t f = 0; f < samples; ++f)
              for (size_t side = 0; side < 2; ++side) {
                std::vector<float> image;
                run(side ? scenes.edge_right : scenes.edge_left, "moving edge", side ? 0.625 : 0.375, 0.025, &image);
                if (image.size() != pixels) return -1.0;
                for (size_t p = 0; p < pixels; ++p) {
                  const double v = image[p];
                  sum[side * pixels + p] += v;
                  squared[side * pixels + p] += v * v;
                }
              }
            frame = start_frame;  // same first disc draw for both presets
            double scatter = 0;
            for (size_t i = 0; i < sum.size(); ++i) scatter += squared[i] - sum[i] * sum[i] / samples;
            return scatter / (2 * pixels * (samples - 1));
          };
          const double single = variance(false), paired = variance(true);
          std::printf("%s moving shadow edge variance: %.6f one ray, %.6f pair (%.3f of one)\n", name, single, paired,
                      single > 0 ? paired / single : 0.0);
          check(single > 0 && paired >= 0 && paired < 0.48 * single,
                std::string(name) + " paired visibility does not beat two independent rays");
          in.shadow_pair = false;
          // (The point light's edge spreads from it: 125 cm at 320 cm is 195 cm on the wall.)
          skin_noise(scenes.edge_soft, kind == Kind::kSun ? 0.375 : 0.305, 0.025);
          light.Attach(gpu.Upload(rows));
        }
      } else {
        // For a parallel plane, cos^2(theta) is uniform. The expected raw AO
        // is the integral of min(1, q/u), where q = (gap/radius)^2. Use the
        // ray's offset at the centre of the 1000 cm wall. Retain the 150 cm
        // regression check alongside the current setting and the RR sample pair.
        const auto mean_ao = [&](double gap) {
          const double lift = in.ao_normal_bias + in.ao_normal_scale * 1000.0;
          const double ratio = std::clamp((gap - lift) / in.ao_radius, 0.0, 1.0);
          const double q = ratio * ratio;
          return q > 0 ? q * (1.0 - std::log(q)) : 0.0;
        };
        for (float radius : {150.0f, screen::kDefaultAoRadius}) {
          in.ao_radius = radius;
          run(scenes.blocked, "30 cm", mean_ao(30), 0.02);
          run(scenes.blocked, "30 cm next frame", mean_ao(30), 0.02);
          run(scenes.middle, "90 cm", mean_ao(90), 0.02);
          run(scenes.distant, "180 cm", 1, 0);
        }
        // Hair and skin: what each card takes of a ray falls with the distance as a solid thing's weight does. The mean
        // over the hemisphere (cos^2 uniform), added up.
        const auto past = [&](int cards) {
          constexpr int kSteps = 4096;
          double open = 0;
          for (int i = 0; i < kSteps; ++i) {
            double lets = 1;
            for (int c = 0; c < cards; ++c) {
              const double lift = in.ao_normal_bias + in.ao_normal_scale * 1000.0;
              const double reach = std::max(0.0, (kCardGaps[c] - lift) / in.ao_radius);
              lets *= 1 - (1 - in.hair_lets) * std::max(0.0, 1 - reach * reach * kSteps / (i + 0.5));
            }
            open += lets / kSteps;
          }
          return open;
        };
        run(scenes.card, "behind a card", mean_ao(kCardGaps[0]), 0.02);
        for (const Surface body : kBodies) {
          on = body;
          const std::string what = body == kHair ? "hair" : "skin";
          run(scenes.clear, (what + ", open").c_str(), 1, 0);
          run(scenes.card, (what + " behind a card").c_str(), past(1), 0.02);
          run(scenes.cards, (what + " behind three cards").c_str(), past(3), 0.02);
          run(scenes.blocked, (what + " behind a sheet").c_str(), mean_ao(30), 0.02);
          section(strand.Get());
          run(scenes.card, (what + " behind a card of fur").c_str(), past(1), 0.02);
          section(cloth.Get());
          run(scenes.card, (what + " behind cut-out cloth").c_str(), mean_ao(30), 0.02);
          section(nullptr);
        }
        on = kPlain;
        if (soft) {
          in.ao_rays = 2;
          run(scenes.blocked, "quality 30 cm", mean_ao(30), 0.02);
          run(scenes.middle, "quality 90 cm", mean_ao(90), 0.02);
          in.ao_rays = 1;
          skin_noise(scenes.blocked, mean_ao(30), 0.02);
        }
      }
    }
  };
  test(Kind::kSun, kSunVisibility, "sun shadow");
  test(Kind::kLocal, kLocalVisibility, "local shadow");
  test(Kind::kAo, kAoTrace, "ambient occlusion");
}

}  // namespace ff7rt::test
