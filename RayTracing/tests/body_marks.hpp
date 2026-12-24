// The marks of what the game draws on a character's skin (src/body_marks.hlsl), on fit_seen_test's camera: a face half
// a metre away with a brow on it, a coat beside it and a wall behind, in a view that is only part of its textures and
// no whole number of words wide. SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <cstring>
#include <string>
#include <vector>

#include "gpu.hpp"
#include "scene_fit.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace ff7rt::test {

inline void CheckBodyMarks(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, std::vector<float> view,
                           float near_plane) {
  using Microsoft::WRL::ComPtr;
  constexpr uint32_t kLeft = 5, kTop = 3;
  const uint32_t view_width = width - 9, view_height = height - 7;
  float* size = view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE / 4;
  size[0] = static_cast<float>(view_width), size[1] = static_cast<float>(view_height);
  size[2] = 1 / size[0], size[3] = 1 / size[1];
  float* low = view.data() + FF7RT_VIEW_RECT_MIN / 4;
  low[0] = kLeft, low[1] = kTop;
  ComPtr<ID3D12Resource> view_buffer;
  view_buffer.Attach(gpu.Upload(view));

  // The view's pixels, later things over earlier ones; `marked`: what the marks must say of the thing.
  enum Marked { kNever, kAlways, kEither };
  struct Thing {
    const char* name;
    uint32_t x0, y0, x1, y1;
    uint8_t model;
    float away;  // of the face's distance
    Marked marked;
  };
  const Thing things[] = {
      {"the wall behind", 0, 0, view_width, view_height, 1, 2.0f, kNever},
      {"the face", 40, 30, 140, 110, 5, 1, kNever},
      {"a brow", 60, 40, 100, 48, 1, 1, kAlways},
      {"an eye", 66, 58, 90, 66, 9, 1, kNever},
      {"its lashes", 64, 55, 92, 58, 1, 1, kAlways},
      {"a lock of hair", 104, 30, 112, 70, 7, 1, kNever},
      {"a mask over the face, its rim", 60, 72, 130, 110, 1, 1, kEither},
      {"and its middle", 76, 88, 114, 94, 1, 1, kNever},
      {"a lamp post behind the ear", 141, 30, 152, 110, 1, 1.2f, kNever},
      {"a coat", 20, 30, 24, 110, 8, 1, kNever},
  };
  constexpr float kFace = 50;  // cm
  const auto marks_of = [&](float scale, std::vector<int>* thing_at) {
    const size_t n = size_t{width} * height;
    // Skin all round the view's rect, at the wall's distance: nothing outside the view may count.
    const float around = near_plane / (kFace * scale * things[0].away);
    std::vector<uint8_t> depth(4 * n), material(4 * n, 0);
    for (size_t p = 0; p < n; ++p) {
      std::memcpy(&depth[p * 4], &around, 4);
      material[p * 4 + 3] = 5;
    }
    thing_at->assign(size_t{view_width} * view_height, 0);
    for (int t = 0; t < static_cast<int>(std::size(things)); ++t)
      for (uint32_t y = things[t].y0; y < things[t].y1; ++y)
        for (uint32_t x = things[t].x0; x < things[t].x1; ++x) {
          const size_t p = size_t{y + kTop} * width + x + kLeft;
          const float device = near_plane / (kFace * scale * things[t].away);
          std::memcpy(&depth[p * 4], &device, 4);
          material[p * 4 + 3] = things[t].model;
          (*thing_at)[size_t{y} * view_width + x] = t;
        }
    std::vector<uint32_t> words;
    ComPtr<ID3D12Resource> depth_texture, material_texture;
    depth_texture.Attach(PixelTexture(gpu, depth, width, height, DXGI_FORMAT_R32_FLOAT));
    material_texture.Attach(PixelTexture(gpu, material, width, height, DXGI_FORMAT_R8G8B8A8_UNORM));
    ComPtr<ID3D12DescriptorHeap> heap;
    const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    if (!depth_texture || !material_texture || FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))))
      return words;
    const UINT stride = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
    gpu.device->CreateShaderResourceView(depth_texture.Get(), nullptr, cpu);
    cpu.ptr += stride;
    gpu.device->CreateShaderResourceView(material_texture.Get(), nullptr, cpu);
    scene_fit::MarkInputs in;
    in.depth = heap->GetGPUDescriptorHandleForHeapStart();
    in.gbuffer_b = {in.depth.ptr + stride};
    in.view = view_buffer->GetGPUVirtualAddress();
    in.width = view_width;
    in.height = view_height;
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, heap.GetAddressOf());
      scene_fit::RecordMarks(list, in);
    });
    words = gpu.ReadArray<uint32_t>(scene_fit::Buffer(), scene_fit::BufferBytes(view_width, view_height) / 4);
    return words;
  };
  std::vector<int> thing_at;
  for (const float scale : {1.0f, 6.0f}) {  // the face near; and so far away that a brow is a pixel or two high
    const std::vector<uint32_t> words = marks_of(scale, &thing_at);
    check(words.size() == scene_fit::BufferBytes(view_width, view_height) / 4, "the body marks: nothing read back");
    if (words.empty()) return;
    const uint32_t row = FF7RT_BODY_MARKS_ROW(view_width);
    uint32_t marked[std::size(things)] = {}, seen[std::size(things)] = {}, stray = 0;
    for (uint32_t y = 0; y < view_height; ++y)
      for (uint32_t x = 0; x < row * 32; ++x) {
        const bool bit = ((words[FF7RT_BODY_MARKS_AT + y * row + x / 32] >> (x % 32)) & 1u) != 0;
        if (x >= view_width) {
          stray += bit ? 1 : 0;
          continue;
        }
        const int t = thing_at[size_t{y} * view_width + x];
        ++seen[t];
        marked[t] += bit ? 1 : 0;
      }
    std::printf("Body marks, a face %.0f cm away:", kFace * scale);
    for (size_t t = 0; t < std::size(things); ++t) std::printf(" %s %u of %u;", things[t].name, marked[t], seen[t]);
    std::printf(" past the view %u\n", stray);
    check(stray == 0, "body marks past the view's width");
    for (size_t t = 0; t < std::size(things); ++t) {
      const bool near_enough = scale == 1;
      if (things[t].marked == kEither && near_enough) continue;
      const uint32_t want = things[t].marked == kAlways && near_enough ? seen[t] : 0;
      check(seen[t] > 0 && marked[t] == want,
            std::string("body marks on ") + things[t].name + ": " + std::to_string(marked[t]));
    }
  }
}

}  // namespace ff7rt::test
