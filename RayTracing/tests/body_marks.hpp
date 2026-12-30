// The marks of a character's strands (src/geometry/body_marks.hlsl), on fit_seen_test's camera: one cut-out card before
// the wall, and a picture of things that lie on it, close behind it, farther behind and before it, of every shading
// model, in a view that is only part of its textures and no whole number of words wide. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string>
#include <vector>

#include "capture/survey.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu.hpp"
#include "gpu/view_layout.h"
#include "lighting_sanity.hpp"
#include "textures.hpp"

namespace ff7rt::test {

// The card's distance from the camera, instance 1 of two scenes: a character's and a prop's.
inline constexpr float kMarksCard = 480;
struct MarkScenes {
  D3D12_GPU_VIRTUAL_ADDRESS character, prop;
};

inline void CheckBodyMarks(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, std::vector<float> view,
                           float near_plane, const MarkScenes& scenes) {
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kLeft = 5, kTop = 3;
  const uint32_t view_width = width - 9, view_height = height - 7;
  float* size = view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE / 4;
  size[0] = static_cast<float>(view_width), size[1] = static_cast<float>(view_height);
  size[2] = 1 / size[0], size[3] = 1 / size[1];
  float* low = view.data() + FF7RT_VIEW_RECT_MIN / 4;
  low[0] = kLeft, low[1] = kTop;

  // The picture: a column of pixels a shading model, those that may be a strand's first, and the sky's; a row a place,
  // by how far it is behind the card. (At the picture's corners the camera's ray is half as long again as it goes
  // ahead.)
  constexpr uint8_t kModels[] = {1, 8, 2, 6, 3, 5, 7, 9, 0};
  constexpr size_t kMayBe = 4, kColumns = std::size(kModels) + 1;
  struct Place {
    const char* name;
    float behind;
  };
  constexpr Place kPlaces[] = {{"on it", 0}, {"1.5 cm behind it", 1.5f}, {"10 cm behind it", 10}, {"before it", -1}};
  constexpr size_t kRows = std::size(kPlaces);
  const auto column_of = [&](uint32_t x) { return size_t{x} * kColumns / view_width; };
  const auto place_of = [&](uint32_t y) { return size_t{y} * kRows / view_height; };
  const size_t n = size_t{width} * height;
  // (Round the view's rect the card itself, as cloth is drawn: marked, if anything outside the view counted.)
  std::vector<uint8_t> depth(4 * n), material(4 * n, 0);
  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x) {
      const size_t p = size_t{y} * width + x;
      const bool inside = x >= kLeft && x - kLeft < view_width && y >= kTop && y - kTop < view_height;
      const size_t column = inside ? column_of(x - kLeft) : 1;
      const bool sky = column + 1 == kColumns;
      const float device = sky ? 0 : near_plane / (kMarksCard + (inside ? kPlaces[place_of(y - kTop)].behind : 0));
      std::memcpy(&depth[p * 4], &device, 4);
      material[p * 4 + 3] = sky ? 1 : kModels[column];
    }
  ComPtr<ID3D12Resource> view_buffer, depth_texture, material_texture, clothes, hair, fur, zeros;
  view_buffer.Attach(gpu.Upload(view));
  depth_texture.Attach(PixelTexture(gpu, depth, width, height, DXGI_FORMAT_R32_FLOAT));
  material_texture.Attach(PixelTexture(gpu, material, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
  std::vector<uint32_t> records = ClothesRecords(1);
  clothes.Attach(gpu.Upload(records));
  records[2] = 0;  // the same mask, of a section the game shades as hair
  hair.Attach(gpu.Upload(records));
  records[2] = 0xC0000000u;  // ... and of a character's fur or cloth that a second texture cuts out too (kAlphaStrands)
  fur.Attach(gpu.Upload(records));
  zeros.Attach(gpu.Upload(std::vector<uint32_t>(64, 0u)));
  ComPtr<ID3D12DescriptorHeap> heap;
  const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  if (!view_buffer || !depth_texture || !material_texture || !clothes || !hair || !fur || !zeros ||
      FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
    check(false, "the body marks' picture");
    return;
  }
  const UINT stride = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth_texture.Get(), nullptr, cpu);
  cpu.ptr += stride;
  gpu.device->CreateShaderResourceView(material_texture.Get(), nullptr, cpu);

  // What the card is: whose, whether the game shades it as hair, the word its mask has where the rays meet it, and by
  // the place of what is drawn whether the marks must name it (never skin, eyes, hair, an unlit thing or the sky).
  // Of one that a second texture cuts out too also the words of that and of the one that says where it does.
  enum class Of { kClothes, kHair, kProp, kStrands };
  struct Card {
    const char* name;
    Of of;
    uint32_t word, where, atlas;
    bool marked[kRows];
  };
  constexpr Card kCards[] = {
      {"a strand", Of::kClothes, kStrand, 0, 0, {true, true, false, false}},
      {"a hole beside one", Of::kClothes, kStrand << 1, 0, 0, {true, true, false, false}},
      {"one too thin for the mask", Of::kClothes, 0, 0, 0, {true, false, false, false}},
      {"cloth", Of::kClothes, kCloth, 0, 0, {}},
      {"hair", Of::kHair, kStrand, 0, 0, {}},
      {"a prop's", Of::kProp, kStrand, 0, 0, {}},
      {"a strand of a second texture", Of::kStrands, kCloth, kCloth, kStrand, {true, true, false, false}},
      {"one too thin for that", Of::kStrands, kCloth, kCloth, 0, {true, false, false, false}},
      {"cloth, whole in both", Of::kStrands, kCloth, kCloth, kCloth, {}},
      {"cloth where the second does nothing", Of::kStrands, kCloth, 0, kStrand, {}},
  };
  for (const Card& card : kCards) {
    std::vector<uint32_t> slots(size_t{3} * survey::kMaskSlotBytes / 4, 0u);
    slots[0] = card.word;
    slots[survey::kMaskSlotBytes / 4] = card.where;
    slots[size_t{2} * survey::kMaskSlotBytes / 4] = card.atlas;
    ComPtr<ID3D12Resource> mask;
    mask.Attach(gpu.Upload(slots));
    if (!mask) {
      check(false, "a card's mask");
      return;
    }
    scene_fit::MarkInputs in;
    in.depth = heap->GetGPUDescriptorHandleForHeapStart();
    in.gbuffer_b = {in.depth.ptr + stride};
    in.view = view_buffer->GetGPUVirtualAddress();
    in.width = view_width;
    in.height = view_height;
    in.tlas = card.of == Of::kProp ? scenes.prop : scenes.character;
    in.records = (card.of == Of::kHair ? hair : card.of == Of::kStrands ? fur : clothes)->GetGPUVirtualAddress();
    in.uv_soup = zeros->GetGPUVirtualAddress();
    in.masks = mask->GetGPUVirtualAddress();
    std::copy_n(kClothesLimits, 2, in.alpha_limits);
    in.alpha_limits[2] = 3;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, heap.GetAddressOf());
      scene_fit::RecordMarks(list, in);
    });
    const uint64_t bytes = scene_fit::MarksBytes(view_width, view_height);
    const std::vector<uint32_t> words = gpu.ReadArray<uint32_t>(scene_fit::Buffer(), bytes / 4);
    if (words.size() != bytes / 4) {
      check(false, "the body marks: nothing read back");
      return;
    }
    const uint32_t row = FF7RT_BODY_MARKS_ROW(view_width);
    uint32_t marked[kRows] = {}, seen[kRows] = {}, others = 0, stray = 0;
    for (uint32_t y = 0; y < view_height; ++y)
      for (uint32_t x = 0; x < row * 32; ++x) {
        const bool bit = ((words[FF7RT_BODY_MARKS_AT + y * row + x / 32] >> (x % 32)) & 1u) != 0;
        if (x >= view_width) {
          stray += bit;
        } else if (column_of(x) >= kMayBe) {
          others += bit;
        } else {
          ++seen[place_of(y)];
          marked[place_of(y)] += bit;
        }
      }
    std::printf("Body marks, %s:", card.name);
    for (size_t p = 0; p < kRows; ++p) {
      std::printf(" %s %u of %u;", kPlaces[p].name, marked[p], seen[p]);
      check(seen[p] > 0 && marked[p] == (card.marked[p] ? seen[p] : 0u),
            std::string("body marks, ") + card.name + ": what lies " + kPlaces[p].name);
    }
    std::printf(" skin, eyes, hair, unlit and sky %u; past the view %u\n", others, stray);
    check(others == 0, std::string("body marks on what can be no strand of another model: ") + card.name);
    check(stray == 0, "body marks past the view's width");
  }
}

}  // namespace ff7rt::test
