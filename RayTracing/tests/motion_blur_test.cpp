// Offline check of the game's motion blur made after DLSS Ray Reconstruction (src/reconstruction/motion_blur.cpp,
// motion_blur.hlsl). motion_blur_test [--gbv] [--game <folder>] [--out <folder>] | --time
//   - nothing is wanted or given before the first Sharp; from then on the first of a picture's two draws is kept, given
//     for the input that the last one drew into and no other (a camera cut's), and none once Sharp is no longer called;
//   - Sharp gives the colour that the game's blur read, exactly;
// on pictures made here, twice the size of what was kept (and one of an odd size):
//   - nothing moves: the picture stays as it was, to the bit;
//   - all of it moves alike: each pixel is the mean along its motion, half to each side;
//   - a thing moves before a still ground: the ground far from it stays to the bit, the thing's edges soften over the
//     length of its motion, and no light is lost or made;
//   - the ground moves behind a still thing: the thing stays as sharp as it was;
//   - against the true mean over the frame's time, of things drawn at 128 moments of it: strands before a still ground,
//     hair at two speeds, a slow surface beside a fast one, a disc that turns. No grain, no lines, no edges of tiles.
// With --game <folder> of the game's own two pixel shaders (short_ps.bin, long_ps.bin:
// tools/rdc_scripts/rdc_shaderdump.py on 20426, 8225 and 8232; not in the repository), they draw things that move too,
// at the size of what was kept:
//   - ours is what the game makes of them, but for the grain of its random samples; where all moves alike, ours is
//     the nearer to the mean along the motion, by far; where a slow ground lies beside a fast thing, only the light is
//     the same (the game leaves such a ground partly sharp).
// --time: what the steps cost on the GPU instead, 1920x1080 blurred at 3840x2160 (no debug layer).
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include "../src/reconstruction/motion_blur.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

#include "../src/gpu/compute.hpp"
#include "../src/reconstruction/glare.hpp"
#include "gpu.hpp"
#include "kBlurRectangle.h"
#include "textures.hpp"

namespace {

using ff7rt::test::FloatToHalf;
using ff7rt::test::HalfToFloat;
namespace blur = ff7rt::motion_blur;

struct Image {  // four numbers a texel
  uint32_t width = 0, height = 0;
  std::vector<float> v;
  Image() = default;
  Image(uint32_t w, uint32_t h) : width(w), height(h), v(size_t{w} * h * 4) {}
  float* at(uint32_t x, uint32_t y) { return &v[(size_t{y} * width + x) * 4]; }
  const float* at(uint32_t x, uint32_t y) const { return &v[(size_t{y} * width + x) * 4]; }
  void Fill(const std::function<void(uint32_t, uint32_t, float*)>& texel) {
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) texel(x, y, at(x, y));
  }
};

std::vector<uint8_t> Halves(const Image& i) {
  std::vector<uint8_t> out(i.v.size() * 2);
  for (size_t k = 0; k < i.v.size(); ++k) {
    const uint16_t h = FloatToHalf(i.v[k]);
    memcpy(out.data() + k * 2, &h, 2);
  }
  return out;
}

Image FromHalves(const std::vector<uint8_t>& bytes, uint32_t width, uint32_t height) {
  Image i(width, height);
  for (size_t k = 0; k < i.v.size(); ++k) {
    uint16_t h;
    memcpy(&h, bytes.data() + k * 2, 2);
    i.v[k] = HalfToFloat(h);
  }
  return i;
}

// A picture as a PPM, to be looked at.
void Write(const std::filesystem::path& file, const Image& i) {
  std::ofstream out(file, std::ios::binary);
  out << "P6\n" << i.width << " " << i.height << "\n255\n";
  std::vector<char> row(size_t{i.width} * 3);
  for (uint32_t y = 0; y < i.height; ++y) {
    for (uint32_t x = 0; x < i.width; ++x)
      for (size_t c = 0; c < 3; ++c) {
        const float v = std::max(i.at(x, y)[c], 0.0f);
        row[size_t{x} * 3 + c] = static_cast<char>(static_cast<int>(255 * std::pow(v / (v + 1), 1 / 2.2f)));
      }
    out.write(row.data(), static_cast<std::streamsize>(row.size()));
  }
}

struct Moving {  // what the game's blur reads
  Image color, flat, tile;
  float context[4] = {960, 960, 0, 0};
};

class Bench {
 public:
  explicit Bench(ff7rt::test::Gpu* gpu) : gpu_(*gpu) {
    const D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 3,
                                           D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    gpu_.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap_));
    globals_ = gpu_.Buffer(D3D12_HEAP_TYPE_UPLOAD, 512, D3D12_RESOURCE_FLAG_NONE);
  }
  ~Bench() {
    heap_->Release();
    globals_->Release();
  }

  // One picture of the game's: `m` blurred (null: a cut's, which is not), its blur drawn into `target`, then `input`
  // given to the upscaler, whose output is `picture`. True where Sharp gave a colour: *sharp it, *picture blurred.
  bool Play(const Moving* m, ID3D12Resource* target, ID3D12Resource* input, Image* sharp, Image* picture,
            DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT) {
    ++present;
    ID3D12Resource* t[3] = {};
    if (m != nullptr) {
      const Image* images[3] = {&m->color, &m->flat, &m->tile};
      for (int i = 0; i < 3; ++i)
        t[i] = ff7rt::test::UploadTextureArray(gpu_, DXGI_FORMAT_R16G16B16A16_FLOAT, images[i]->width,
                                               images[i]->height, 1, 1, {Halves(*images[i])});
      uint8_t* mapped = nullptr;
      globals_->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
      memcpy(mapped + blur::kContextAt, m->context, sizeof(m->context));
      globals_->Unmap(0, nullptr);
    }
    ID3D12Resource* shown = nullptr;
    if (picture != nullptr) {
      const bool packed = format == DXGI_FORMAT_R11G11B10_FLOAT;
      shown = ff7rt::test::UploadTextureArray(
          gpu_, format, picture->width, picture->height, 1, 1, {packed ? packed_bytes : Halves(*picture)},
          D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    ID3D12Resource* given = nullptr;
    bool drawn = false;
    kept = false;
    gpu_.Run([&](ID3D12GraphicsCommandList* list) {
      const auto stamp = [&](UINT i) {
        if (times != nullptr) list->EndQuery(times, D3D12_QUERY_TYPE_TIMESTAMP, i);
      };
      stamp(0);
      if (m != nullptr) {
        const UINT step = gpu_.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap_->GetCPUDescriptorHandleForHeapStart();
        for (ID3D12Resource* r : t) {
          gpu_.device->CreateShaderResourceView(r, nullptr, cpu);
          cpu.ptr += step;
        }
        for (int draw = 0; draw < 2; ++draw) {  // (its two draws: the second reads what the first drew)
          blur::DrawnInto(draw == 0 ? t[0] : target);
          if (!blur::Wanted(present)) continue;
          second_kept = draw == 1;
          list->SetDescriptorHeaps(1, &heap_);
          const D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap_->GetGPUDescriptorHandleForHeapStart();
          blur::Inputs in;
          in.color = gpu;
          in.velocity_flat.ptr = gpu.ptr + step;
          in.velocity_tile.ptr = gpu.ptr + 2 * step;
          in.globals = globals_->GetGPUVirtualAddress();
          kept = blur::Keep(list, in, present, &why);
        }
      }
      stamp(1);
      given = blur::Sharp(list, input, present, &why);
      stamp(2);
      if (given != nullptr && shown != nullptr) drawn = blur::Blur(list, shown, picture->width, picture->height, &why);
      stamp(3);
      if (times != nullptr) list->ResolveQueryData(times, D3D12_QUERY_TYPE_TIMESTAMP, 0, 4, times_back, 0);
    });
    if (given != nullptr && sharp != nullptr) {
      const D3D12_RESOURCE_DESC d = given->GetDesc();
      *sharp = FromHalves(ff7rt::test::ReadTexture(gpu_, given, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 8),
                          static_cast<uint32_t>(d.Width), d.Height);
    }
    if (drawn) {
      const bool packed = format == DXGI_FORMAT_R11G11B10_FLOAT;
      const auto bytes = ff7rt::test::ReadTexture(gpu_, shown, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, packed ? 4 : 8);
      if (packed) packed_bytes = bytes;
      else *picture = FromHalves(bytes, picture->width, picture->height);
    }
    for (ID3D12Resource* r : t) ff7rt::compute::Release(r);
    ff7rt::compute::Release(shown);
    return given != nullptr && (shown == nullptr || drawn);
  }

  uint64_t present = 100;
  bool kept = false, second_kept = false;
  std::string why;
  std::vector<uint8_t> packed_bytes;  // the picture, where it is R11G11B10_FLOAT
  ID3D12QueryHeap* times = nullptr;   // four, where they are taken, and where they go
  ID3D12Resource* times_back = nullptr;

 private:
  ff7rt::test::Gpu& gpu_;
  ID3D12DescriptorHeap* heap_ = nullptr;
  ID3D12Resource* globals_ = nullptr;
};

// `speed` (render pixels a frame, x and y) and depth of each render pixel, as the game's own passes put them.
Moving Make(uint32_t width, uint32_t height, const std::function<void(uint32_t, uint32_t, float*)>& move) {
  Moving m;
  m.context[0] = m.context[1] = static_cast<float>(width) / 2;
  m.color = Image(width, height);
  m.color.Fill([](uint32_t x, uint32_t y, float* c) {
    for (int k = 0; k < 3; ++k) c[k] = static_cast<float>((x * 7 + y * 13 + static_cast<uint32_t>(k) * 5) % 64) / 16;
    c[3] = 1;
  });
  m.flat = Image(width, height);
  std::vector<float> moves(size_t{width} * height * 2);
  m.flat.Fill([&](uint32_t x, uint32_t y, float* f) {
    float v[3];
    move(x, y, v);
    f[0] = std::hypot(v[0], v[1]) / m.context[0];
    f[1] = 0;
    f[2] = v[2];
    f[3] = 0;
    for (int k = 0; k < 2; ++k) moves[(size_t{y} * width + x) * 2 + static_cast<size_t>(k)] = v[k] / m.context[0];
  });
  const uint32_t across = (width + 15) / 16, down = (height + 15) / 16;
  Image own(across, down);
  own.Fill([&](uint32_t tx, uint32_t ty, float* t) {
    float least = 1e9f, most = -1;
    for (uint32_t y = ty * 16; y < std::min(height, ty * 16 + 16); ++y)
      for (uint32_t x = tx * 16; x < std::min(width, tx * 16 + 16); ++x) {
        const float* v = &moves[(size_t{y} * width + x) * 2];
        const float length = std::hypot(v[0], v[1]);
        if (length < least) {
          least = length;
          t[0] = v[0];
          t[1] = v[1];
        }
        if (length > most) {
          most = length;
          t[2] = v[0];
          t[3] = v[1];
        }
      }
  });
  m.tile = Image(across, down);  // (the game's own spreads a tile only along its motion: here to all around)
  m.tile.Fill([&](uint32_t tx, uint32_t ty, float* t) {
    memcpy(t, own.at(tx, ty), 16);
    for (int dy = -2; dy <= 2; ++dy)
      for (int dx = -2; dx <= 2; ++dx) {
        const int x = static_cast<int>(tx) + dx, y = static_cast<int>(ty) + dy;
        if (x < 0 || y < 0 || x >= static_cast<int>(across) || y >= static_cast<int>(down)) continue;
        const float* o = own.at(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        if (std::hypot(o[0], o[1]) < std::hypot(t[0], t[1])) memcpy(t, o, 8);
        if (std::hypot(o[2], o[3]) > std::hypot(t[2], t[3])) memcpy(t + 2, o + 2, 8);
      }
  });
  return m;
}

// An upscaler's input: only its size counts here.
ID3D12Resource* InputOf(ff7rt::test::Gpu& gpu, uint32_t w, uint32_t h) {
  return ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R11G11B10_FLOAT, w, h, 1, 1,
                                         {std::vector<uint8_t>(size_t{w} * h * 4)});
}

double Light(const Image& i) {
  double sum = 0;
  for (size_t k = 0; k < i.v.size(); k += 4) sum += static_cast<double>(i.v[k + 1]);
  return sum;
}

// The game's own blur of `m`: its two pixel shaders over a rectangle, the first's output read by the second.
bool TheGames(ff7rt::test::Gpu& gpu, const std::filesystem::path& folder, const Moving& m, Image* out) {
  const uint32_t w = m.color.width, h = m.color.height;
  std::string error;
  static const D3D12_DESCRIPTOR_RANGE1 read = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,           3, 0, 0,
                                               D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, 0};
  ID3D12RootSignature* const root = ff7rt::compute::MakeRootSignature(
      gpu.device, {ff7rt::compute::RootTable(&read), ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0)},
      "the game's blur", &error);
  const std::vector<uint8_t> shaders[2] = {ff7rt::test::ReadFile(folder / "short_ps.bin"),
                                           ff7rt::test::ReadFile(folder / "long_ps.bin")};
  if (root == nullptr || shaders[0].empty() || shaders[1].empty()) return false;
  ID3D12PipelineState* pipelines[2] = {};
  for (int i = 0; i < 2; ++i) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {};
    d.pRootSignature = root;
    d.VS = {kBlurRectangle, sizeof(kBlurRectangle)};
    d.PS = {shaders[i].data(), shaders[i].size()};
    d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    d.SampleMask = ~0u;
    d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.NumRenderTargets = 1;
    d.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc.Count = 1;
    if (FAILED(gpu.device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pipelines[i])))) return false;
  }
  // Its $Globals (docs/recon.md): the extents and corners of the three textures, how the colour's places are the
  // velocity's, and MotionBlurContext.
  float globals[96] = {};
  const auto extent = [&globals](size_t at, const Image& i) {
    const float e[4] = {static_cast<float>(i.width), static_cast<float>(i.height), 1 / static_cast<float>(i.width),
                        1 / static_cast<float>(i.height)};
    const uint32_t corners[4] = {0, 0, i.width, i.height};
    memcpy(&globals[at], e, 16);
    memcpy(&globals[at + 8], corners, 16);
  };
  extent(0, m.color);
  extent(28, m.flat);
  extent(56, m.tile);
  globals[84] = globals[85] = 1;
  memcpy(&globals[blur::kContextAt / 4], m.context, 16);
  ID3D12Resource* const constants = gpu.Buffer(D3D12_HEAP_TYPE_UPLOAD, 512, D3D12_RESOURCE_FLAG_NONE);
  uint8_t* mapped = nullptr;
  constants->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
  memcpy(mapped, globals, sizeof(globals));
  constants->Unmap(0, nullptr);
  const auto texture = [&](const Image& i, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) {
    return ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R16G16B16A16_FLOAT, i.width, i.height, 1, 1, {Halves(i)},
                                           flags, state);
  };
  constexpr D3D12_RESOURCE_STATES kSeen = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  ID3D12Resource* const color = texture(m.color, D3D12_RESOURCE_FLAG_NONE, kSeen);
  ID3D12Resource* const flat = texture(m.flat, D3D12_RESOURCE_FLAG_NONE, kSeen);
  ID3D12Resource* const tile = texture(m.tile, D3D12_RESOURCE_FLAG_NONE, kSeen);
  ID3D12Resource* targets[2];
  for (ID3D12Resource*& t : targets)
    t = texture(m.color, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
  ID3D12DescriptorHeap *views = nullptr, *rtvs = nullptr;
  const D3D12_DESCRIPTOR_HEAP_DESC vd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 6,
                                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  const D3D12_DESCRIPTOR_HEAP_DESC rd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
  gpu.device->CreateDescriptorHeap(&vd, IID_PPV_ARGS(&views));
  gpu.device->CreateDescriptorHeap(&rd, IID_PPV_ARGS(&rtvs));
  const UINT step = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const UINT rtv_step = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  D3D12_CPU_DESCRIPTOR_HANDLE at = views->GetCPUDescriptorHandleForHeapStart();
  for (ID3D12Resource* r : {color, flat, tile, targets[0], flat, tile}) {
    gpu.device->CreateShaderResourceView(r, nullptr, at);
    at.ptr += step;
  }
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    list->SetDescriptorHeaps(1, &views);
    list->SetGraphicsRootSignature(root);
    list->SetGraphicsRootConstantBufferView(1, constants->GetGPUVirtualAddress());
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VIEWPORT viewport = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    const D3D12_RECT rect = {0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &rect);
    for (UINT i = 0; i < 2; ++i) {
      D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
      rtv.ptr += SIZE_T{i} * rtv_step;
      gpu.device->CreateRenderTargetView(targets[i], nullptr, rtv);
      D3D12_GPU_DESCRIPTOR_HANDLE table = views->GetGPUDescriptorHandleForHeapStart();
      table.ptr += UINT64{i} * 3 * step;
      list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
      list->SetPipelineState(pipelines[i]);
      list->SetGraphicsRootDescriptorTable(0, table);
      list->DrawInstanced(3, 1, 0, 0);
      if (i == 0) ff7rt::compute::Transition(list, targets[0], D3D12_RESOURCE_STATE_RENDER_TARGET, kSeen);
    }
  });
  *out = FromHalves(ff7rt::test::ReadTexture(gpu, targets[1], D3D12_RESOURCE_STATE_RENDER_TARGET, 8), w, h);
  for (IUnknown* p : std::initializer_list<IUnknown*>{color, flat, tile, targets[0], targets[1], views, rtvs, constants,
                                                      root, pipelines[0], pipelines[1]})
    ff7rt::compute::Release(p);
  return true;
}

// What a picture shows at (x, y), its pixels, `t` of a frame away from its middle; and the surface seen there.
struct Seen {
  float light;
  float move[2];  // pixels of the picture a frame
  float depth;
};
using Scene = std::function<Seen(float x, float y, float t)>;

// How far `ours` is from the mean of 128 moments: as a share of the light, all of it and what changes from one pixel to
// the next (grain, combs, the edges of tiles), over the middle of the picture.
struct Off {
  double all = 0, fine = 0, before = 0;
};
Off FromTruth(const Scene& scene, const Image& ours, Image* truth) {
  const uint32_t x0 = 80, y0 = 80, w = ours.width - 160, h = ours.height - 160;
  std::vector<float> off(size_t{w} * h);
  *truth = ours;
  Off o;
  double light = 0;
  for (uint32_t y = 0; y < h; ++y)
    for (uint32_t x = 0; x < w; ++x) {
      const float px = static_cast<float>(x0 + x) + 0.5f, py = static_cast<float>(y0 + y) + 0.5f;
      float mean = 0;
      for (int s = 0; s < 128; ++s) mean += scene(px, py, (static_cast<float>(s) + 0.5f) / 128 - 0.5f).light;
      mean /= 128;
      float* const t = &truth->v[(size_t{y0 + y} * ours.width + x0 + x) * 4];
      t[0] = t[1] = t[2] = mean;
      off[size_t{y} * w + x] = ours.at(x0 + x, y0 + y)[1] - mean;
      o.all += static_cast<double>(std::abs(off[size_t{y} * w + x]));
      o.before += static_cast<double>(std::abs(scene(px, py, 0).light - mean));
      light += static_cast<double>(mean);
    }
  for (uint32_t y = 1; y + 1 < h; ++y)
    for (uint32_t x = 1; x + 1 < w; ++x) {
      const float* const at = &off[size_t{y} * w + x];
      const float around = (at[-1] + at[1] + at[-static_cast<ptrdiff_t>(w)] + at[w]) / 4;
      o.fine += static_cast<double>(std::abs(*at - around));
    }
  o.all /= light;
  o.fine /= light;
  o.before /= light;
  return o;
}

void AgainstTruth(ff7rt::test::Gpu& gpu, Bench& bench, const std::filesystem::path& out, ff7rt::test::Checks& check) {
  constexpr uint32_t w = 640, h = 360;
  const auto lines = [](float x, float every, float wide) { return x - every * std::floor(x / every) < wide; };
  struct Kind {
    const char* name;
    Scene scene;
    double all, fine;  // at most
  };
  const Kind kinds[] = {
      {"strands before a still ground",
       [=](float x, float y, float t) {
         const float sx = x - t * 60 + 0.2f * y;
         if (lines(sx, 34, 3)) return Seen{4, {60, 0}, 100};
         return Seen{1, {0, 0}, 300};
       },
       0.012, 0.011},
      {"hair at two speeds",
       [=](float x, float y, float t) {
         const float front = x - t * 60 + 0.15f * y, back = x - t * 24 - 0.1f * y;
         if (lines(front, 90, 24)) return Seen{lines(front, 6, 3) ? 3.0f : 1.5f, {60, 0}, 100};
         return Seen{lines(back, 11, 4) ? 2.0f : 0.7f, {24, 0}, 106};
       },
       0.05, 0.01},
      {"a slow surface beside a fast one",
       [=](float x, float y, float t) {
         const float fast = y - t * 30;
         if (fast >= 330 && fast < 390) return Seen{2, {100, 30}, 100};
         const float slow = x - t * 26;
         return Seen{lines(slow + 0.3f * y, 23, 3) ? 4.0f : 1.0f, {26, 0}, 300};
       },
       0.03, 0.014},
      {"a disc that turns",
       [=](float x, float y, float t) {
         const float dx = x - 640, dy = y - 360, r = std::hypot(dx, dy);
         if (r > 270) return Seen{1, {0, 0}, 300};
         const float turn = 0.22f, a = std::atan2(dy, dx) - t * turn;
         return Seen{lines(a * 60, 6, 2) ? 3.0f : 1.0f, {-dy * turn, dx * turn}, 100};
       },
       0.018, 0.009},
  };
  ID3D12Resource* const input = InputOf(gpu, w, h);
  for (const Kind& k : kinds) {
    Moving m = Make(w, h, [&](uint32_t x, uint32_t y, float* v) {
      const Seen s = k.scene(static_cast<float>(x) * 2 + 1, static_cast<float>(y) * 2 + 1, 0);
      v[0] = s.move[0] / 2;
      v[1] = s.move[1] / 2;
      v[2] = s.depth;
    });
    m.context[1] = 1920;  // (no motion here is cut short)
    Image picture(w * 2, h * 2);
    picture.Fill([&](uint32_t x, uint32_t y, float* c) {
      c[0] = c[1] = c[2] = k.scene(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, 0).light;
      c[3] = 1;
    });
    bench.Play(&m, input, input, nullptr, nullptr);
    check(bench.Play(&m, input, input, nullptr, &picture), std::string(k.name) + ": not made (" + bench.why + ")");
    Image truth;
    const Off o = FromTruth(k.scene, picture, &truth);
    std::printf("%s: %.2f%% from the true mean (before it %.1f%%), from one pixel to the next %.2f%%\n", k.name,
                100 * o.all, 100 * o.before, 100 * o.fine);
    check(o.all < k.all, std::string(k.name) + ": not the mean over the frame");
    check(o.fine < k.fine, std::string(k.name) + ": grain or lines");
    if (!out.empty()) {
      std::filesystem::create_directories(out);
      Write(out / (std::string(k.name) + " ours.ppm"), picture);
      Write(out / (std::string(k.name) + " true.ppm"), truth);
    }
  }
  input->Release();
}

// Things that move each their own way, blurred by the game and by ours.
void AgainstTheGame(ff7rt::test::Gpu& gpu, Bench& bench, const std::filesystem::path& folder,
                    const std::filesystem::path& out, ff7rt::test::Checks& check) {
  constexpr uint32_t w = 1920, h = 1080;
  struct Kind {
    const char* name;
    float ground, thing;  // render pixels a frame
  };
  for (const Kind& k : {Kind{"all alike", 40, 40}, Kind{"a thing", 0, 30}, Kind{"the ground", 25, 0},
                        Kind{"both, past the longest", 12, 70}, Kind{"all alike, a little", 3, 3}}) {
    const auto inside = [](uint32_t x, uint32_t y) {  // a disc, and a slanted bar before it
      const float dx = static_cast<float>(x) - 960, dy = static_cast<float>(y) - 540;
      return std::abs(dx - dy) < 12 ? 2 : dx * dx + dy * dy < 250.0f * 250 ? 1 : 0;
    };
    Moving m = Make(w, h, [&](uint32_t x, uint32_t y, float* v) {
      const int what = inside(x, y);
      const float speed = what == 0 ? k.ground : what == 1 || k.ground == k.thing ? k.thing : k.thing * 0.5f;
      v[0] = speed * 0.92f;
      v[1] = speed * 0.39f;
      v[2] = what == 0 ? 900.0f : what == 1 ? 200.0f : 60.0f;
    });
    m.color.Fill([&](uint32_t x, uint32_t y, float* c) {
      const int what = inside(x, y);
      const float base = what == 0 ? 0.4f : what == 1 ? 1.5f : 3.0f;
      const float squares = (x / 24 + y / 24) % 2 == 0 ? 1.0f : 0.5f;
      for (int i = 0; i < 3; ++i) c[i] = base * squares * (1 + 0.1f * static_cast<float>(i));
      c[3] = 1;
    });
    Image theirs;
    if (!TheGames(gpu, folder, m, &theirs)) {
      check(false, "the game's shaders are not there or do not run");
      return;
    }
    ID3D12Resource* const input = InputOf(gpu, w, h);
    bench.Play(&m, input, input, nullptr, nullptr);  // (another size than the last: kept from the next on)
    Image ours = m.color;
    check(bench.Play(&m, input, input, nullptr, &ours), std::string(k.name) + ": not made (" + bench.why + ")");
    input->Release();
    if (k.ground == k.thing) {
      // The mean along the motion is then what both are after. (Of a motion of 3 pixels the game's samples, each one
      // whole pixel, are far from it.)
      double off[2] = {}, count = 0;
      for (uint32_t y = 101; y < h - 100; y += 7)
        for (uint32_t x = 101; x < w - 100; x += 3) {
          double mean = 0;
          for (int i = 0; i < 64; ++i) {
            const float t = (static_cast<float>(i) + 0.5f) / 64 - 0.5f;
            const float px = static_cast<float>(x) + t * k.ground * 0.92f,
                        py = static_cast<float>(y) + t * k.ground * 0.39f;
            const float fx = std::floor(px), fy = std::floor(py), ax = px - fx, ay = py - fy;
            const uint32_t ix = static_cast<uint32_t>(fx), iy = static_cast<uint32_t>(fy);
            mean +=
                static_cast<double>((m.color.at(ix, iy)[1] * (1 - ax) + m.color.at(ix + 1, iy)[1] * ax) * (1 - ay) +
                                    (m.color.at(ix, iy + 1)[1] * (1 - ax) + m.color.at(ix + 1, iy + 1)[1] * ax) * ay);
          }
          mean /= 64;
          off[0] += std::abs(static_cast<double>(ours.at(x, y)[1]) - mean) / mean;
          off[1] += std::abs(static_cast<double>(theirs.at(x, y)[1]) - mean) / mean;
          ++count;
        }
      std::printf("%s: from the mean along the motion ours %.2f%%, the game's %.2f%%\n", k.name, 100 * off[0] / count,
                  100 * off[1] / count);
      check(off[0] / count < 0.004 && off[0] < 0.25 * off[1], std::string(k.name) + ": ours is not that mean");
      if (k.ground < 10) continue;
    }
    // Means of 4x4 pixels, which take most of the grain of the game's samples out, over what its blur changed.
    double apart = 0, changed = 0, light[2] = {};
    for (uint32_t y = 0; y < h; y += 4)
      for (uint32_t x = 0; x < w; x += 4) {
        double a = 0, b = 0, c = 0;
        for (uint32_t dy = 0; dy < 4; ++dy)
          for (uint32_t dx = 0; dx < 4; ++dx) {
            a += static_cast<double>(ours.at(x + dx, y + dy)[1]);
            b += static_cast<double>(theirs.at(x + dx, y + dy)[1]);
            c += static_cast<double>(m.color.at(x + dx, y + dy)[1]);
          }
        apart += std::abs(a - b);
        changed += std::abs(b - c);
        light[0] += a;
        light[1] += b;
      }
    std::printf("against the game's, %s: apart %.1f%% of what its blur changed; light x%.4f of its\n", k.name,
                100 * apart / changed, light[0] / light[1]);
    if (k.ground == 0 || k.thing == 0 || k.ground == k.thing)
      check(apart < 0.15 * changed, std::string(k.name) + ": ours is not the blur that the game makes");
    check(std::abs(light[0] / light[1] - 1) < 0.005, std::string(k.name) + ": ours has another light than the game's");
    if (!out.empty()) {
      std::filesystem::create_directories(out);
      Write(out / (std::string(k.name) + " game.ppm"), theirs);
      Write(out / (std::string(k.name) + " ours.ppm"), ours);
    }
  }
}

// The steps' times, each the median of 15 pictures.
void Time(ff7rt::test::Gpu& gpu) {
  constexpr uint32_t w = 1920, h = 1080;
  Bench bench(&gpu);
  const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0};
  gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&bench.times));
  bench.times_back = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 32, D3D12_RESOURCE_FLAG_NONE);
  UINT64 frequency = 1;
  gpu.queue()->GetTimestampFrequency(&frequency);
  ID3D12Resource* const input = InputOf(gpu, w, h);
  for (const auto& [name, ground, thing] : {std::tuple<const char*, float, float>{"nothing moves", 0.f, 0.f},
                                            {"all alike", 40.f, 40.f},
                                            {"a disc before the ground", 12.f, 60.f}}) {
    const Moving m = Make(w, h, [&, g = ground, t = thing](uint32_t x, uint32_t y, float* v) {
      const float dx = static_cast<float>(x) - 960, dy = static_cast<float>(y) - 540;
      const bool in = dx * dx + dy * dy < 400.0f * 400;
      v[0] = in ? t : g;
      v[1] = v[0] * 0.4f;
      v[2] = in ? 200.0f : 900.0f;
    });
    std::vector<double> ms[3];
    for (int i = 0; i < 16; ++i) {
      Image picture(w * 2, h * 2);
      bench.Play(&m, input, input, nullptr, &picture);
      if (i == 0) continue;  // (nothing was asked for yet)
      const uint64_t* at = nullptr;
      bench.times_back->Map(0, nullptr, reinterpret_cast<void**>(const_cast<uint64_t**>(&at)));
      for (int k = 0; k < 3; ++k)
        ms[k].push_back(1000.0 * static_cast<double>(at[k + 1] - at[k]) / static_cast<double>(frequency));
      bench.times_back->Unmap(0, nullptr);
    }
    for (auto& v : ms) std::nth_element(v.begin(), v.begin() + 7, v.end());
    std::printf("%s: kept %.3f ms, unpacked %.3f ms, blurred %.3f ms\n", name, ms[0][7], ms[1][7], ms[2][7]);
  }
  auto* picture = ff7rt::test::UploadTextureArray(
      gpu, DXGI_FORMAT_R11G11B10_FLOAT, 2 * w, 2 * h, 1, 1, {std::vector<uint8_t>(16 * w * h, 0x38)},
      D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  auto* target =
      ff7rt::test::UploadTextureArray(gpu, DXGI_FORMAT_R11G11B10_FLOAT, w, h, 1, 1, {std::vector<uint8_t>(4 * w * h)},
                                      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET);
  for (const auto& [ratio, source] : {std::pair{"2:1", ff7rt::glare::SourceSize{w / 2, h / 2}},
                                      std::pair{"3:2", ff7rt::glare::SourceSize{w / 3 * 2, h / 3 * 2}}}) {
    std::vector<double> glare_ms;
    for (unsigned i = 1; i <= 18; ++i) {
      bool used = false;
      std::string error;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->EndQuery(bench.times, D3D12_QUERY_TYPE_TIMESTAMP, 0);
        ff7rt::glare::Prepare(list, picture, 2 * w, 2 * h, i, &error);
        used = ff7rt::glare::Expand(list, target, source, 0.072f, i);
        list->EndQuery(bench.times, D3D12_QUERY_TYPE_TIMESTAMP, 1);
        list->ResolveQueryData(bench.times, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, bench.times_back, 0);
      });
      if (i <= 3 || !used) continue;
      uint64_t* ticks = nullptr;
      bench.times_back->Map(0, nullptr, reinterpret_cast<void**>(&ticks));
      glare_ms.push_back(1000.0 * static_cast<double>(ticks[1] - ticks[0]) / static_cast<double>(frequency));
      bench.times_back->Unmap(0, nullptr);
    }
    std::sort(glare_ms.begin(), glare_ms.end());
    if (!glare_ms.empty())
      std::printf("glare %s at 3840x2160 including the copy: %.3f ms (%zu runs)\n", ratio,
                  glare_ms[glare_ms.size() / 2], glare_ms.size());
    ff7rt::glare::Shutdown();
  }
  picture->Release();
  target->Release();
  input->Release();
  bench.times->Release();
  bench.times_back->Release();
}

// A bright subpixel source, a constant field and a corner in a partial thread group. The game's half-size
// target gets four copies of each area average. No previous picture may survive a skipped or changed draw.
void CheckGlare(ff7rt::test::Gpu& gpu, ff7rt::test::Checks& check) {
  namespace glare = ff7rt::glare;
  constexpr uint32_t w = 44, h = 36;
  constexpr glare::SourceSize source{w / 4, h / 4};
  constexpr auto format = DXGI_FORMAT_R11G11B10_FLOAT;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  constexpr auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET;
  std::vector<uint8_t> pixels(w * h * 4);
  const auto rgb = [](unsigned r, unsigned g, unsigned b) {
    return ((r + 15) << 6) | ((g + 15) << 17) | ((b + 15) << 27);
  };
  for (unsigned i = 0; i < w * h; ++i) {
    const uint32_t packed = rgb(0, 1, 2) + ((i == 0 || i == w * h - 1) ? (4u << 6) : 0);
    memcpy(pixels.data() + i * 4, &packed, 4);
  }
  auto* picture = ff7rt::test::UploadTextureArray(gpu, format, w, h, 1, 1, {pixels},
                                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, write);
  auto* target = ff7rt::test::UploadTextureArray(gpu, format, w / 2, h / 2, 1, 1, {std::vector<uint8_t>(w * h)},
                                                 D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, rt);
  std::string error;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    check(!glare::Expand(list, target, source, 0.5f, 1), "glare before reconstruction");
    glare::Prepare(list, picture, w, h, 2, &error);
    check(!glare::Expand(list, target, source, 0.5f, 3), "glare reused from an older picture");
    glare::Prepare(list, picture, w, h, 4, &error);
    check(!glare::Expand(list, target, source, 0.25f, 4), "glare at the wrong strength");
    glare::Prepare(list, picture, w - 4, h, 5, &error);
    check(!glare::Expand(list, target, source, 0.25f, 5), "glare for a subrect");
    glare::Prepare(list, picture, w, h, 6, &error);
  });
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    check(glare::Expand(list, target, source, 0.25f, 6), "no glare for the matching picture " + error);
    check(!glare::Expand(list, target, source, 0.25f, 6), "same glare applied twice");
  });
  check(ff7rt::test::ReadTexture(gpu, picture, write, 4) == pixels, "glare changed the reconstructed picture");
  const auto out = ff7rt::test::ReadTexture(gpu, target, rt, 4);
  check(out.size() == w * h, "glare readback size");
  if (out.size() == w * h) {
    for (unsigned y = 0; y < h / 2; ++y) {
      for (unsigned x = 0; x < w / 2; ++x) {
        uint32_t pixel;
        memcpy(&pixel, out.data() + (y * w / 2 + x) * 4, 4);
        const bool corner = (x < 2 && y < 2) || (x >= w / 2 - 2 && y >= h / 2 - 2);
        // Red is (15 * 1 + 16) / 16 in the corner, 1 elsewhere. Green and blue are 2 and 4 throughout.
        const uint32_t expected = (13u << 6) + (corner ? 60u : 0u) + (14u << 17) + (15u << 27);
        check(pixel == expected, "glare footprint, colour or intensity");
      }
    }
  }
  glare::Shutdown();
  picture->Release();
  target->Release();
}

// The same half-display target can stay bound when the source grid changes. Exercise both directions.
void CheckGlareQuality(ff7rt::test::Gpu& gpu, ff7rt::test::Checks& check) {
  namespace glare = ff7rt::glare;
  constexpr uint32_t w = 60, h = 36;
  constexpr glare::SourceSize perf{w / 4, h / 4}, quality{w / 3, h / 3};
  constexpr auto format = DXGI_FORMAT_R11G11B10_FLOAT;
  constexpr auto write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  constexpr auto rt = D3D12_RESOURCE_STATE_RENDER_TARGET;
  constexpr uint32_t white = (15u << 6) | (15u << 17) | (15u << 27);
  std::vector<uint8_t> pixels(w * h * 4);
  for (unsigned i = 0; i < w * h; ++i) {
    // One red value of ten among eight ones gives exactly two. Place it at opposite ends of the last and
    // first footprints to catch an omitted edge, and off-centre in the interior to test the block stride.
    const bool hot = i == 0 || i == w * h - 1 || i == 10 * w + 16;
    const uint32_t packed = white + (hot ? (3u << 6) + 16u : 0);
    memcpy(pixels.data() + i * 4, &packed, 4);
  }
  auto* picture = ff7rt::test::UploadTextureArray(gpu, format, w, h, 1, 1, {pixels},
                                                  D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, write);
  auto* target = ff7rt::test::UploadTextureArray(gpu, format, w / 2, h / 2, 1, 1, {std::vector<uint8_t>(w * h)},
                                                 D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, rt);
  std::string error;
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    check(!glare::Expand(list, target, perf, 1, 1), "used glare before seeing its grid");
    glare::Prepare(list, picture, w, h, 2, &error);
    check(!glare::Expand(list, target, quality, 1, 2), "2:1 glare leaked into 3:2");
    glare::Prepare(list, picture, w, h, 3, &error);
    check(!glare::Expand(list, target, {quality.width, perf.height}, 1, 3), "mixed glare axes");
    check(!glare::Expand(list, target, {quality.width + 0.1f, quality.height}, 1, 3), "fractional source");
    check(glare::Expand(list, target, quality, 1, 3), "no 3:2 glare " + error);
  });
  check(ff7rt::test::ReadTexture(gpu, picture, write, 4) == pixels, "3:2 glare changed the input");
  const auto out = ff7rt::test::ReadTexture(gpu, target, rt, 4);
  check(out.size() == w * h, "3:2 glare readback size");
  if (out.size() == w * h) {
    for (unsigned y = 0; y < h / 2; ++y) {
      for (unsigned x = 0; x < w / 2; ++x) {
        uint32_t pixel;
        memcpy(&pixel, out.data() + (y * w / 2 + x) * 4, 4);
        // Fractional coverage of the three bright source texels, in half-destination pixels.
        const auto overlap = [](unsigned at, unsigned src) { return (at * 2 / 3 == src) + ((at * 2 + 1) / 3 == src); };
        const auto weight = overlap(x, 0) * overlap(y, 0) + overlap(x, 5) * overlap(y, 3) +
                            overlap(x, w / 3 - 1) * overlap(y, h / 3 - 1);
        check(pixel == white + weight * 16u, "3:2 glare footprint or intensity");
      }
    }
  }
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    glare::Prepare(list, picture, w, h, 4, &error);
    check(!glare::Expand(list, target, perf, 1, 4), "3:2 glare leaked into 2:1");
    glare::Prepare(list, picture, w, h, 5, &error);
    check(glare::Expand(list, target, perf, 1, 5), "2:1 glare did not resume");
  });
  glare::Shutdown();
  picture->Release();
  target->Release();
}

}  // namespace

int main(int argc, char** argv) {
  bool gbv = false, time = false;
  std::filesystem::path out, game;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--gbv") == 0) gbv = true;
    else if (std::strcmp(argv[i], "--time") == 0) time = true;
    else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) out = argv[++i];
    else if (std::strcmp(argv[i], "--game") == 0 && i + 1 < argc) game = argv[++i];
  }
  ff7rt::test::Checks check;
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv, !time)) {
    std::fprintf(stderr, "no Direct3D 12 device\n");
    return 2;
  }
  std::string error;
  if (!blur::Initialize(gpu.device, &error)) {
    std::fprintf(stderr, "the motion blur: %s\n", error.c_str());
    return 2;
  }
  if (time) {
    Time(gpu);
    blur::Shutdown();
    return 0;
  }
  CheckGlare(gpu, check);
  CheckGlareQuality(gpu, check);
  {
    Bench bench(&gpu);
    constexpr uint32_t kW = 640, kH = 360;
    ID3D12Resource* const input = InputOf(gpu, kW, kH);
    ID3D12Resource* const other = InputOf(gpu, kW, kH);

    // Asked for, given for its own input alone, and only while asked.
    const Moving still = Make(kW, kH, [](uint32_t, uint32_t, float* v) {
      v[0] = v[1] = 0;
      v[2] = 500;
    });
    check(!blur::Asked(bench.present) && !blur::Wanted(bench.present), "wanted before anything asked for it");
    check(!bench.Play(&still, input, input, nullptr, nullptr) && !bench.kept, "given at the first picture");
    Image sharp;
    check(bench.Play(&still, input, input, &sharp, nullptr) && bench.kept && !bench.second_kept,
          "not kept at the first of the two draws, or not given (" + bench.why + ")");
    uint32_t off = 0;
    for (size_t k = 0; k < sharp.v.size(); ++k) off += k % 4 != 3 && sharp.v[k] != still.color.v[k];
    std::printf("the colour given: %u numbers of %zu other than the blur's own\n", off, sharp.v.size() / 4 * 3);
    check(!sharp.v.empty() && off == 0, "the colour given is not the one that the game's blur read");
    check(!bench.Play(&still, input, other, nullptr, nullptr), "given for an input that the blur did not draw");
    check(!bench.Play(nullptr, nullptr, input, nullptr, nullptr), "given for a picture without a motion blur");
    check(blur::Wanted(bench.present + 1) && !blur::Wanted(bench.present + 50), "wanted though nothing asks any more");

    // Nothing moves.
    for (const auto& [w, h] : {std::pair<uint32_t, uint32_t>{1280, 720}, {1111, 625}}) {
      Image picture(w, h);
      picture.Fill([](uint32_t x, uint32_t y, float* c) {
        c[0] = static_cast<float>((x * 31 + y * 17) % 256) / 32;
        c[1] = static_cast<float>((x * 5 + y * 3) % 128) / 16;
        c[2] = static_cast<float>((x + y) % 32) / 8;
        c[3] = 1;
      });
      const Image was = picture;
      check(bench.Play(&still, input, input, nullptr, &picture), "nothing moves: not made (" + bench.why + ")");
      check(picture.v == was.v, "nothing moves: the picture changed");
    }

    // All of it moves alike: 24 render pixels to the right, 10 down.
    const float vx = 24, vy = 10;
    const Moving pan = Make(kW, kH, [&](uint32_t, uint32_t, float* v) {
      v[0] = vx;
      v[1] = vy;
      v[2] = 500;
    });
    const auto scene = [](float x, float y) {  // smooth, with edges every 40 pixels
      return 1.0f + 0.5f * std::sin(x * 0.05f) + (std::fmod(x + 1000, 80.0f) < 40 ? 1.0f : 0.0f) +
             0.3f * std::sin(y * 0.1f);
    };
    Image moved(kW * 2, kH * 2);
    moved.Fill([&](uint32_t x, uint32_t y, float* c) {
      c[0] = c[1] = c[2] = scene(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f);
      c[3] = 1;
    });
    check(bench.Play(&pan, input, input, nullptr, &moved), "a pan: not made (" + bench.why + ")");
    double wrong = 0, change = 0, worst = 0;
    size_t count = 0;
    for (uint32_t y = 60; y < moved.height - 60; y += 3)
      for (uint32_t x = 60; x < moved.width - 60; ++x) {
        double mean = 0;
        for (int s = 0; s < 200; ++s) {
          const float at = (static_cast<float>(s) + 0.5f) / 200 - 0.5f;
          mean += static_cast<double>(
              scene(static_cast<float>(x) + 0.5f + at * 2 * vx, static_cast<float>(y) + 0.5f + at * 2 * vy));
        }
        mean /= 200;
        const double is = static_cast<double>(moved.at(x, y)[1]);
        wrong += std::abs(is - mean) / mean;
        worst = std::max(worst, std::abs(is - mean) / mean);
        change +=
            std::abs(static_cast<double>(scene(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f)) - mean) /
            mean;
        ++count;
      }
    std::printf("a pan: %.2f%% from the mean along the motion (at worst %.1f%%); before it %.1f%%\n",
                100 * wrong / static_cast<double>(count), 100 * worst, 100 * change / static_cast<double>(count));
    check(wrong / static_cast<double>(count) < 0.002 && worst < 0.03, "a pan is not the mean along its motion");

    // A bright thing, 160 render pixels wide, moves 32 to the right before a still ground; then the ground behind it.
    const auto thing = [](uint32_t x, uint32_t y) { return x >= 240 && x < 400 && y >= 100 && y < 260; };
    for (const bool ground_moves : {false, true}) {
      const std::string name = ground_moves ? "a still thing before a moving ground" : "a moving thing";
      Moving m = Make(kW, kH, [&](uint32_t x, uint32_t y, float* v) {
        v[0] = thing(x, y) != ground_moves ? 32.0f : 0.0f;
        v[1] = 0;
        v[2] = thing(x, y) ? 100.0f : 500.0f;
      });
      m.context[1] = 960;  // (the longest of a 1920 pixels wide frame's: what is seen of 32 pixels is not cut short)
      Image picture(kW * 2, kH * 2);
      picture.Fill([&](uint32_t x, uint32_t y, float* c) {
        const float ground = ground_moves ? 1.0f + 0.5f * std::sin(static_cast<float>(x) * 0.4f) : 1.0f;
        c[0] = c[1] = c[2] = thing(x / 2, y / 2) ? 4.0f : ground;
        c[3] = 1;
      });
      const Image was = picture;
      check(bench.Play(&m, input, input, nullptr, &picture), name + ": not made (" + bench.why + ")");
      const uint32_t row = 360;
      const auto mean_at = [&](uint32_t x) {  // of 40 rows: the grain of the samples averaged
        double sum = 0;
        for (uint32_t y = row - 20; y < row + 20; ++y) sum += static_cast<double>(picture.at(x, y)[1]);
        return sum / 40;
      };
      if (!ground_moves) {
        uint32_t touched = 0;
        for (uint32_t y = 0; y < picture.height; ++y)
          for (uint32_t x = 0; x < picture.width; ++x)
            if (x < 240 || x >= 1040 || y < 60 || y >= 660) touched += picture.at(x, y)[1] != was.at(x, y)[1];
        // From the ground to the thing, about its left edge at 480, over 64 pixels.
        const double a = mean_at(440), b = mean_at(464), c = mean_at(480), d = mean_at(496), e = mean_at(520);
        const double light = Light(picture) / Light(was);
        std::printf("%s: across its edge %.2f %.2f %.2f %.2f %.2f; its light x%.4f; %u pixels far from it changed\n",
                    name.c_str(), a, b, c, d, e, light, touched);
        check(touched == 0, name + ": the ground far from it changed");
        check(a < 1.05 && b > 1.2 && b < c && c > 2.0 && c < 3.0 && c < d && d < 3.8 && e > 3.8,
              name + ": its edge does not soften over its motion");
        check(std::abs(light - 1) < 0.01, name + ": light was lost or made");
      } else {
        double inside = 0;
        for (uint32_t x = 486; x < 794; ++x) inside = std::max(inside, std::abs(mean_at(x) - 4));
        double ripple = 0;
        for (uint32_t x = 900; x < 1000; ++x) ripple = std::max(ripple, std::abs(mean_at(x) - 1));
        std::printf("%s: %.3f of 4 at most changed 3 pixels inside it; the ground's ripple of 0.5 is %.3f\n",
                    name.c_str(), inside, ripple);
        check(inside < 0.12, name + ": it does not stay sharp");
        check(ripple < 0.06, name + ": the ground is not blurred");
      }
    }

    // Strands of hair, 2 render pixels wide, that move before a still ground, each with its motion in one of two of its
    // pixels alone: a frame's cut-out hair, which Ray Reconstruction shows whole.
    {
      const auto strand = [](uint32_t x) { return x % 40 < 2; };
      const auto drawn = [](uint32_t x, uint32_t y) {
        return (((x * 7919u) ^ (y * 104729u)) * 2654435761u >> 16 & 1) != 0;
      };
      Moving m = Make(kW, kH, [&](uint32_t x, uint32_t y, float* v) {
        const bool hair = strand(x) && drawn(x, y);
        v[0] = hair ? 20.0f : 0.0f;
        v[1] = 0;
        v[2] = hair ? 100.0f : 110.0f;
      });
      m.context[1] = 960;
      Image picture(kW * 2, kH * 2);
      picture.Fill([&](uint32_t x, uint32_t, float* c) {
        c[0] = c[1] = c[2] = strand(x / 2) ? 4.0f : 1.0f;
        c[3] = 1;
      });
      check(bench.Play(&m, input, input, nullptr, &picture), "strands: not made (" + bench.why + ")");
      double dots = 0, rough = 0, strand_pixels = 0;
      for (uint32_t x = 320; x < 960; ++x)
        for (uint32_t y = 200; y < 520; ++y) {
          dots += picture.at(x, y)[1] > 2.5f;
          rough += std::abs(static_cast<double>(picture.at(x, y)[1] - picture.at(x, y + 2)[1]));
          ++strand_pixels;
        }
      std::printf(
          "strands of 4 on 1, moving 40 pixels: %.1f%% of their pixels stay sharp, from one row to the next %.3f\n",
          100 * dots / (strand_pixels / 20), rough / strand_pixels);
      check(dots / (strand_pixels / 20) < 0.04 && rough / strand_pixels < 0.03, "a moving strand keeps sharp dots");
    }
    input->Release();
    other->Release();

    AgainstTruth(gpu, bench, out, check);
    if (!game.empty()) AgainstTheGame(gpu, bench, game, out, check);
  }
  blur::Shutdown();
  const UINT64 debug_errors = gpu.DebugErrors();
  check(debug_errors == 0, "the debug layer reports errors");
  std::printf("motion_blur: %d failed checks, %llu debug errors\n", check.wrong,
              static_cast<unsigned long long>(debug_errors));
  std::printf("%s\n", check.wrong == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 ? 0 : 1;
}
