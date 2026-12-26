// SPDX-License-Identifier: MIT
// Offline test of the soft-edge composite (src/soft_edges.*) with the D3D12 debug layer, on a synthetic frame:
//
//   softedges_test
//   softedges_test --time    how long the blend takes, with a head in the picture and with none (no debug layer)
//
// A dark background, a bright vertical stripe of "core" hair (base colour 0.5, lit 1.0: lighting 2), a fringe to its
// right with base colour 0.25 whose transmittance rises from 0 to 1 (so its colour is 0.5), a fringe of another draw
// at the core's depth (like eyebrow hairs, it has no core of its own) and a fringe far in front of any core (both must
// stay untouched). Prints the debug layer's messages and checks the blended values. Then frames of random patches, one
// after another in the same levels, against the same blend worked out on the CPU (Reference).

#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "soft_edges.hpp"

namespace {

constexpr uint32_t kWidth = 256, kHeight = 128;
constexpr float kBackground = 0.2f, kCore = 1.0f, kCoreAlbedo = 0.5f, kFringeAlbedo = 0.25f;
constexpr float kFringe = kFringeAlbedo * kCore / kCoreAlbedo;  // the fringe's base colour times the core's lighting
constexpr float kCoreDepth = 0.05f;  // device depth (reversed Z) of the core and of the first fringe
constexpr float kFarFringe = 0.2f;   // a fringe much nearer than any core: no colour to borrow

uint16_t ToHalf(float value) {
  uint32_t f;
  std::memcpy(&f, &value, 4);
  const uint32_t sign = (f >> 16) & 0x8000;
  int exponent = static_cast<int>((f >> 23) & 0xFF) - 127 + 15;
  uint32_t mantissa = f & 0x7FFFFF;
  if (exponent <= 0) return static_cast<uint16_t>(sign);
  if (exponent >= 31) return static_cast<uint16_t>(sign | 0x7C00);
  return static_cast<uint16_t>(sign | (exponent << 10) | (mantissa >> 13));
}

float FromHalf(uint16_t h) {
  const uint32_t sign = (h & 0x8000u) << 16;
  const uint32_t exponent = (h >> 10) & 0x1F;
  const uint32_t mantissa = h & 0x3FF;
  uint32_t f = sign;
  if (exponent != 0) f |= ((exponent - 15 + 127) << 23) | (mantissa << 13);
  float value;
  std::memcpy(&value, &f, 4);
  return value;
}

ID3D12Resource* CreateBuffer(ID3D12Device* device, uint64_t size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = type;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ID3D12Resource* res = nullptr;
  device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(&res));
  return res;
}

D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  b.Transition.pResource = res;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = before;
  b.Transition.StateAfter = after;
  return b;
}

// Rows of RGBA16F pixels in an upload buffer laid out for CopyTextureRegion.
struct Image {
  std::vector<uint16_t> texels = std::vector<uint16_t>(kWidth * kHeight * 4);
  void Set(uint32_t x, uint32_t y, float r, float g, float b, float a) {
    uint16_t* p = &texels[(y * kWidth + x) * 4];
    p[0] = ToHalf(r), p[1] = ToHalf(g), p[2] = ToHalf(b), p[3] = ToHalf(a);
  }
  float Get(uint32_t x, uint32_t y, int c) const { return FromHalf(texels[(y * kWidth + x) * 4 + c]); }
};

void Upload(ID3D12GraphicsCommandList* cmd, ID3D12Resource* upload, ID3D12Resource* texture, const Image& image) {
  void* mapped = nullptr;
  upload->Map(0, nullptr, &mapped);
  std::memcpy(mapped, image.texels.data(), image.texels.size() * 2);
  upload->Unmap(0, nullptr);
  D3D12_TEXTURE_COPY_LOCATION src = {};
  src.pResource = upload;
  src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  src.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, kWidth, kHeight, 1, kWidth * 8};
  D3D12_TEXTURE_COPY_LOCATION dst = {};
  dst.pResource = texture;
  dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
}

struct Gpu {
  ID3D12Device* device = nullptr;
  ID3D12CommandQueue* queue = nullptr;
  ID3D12CommandAllocator* alloc = nullptr;
  ID3D12GraphicsCommandList* cmd = nullptr;
  ID3D12Fence* fence = nullptr;
  uint64_t fence_value = 0;

  explicit Gpu(ID3D12Device* d) : device(d) {
    D3D12_COMMAND_QUEUE_DESC desc = {};
    device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue));
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cmd));
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
  }
  void Submit() {
    cmd->Close();
    ID3D12CommandList* lists[] = {cmd};
    queue->ExecuteCommandLists(1, lists);
    queue->Signal(fence, ++fence_value);
    while (fence->GetCompletedValue() < fence_value) Sleep(1);
    alloc->Reset();
    cmd->Reset(alloc, nullptr);
  }
};

// The scene colour, like the game's: a float render target that also allows UAV access.
ID3D12Resource* CreateScene(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format,
                            D3D12_CPU_DESCRIPTOR_HANDLE* rtv) {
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
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ID3D12Resource* scene = nullptr;
  device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                  IID_PPV_ARGS(&scene));
  D3D12_DESCRIPTOR_HEAP_DESC rtvs = {};
  rtvs.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
  rtvs.NumDescriptors = 1;
  ID3D12DescriptorHeap* rtv_heap = nullptr;  // (kept until the process ends, as all here)
  device->CreateDescriptorHeap(&rtvs, IID_PPV_ARGS(&rtv_heap));
  *rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
  device->CreateRenderTargetView(scene, nullptr, *rtv);
  return scene;
}

struct Color {
  float c[4] = {};
};

// What a frame's passes leave at a pixel for the blend: the four targets and the lit scene.
struct Pixel {
  Color target[vegfix::SoftEdges::kTargets];
  Color scene;
};
struct Surface {
  float depth = 0, id = 0, albedo = 0;
};

// A core lit to `lit` (depth 0: none, that light on anything else), a fringe of `opacity` before it, or both.
Pixel Patch(const Surface& core, float lit, const Surface& fringe = {}, float opacity = 0) {
  Pixel p;
  p.target[0] = {{core.depth > 0 ? 1.0f : 0.0f, fringe.depth, core.depth, opacity}};
  p.target[1] = {{core.albedo, core.albedo * 0.5f, core.albedo * 0.25f, core.id}};
  const float weighted = fringe.albedo * opacity;
  p.target[2] = {{weighted, weighted, weighted, opacity}};
  p.target[3] = {{fringe.id, 0, 0, 0}};
  p.scene = {{lit, lit * 0.5f, lit * 0.25f, 1.0f}};
  return p;
}

// `value` over the rectangles, in all five.
void Paint(const Gpu& gpu, const vegfix::SoftEdges& soft, D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv, const Pixel& value,
           const std::vector<D3D12_RECT>& rects) {
  constexpr size_t kMost = 16;  // a clear's: NVIDIA's driver 32.0.16.2147 ends the process over 64
  for (size_t first = 0; first < rects.size(); first += kMost) {
    const UINT count = static_cast<UINT>(std::min(rects.size() - first, kMost));
    for (uint32_t t = 0; t < vegfix::SoftEdges::kTargets; ++t)
      gpu.cmd->ClearRenderTargetView(soft.target_rtv(t), value.target[t].c, count, rects.data() + first);
    gpu.cmd->ClearRenderTargetView(scene_rtv, value.scene.c, count, rects.data() + first);
  }
}

// soft_edges.hlsl's blend worked out here, a level at a time over the whole picture.
struct Reference {
  struct Texel {
    float light[3] = {};
    float depth = 0, id = 0;
  };
  struct Level {
    int width = 0, height = 0;
    std::vector<Texel> texels;
    Texel& At(int x, int y) {
      return texels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
    }
  };

  static bool Similar(float core, float fringe) {
    return core > 0 && std::fabs(core - fringe) <= 0.03f * std::max(core, fringe);
  }

  Reference(const std::vector<Pixel>& in, int width, int height) {
    for (int i = 0; i < kLevels; ++i) {
      levels[i].width = std::max(width >> i, 1);
      levels[i].height = std::max(height >> i, 1);
      levels[i].texels.resize(static_cast<size_t>(levels[i].width) * static_cast<size_t>(levels[i].height));
    }
    for (size_t i = 0; i < in.size(); ++i) {
      if (in[i].target[0].c[0] < 0.5f) continue;
      const float* albedo = in[i].target[1].c;
      const float least = std::max((0.2126f * albedo[0] + 0.7152f * albedo[1] + 0.0722f * albedo[2]) / 3, 0.01f);
      Texel& out = levels[0].texels[i];
      for (int c = 0; c < 3; ++c) out.light[c] = std::min(in[i].scene.c[c] / std::max(albedo[c], least), 64.0f);
      out.depth = in[i].target[0].c[2];
      out.id = albedo[3];
    }
    for (int i = 1; i < kLevels; ++i)
      for (int y = 0; y < levels[i].height; ++y)
        for (int x = 0; x < levels[i].width; ++x) Average(&levels[i - 1], x * 2, y * 2, &levels[i].At(x, y));
  }

  static void Average(Level* from, int x, int y, Texel* out) {
    const Texel s[4] = {from->At(x, y), from->At(x + 1, y), from->At(x, y + 1), from->At(x + 1, y + 1)};
    for (const Texel& t : s)
      if (t.depth > out->depth) out->depth = t.depth, out->id = t.id;
    int count = 0;
    for (const Texel& t : s) {
      if (t.id != out->id || !Similar(t.depth, out->depth)) continue;
      for (int c = 0; c < 3; ++c) out->light[c] += t.light[c];
      ++count;
    }
    for (float& c : out->light) c = count != 0 ? c / static_cast<float>(count) : 0;
  }

  Color Blend(const Pixel& p, int x, int y) {
    const float opacity = p.target[0].c[3], depth = p.target[0].c[1];
    if (1 - opacity >= 0.998f || depth <= 0) return p.scene;
    float light[3] = {}, weight = 0;
    for (int i = 0; i < kLevels && weight == 0; ++i) {
      Level& level = levels[i];
      const float scale = static_cast<float>(1 << i);
      const float cx = (static_cast<float>(x) + 0.5f) / scale - 0.5f,
                  cy = (static_cast<float>(y) + 0.5f) / scale - 0.5f;
      const int bx = static_cast<int>(std::floor(cx + 0.5f)), by = static_cast<int>(std::floor(cy + 0.5f));
      for (int k = 0; k < 9; ++k) {
        const int qx = std::clamp(bx + k % 3 - 1, 0, level.width - 1),
                  qy = std::clamp(by + k / 3 - 1, 0, level.height - 1);
        const Texel& t = level.At(qx, qy);
        if (t.id != p.target[3].c[0] || !Similar(t.depth, depth)) continue;
        const float dx = static_cast<float>(qx) - cx, dy = static_cast<float>(qy) - cy;
        const float share = 1 / (1 + dx * dx + dy * dy);
        for (int c = 0; c < 3; ++c) light[c] += t.light[c] * share;
        weight += share;
      }
    }
    if (weight == 0) return p.scene;
    Color out = p.scene;
    for (int c = 0; c < 3; ++c) {
      const float color = p.target[2].c[c] / std::max(p.target[2].c[3], 1e-4f) * light[c] / weight;
      out.c[c] = color * opacity + p.scene.c[c] * (1 - opacity);
    }
    return out;
  }

  static constexpr int kLevels = vegfix::SoftEdges::kLevels;
  Level levels[kLevels];
};

// Frames of random patches one after another: what a frame leaves in the levels must not show in the next. Every other
// one takes the colour before it too, for which the blend visits every pixel.
int CheckRandomFrames(Gpu& gpu) {
  constexpr int kW = 203, kH = 117;  // (neither a whole number of tiles)
  constexpr uint32_t kFrames = 12, kPitch = (kW * 8 + 255) / 256 * 256;
  vegfix::SoftEdges soft;
  std::string error;
  if (!soft.Initialize(gpu.device, &error) || !soft.EnsureSize(kW, kH, 0)) return 1;
  D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv;
  ID3D12Resource* scene = CreateScene(gpu.device, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT, &scene_rtv);
  ID3D12Resource* readback =
      CreateBuffer(gpu.device, kPitch * kH, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
  std::mt19937 random(7);
  const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); };
  const auto eighths = [&](int most) { return static_cast<float>(1 + pick(most)) / 8; };
  // (Exact in 16 bits, and no two of them near the tolerance's edge.)
  constexpr float kDepths[] = {51.0f / 1024, 52.0f / 1024, 60.0f / 1024, 200.0f / 1024};
  const auto surface = [&] {
    Surface s;
    s.depth = kDepths[pick(4)];
    s.id = vegfix::SoftEdges::DrawId(static_cast<uint32_t>(pick(3)));
    s.albedo = eighths(8);
    return s;
  };
  int failures = 0;
  vegfix::SoftEdges::Settings settings;
  for (uint32_t frame = 0; frame < kFrames; ++frame) {
    soft.Clear(gpu.cmd);
    std::vector<Pixel> pixels(static_cast<size_t>(kW * kH), Patch({}, 0.25f));
    Paint(gpu, soft, scene_rtv, pixels[0], {{0, 0, kW, kH}});
    const int patches = frame == 5 ? 0 : 4 + pick(30);
    for (int i = 0; i < patches; ++i) {
      const int kind = pick(4), x = pick(kW), y = pick(kH);
      const Surface core = kind != 1 ? surface() : Surface{}, fringe = kind != 0 ? surface() : Surface{};
      const float lit = eighths(40), opacity = kind != 0 ? eighths(8) : 0;
      const Pixel value = Patch(core, lit, fringe, opacity);
      const D3D12_RECT rect = {x, y, std::min(x + 1 + pick(40), kW), std::min(y + 1 + pick(30), kH)};
      Paint(gpu, soft, scene_rtv, value, {rect});
      for (int py = y; py < rect.bottom; ++py)
        for (int px = x; px < rect.right; ++px) pixels[static_cast<size_t>(py * kW + px)] = value;
    }
    settings.present = frame + 1;
    settings.snapshot = frame % 2 != 0;
    soft.Composite(gpu.cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
    const auto to_copy = Transition(scene, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    gpu.cmd->ResourceBarrier(1, &to_copy);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = scene;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, kW, kH, 1, kPitch};
    gpu.cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    const auto back = Transition(scene, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    gpu.cmd->ResourceBarrier(1, &back);
    gpu.Submit();

    Reference reference(pixels, kW, kH);
    void* mapped = nullptr;
    readback->Map(0, nullptr, &mapped);
    uint32_t blended = 0, wrong = 0;
    float worst = 0;
    for (int y = 0; y < kH; ++y)
      for (int x = 0; x < kW; ++x) {
        const Pixel& pixel = pixels[static_cast<size_t>(y * kW + x)];
        const auto* row = static_cast<const uint8_t*>(mapped) + static_cast<size_t>(y) * kPitch;
        const auto* got = reinterpret_cast<const uint16_t*>(row) + x * 4;
        const Color want = reference.Blend(pixel, x, y);
        float off = 0;
        for (int c = 0; c < 3; ++c) off = std::max(off, std::fabs(FromHalf(got[c]) - want.c[c]) / (0.05f + want.c[c]));
        blended += std::memcmp(&want, &pixel.scene, sizeof(want)) != 0;
        wrong += off > 0.005f;
        worst = std::max(worst, off);
      }
    readback->Unmap(0, nullptr);
    if (wrong != 0) ++failures;
    std::printf("random frame %2u%s: %5u pixels blended, largest difference %.4f%s\n", frame,
                settings.snapshot ? " (with the colour before)" : "", blended, worst, wrong != 0 ? "  <-- FAIL" : "");
  }
  return failures;
}

// The blend's own time (GPU timestamps): the median of 200, `share` of the picture's height a head of hair.
double BlendTime(Gpu& gpu, uint32_t width, uint32_t height, float share, bool snapshot) {
  constexpr uint32_t kRuns = 200;
  vegfix::SoftEdges soft;
  std::string error;
  if (!soft.Initialize(gpu.device, &error) || !soft.EnsureSize(width, height, 0)) return -1;
  D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv;
  ID3D12Resource* scene = CreateScene(gpu.device, width, height, DXGI_FORMAT_R11G11B10_FLOAT, &scene_rtv);
  ID3D12Resource* readback = CreateBuffer(gpu.device, 16, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_QUERY_HEAP_DESC desc = {};
  desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  desc.Count = 2;
  ID3D12QueryHeap* queries = nullptr;
  gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&queries));
  constexpr LONG kBand = 5;              // rows
  std::vector<D3D12_RECT> core, fringe;  // a disc, and a ring round it, by bands
  const float radius = share * static_cast<float>(height) / 2, ring = radius * 0.15f;
  const LONG cx = static_cast<LONG>(width / 2), cy = static_cast<LONG>(height / 2);
  const LONG reach = std::min(static_cast<LONG>(radius + ring), cy);
  for (LONG y = -reach; y + kBand <= reach; y += kBand) {
    const float dy = static_cast<float>(y);
    const auto half = [&](float r) { return static_cast<LONG>(std::sqrt(std::max(r * r - dy * dy, 0.0f))); };
    const LONG in = half(radius), out = half(radius + ring);
    if (in > 0) core.push_back({cx - in, cy + y, cx + in, cy + y + kBand});
    if (out > in) {
      fringe.push_back({cx - out, cy + y, cx - in, cy + y + kBand});
      fringe.push_back({cx + in, cy + y, cx + out, cy + y + kBand});
    }
  }
  Surface hair;
  hair.depth = kCoreDepth, hair.id = vegfix::SoftEdges::DrawId(0), hair.albedo = kCoreAlbedo;
  vegfix::SoftEdges::Settings settings;
  settings.snapshot = snapshot;
  UINT64 frequency = 1;
  gpu.queue->GetTimestampFrequency(&frequency);
  std::vector<double> times;
  for (uint32_t run = 0; run < kRuns; ++run) {
    soft.Clear(gpu.cmd);
    if (!core.empty()) {
      Paint(gpu, soft, scene_rtv, Patch(hair, kCore), core);
      Paint(gpu, soft, scene_rtv, Patch({}, kBackground, hair, 0.5f), fringe);
    }
    settings.present = run + 1;
    gpu.cmd->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    soft.Composite(gpu.cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
    gpu.cmd->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
    gpu.cmd->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback, 0);
    gpu.Submit();
    void* mapped = nullptr;
    readback->Map(0, nullptr, &mapped);
    const auto* ticks = static_cast<const UINT64*>(mapped);
    times.push_back(static_cast<double>(ticks[1] - ticks[0]) * 1e3 / static_cast<double>(frequency));
    readback->Unmap(0, nullptr);
  }
  std::sort(times.begin(), times.end());
  return times[times.size() / 2];
}

int Time() {
  ID3D12Device* device = nullptr;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) return 1;
  Gpu gpu(device);
  for (const auto& [width, height] : {std::pair{1920u, 1080u}, std::pair{2560u, 1440u}, std::pair{3840u, 2160u}})
    for (const float share : {0.0f, 0.3f, 0.9f}) {
      const double alone = BlendTime(gpu, width, height, share, false),
                   both = BlendTime(gpu, width, height, share, true);
      std::printf("%ux%u, hair over %2.0f%% of the height: %.3f ms, with the colour before %.3f ms\n", width, height,
                  static_cast<double>(share) * 100, alone, both);
    }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // (what was said before a crash is seen)
  if (argc > 1 && std::strcmp(argv[1], "--time") == 0) return Time();
  ID3D12Debug1* debug = nullptr;
  if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
    debug->EnableDebugLayer();
    debug->SetEnableGPUBasedValidation(TRUE);  // also checks descriptors and resource states as the GPU runs
  }
  ID3D12Device* device = nullptr;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
    std::printf("no D3D12 device\n");
    return 1;
  }
  ID3D12InfoQueue* info = nullptr;
  device->QueryInterface(IID_PPV_ARGS(&info));
  if (info != nullptr) {
    // The queue keeps a thousand messages and drops the rest. The test's own clears, which use other values than the
    // targets' clear value (and its scene has none), would fill it.
    D3D12_MESSAGE_ID ours[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE};
    D3D12_INFO_QUEUE_FILTER filter = {};
    filter.DenyList.NumIDs = 1;
    filter.DenyList.pIDList = ours;
    if (FAILED(info->AddStorageFilterEntries(&filter))) return 1;
  }

  vegfix::SoftEdges soft;
  std::string error;
  if (!soft.Initialize(device, &error) || !soft.EnsureSize(kWidth, kHeight, 0)) {
    std::printf("soft edges: %s\n", error.c_str());
    return 1;
  }

  Gpu gpu(device);
  ID3D12GraphicsCommandList* const cmd = gpu.cmd;
  const auto submit = [&] { gpu.Submit(); };
  D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv;
  ID3D12Resource* scene = CreateScene(device, kWidth, kHeight, DXGI_FORMAT_R16G16B16A16_FLOAT, &scene_rtv);
  ID3D12Resource* upload =
      CreateBuffer(device, kWidth * kHeight * 8, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
  ID3D12Resource* readback =
      CreateBuffer(device, kWidth * kHeight * 8, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

  // Frame 1: the coverage target is new, so the composite only clears it.
  vegfix::SoftEdges::Settings settings;
  soft.Composite(cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
  submit();

  Image scene_image, coverage, core_albedo, fringe_albedo, fringe_id;
  const float core_id = vegfix::SoftEdges::DrawId(0), other_id = vegfix::SoftEdges::DrawId(1);
  for (uint32_t y = 0; y < kHeight; ++y)
    for (uint32_t x = 0; x < kWidth; ++x) {
      const bool core = x >= 100 && x < 120;
      scene_image.Set(x, y, core ? kCore : kBackground, core ? kCore : kBackground, core ? kCore : kBackground, 1.0f);
      if (x < 16) scene_image.Set(x, y, 0.125f, 2.25f, 9.75f, 0.5f);
      float transmittance = 1.0f, fringe_depth = 0.0f;
      if (x >= 120 && x < 140) {  // fringe beside the core
        transmittance = (x - 120 + 0.5f) / 20.0f;
        fringe_depth = kCoreDepth;
      }
      float id = transmittance < 1.0f ? core_id : 0.0f;
      if (x >= 160 && x < 170) {  // fringe of another draw at the core's depth
        transmittance = 0.5f;
        fringe_depth = kCoreDepth;
        id = other_id;
      }
      if (x >= 200 && x < 210) {  // fringe far from any core
        transmittance = 0.5f;
        fringe_depth = kFarFringe;
        id = core_id;
      }
      coverage.Set(x, y, core ? 1.0f : 0.0f, fringe_depth, core ? kCoreDepth : 0.0f, 1.0f - transmittance);
      const float a = core ? 1.0f : 0.0f, opacity = 1.0f - transmittance;
      core_albedo.Set(x, y, kCoreAlbedo * a, kCoreAlbedo * a, kCoreAlbedo * a, core ? core_id : 0.0f);
      fringe_id.Set(x, y, id, id, id, id);
      fringe_albedo.Set(x, y, kFringeAlbedo * opacity, kFringeAlbedo * opacity, kFringeAlbedo * opacity, opacity);
    }

  settings.present = 2;
  settings.snapshot = true;
  // Frame 2: write the synthetic targets (one clear per column, the values do not change down a column) and scene,
  // then blend.
  {
    const Image* targets[vegfix::SoftEdges::kTargets] = {&coverage, &core_albedo, &fringe_albedo, &fringe_id};
    for (uint32_t t = 0; t < vegfix::SoftEdges::kTargets; ++t) {
      for (uint32_t x = 0; x < kWidth; ++x) {
        const Image& image = *targets[t];
        const float value[4] = {image.Get(x, 0, 0), image.Get(x, 0, 1), image.Get(x, 0, 2), image.Get(x, 0, 3)};
        const D3D12_RECT rect = {static_cast<LONG>(x), 0, static_cast<LONG>(x + 1), static_cast<LONG>(kHeight)};
        cmd->ClearRenderTargetView(soft.target_rtv(t), value, 1, &rect);
      }
    }
    const D3D12_RESOURCE_BARRIER to_copy =
        Transition(scene, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
    cmd->ResourceBarrier(1, &to_copy);
    Upload(cmd, upload, scene, scene_image);
    const D3D12_RESOURCE_BARRIER to_rt =
        Transition(scene, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &to_rt);
  }
  soft.Composite(cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
  {
    const D3D12_RESOURCE_BARRIER to_copy =
        Transition(scene, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd->ResourceBarrier(1, &to_copy);
    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource = scene;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, kWidth, kHeight, 1, kWidth * 8};
    cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    const D3D12_RESOURCE_BARRIER back =
        Transition(scene, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    cmd->ResourceBarrier(1, &back);
  }
  submit();

  Image result;
  void* mapped = nullptr;
  readback->Map(0, nullptr, &mapped);
  std::memcpy(result.texels.data(), mapped, result.texels.size() * 2);
  readback->Unmap(0, nullptr);

  int failures = 0;
  const auto check = [&](uint32_t x, float expected, const char* what) {
    const float got = result.Get(x, kHeight / 2, 0);
    const bool ok = std::fabs(got - expected) < 0.01f;
    if (!ok) ++failures;
    std::printf("%-28s x=%3u expected %.3f got %.3f %s\n", what, x, expected, got, ok ? "" : "  <-- FAIL");
  };
  check(50, kBackground, "background");
  check(110, kCore, "core");
  for (uint32_t x = 120; x < 140; x += 4) {
    const float t = (x - 120 + 0.5f) / 20.0f;
    check(x, kFringe * (1.0f - t) + kBackground * t, "fringe beside the core");
  }
  check(165, kBackground, "fringe of another draw");
  check(205, kBackground, "fringe without a near core");

  // The RR input changes format at cuts. Ask only after the blend, for both formats in the
  // same frame. Check all pixels including a modified fringe and the early returns in Composite.
  constexpr DXGI_FORMAT packed = DXGI_FORMAT_R11G11B10_FLOAT;
  constexpr DXGI_FORMAT wide = DXGI_FORMAT_R16G16B16A16_FLOAT;
  const auto check_snapshot = [&](DXGI_FORMAT format, const Image& expected) {
    ID3D12Resource* source = nullptr;
    auto* snapshot = soft.snapshot(format, &source);
    if (!snapshot || source != scene || snapshot->GetDesc().Format != format || snapshot->GetDesc().Width != kWidth ||
        snapshot->GetDesc().Height != kHeight) {
      std::printf("Missing or wrong snapshot %d\n", static_cast<int>(format));
      ++failures;
      return;
    }
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    const auto to_copy = Transition(snapshot, read, D3D12_RESOURCE_STATE_COPY_SOURCE);
    cmd->ResourceBarrier(1, &to_copy);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = snapshot;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint = {format, kWidth, kHeight, 1, kWidth * (format == packed ? 4u : 8u)};
    cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    const auto back = Transition(snapshot, D3D12_RESOURCE_STATE_COPY_SOURCE, read);
    cmd->ResourceBarrier(1, &back);
    submit();
    readback->Map(0, nullptr, &mapped);
    bool match = true;
    if (format == wide) {
      match = std::memcmp(mapped, expected.texels.data(), expected.texels.size() * 2) == 0;
    } else {
      // R11G11B10 has the same exponent as a half and 6, 6, 5 mantissa bits respectively.
      for (uint32_t i = 0; i < kWidth * kHeight && match; ++i) {
        const uint32_t bits = static_cast<const uint32_t*>(mapped)[i];
        const uint16_t half[] = {static_cast<uint16_t>((bits & 2047) << 4),
                                 static_cast<uint16_t>(((bits >> 11) & 2047) << 4),
                                 static_cast<uint16_t>((bits >> 22) << 5)};
        for (int c = 0; c != 3; ++c) {
          // Typed stores can truncate blue at 5 bits. Accept truncation or nearest rounding
          // of these positive normal half values, never an arbitrary absolute tolerance.
          const unsigned input = expected.texels[i * 4 + c];
          const unsigned unit = c == 2 ? 32u : 16u;
          const unsigned truncated = input / unit * unit;
          const unsigned nearest = (input + unit / 2) / unit * unit;
          if (half[c] != truncated && half[c] != nearest) {
            std::printf("pixel %u c%d: %.7f vs %.7f\n", i, c, FromHalf(half[c]),
                        FromHalf(static_cast<uint16_t>(input)));
            match = false;
          }
        }
      }
    }
    readback->Unmap(0, nullptr);
    if (!match) ++failures;
    std::printf("Pre-fringe format %d: %s\n", static_cast<int>(format), match ? "OK" : "FAILED");
  };
  check_snapshot(packed, scene_image);
  check_snapshot(wide, scene_image);
  ID3D12Resource* source = scene;
  if (soft.snapshot(DXGI_FORMAT_R8G8B8A8_UNORM, &source) || source) ++failures;
  // Once it has served, a frame without a blend gets none.
  soft.DropSnapshot();
  source = scene;
  if (soft.snapshot(packed, &source) || source) ++failures;
  // The blended scene is now the next frame's input. Its fringe must be different in both copies.
  ++settings.present;
  soft.Composite(cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
  submit();
  check_snapshot(wide, result);
  check_snapshot(packed, result);
  auto* native = soft.snapshot(DXGI_FORMAT_UNKNOWN, &source);
  if (!native || native != soft.snapshot(wide, &source)) ++failures;
  ++settings.present;
  settings.snapshot = false;
  soft.Composite(cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
  submit();
  if (soft.snapshot(wide, &source) || source) ++failures;
  soft.ReleaseRetired(settings.present + 8, 8);
  settings.snapshot = true;
  settings.present += 9;
  soft.Composite(cmd, scene, D3D12_RESOURCE_STATE_RENDER_TARGET, settings);
  submit();
  check_snapshot(packed, result);
  check_snapshot(wide, result);
  if (!soft.EnsureSize(kWidth / 2, kHeight, settings.present) || soft.snapshot(packed, &source) || source) ++failures;

  failures += CheckRandomFrames(gpu);

  if (info != nullptr) {
    const UINT64 count = info->GetNumStoredMessages();
    for (UINT64 i = 0; i < count; ++i) {
      SIZE_T size = 0;
      info->GetMessage(i, nullptr, &size);
      std::vector<char> buffer(size);
      auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
      info->GetMessage(i, message, &size);
      if (message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING) {
        std::printf("D3D12 %s: %s\n", message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR ? "ERROR" : "WARNING",
                    message->pDescription);
        if (message->Severity <= D3D12_MESSAGE_SEVERITY_ERROR) ++failures;
      }
    }
    std::printf("%llu debug layer messages\n", static_cast<unsigned long long>(count));
    if (info->GetNumMessagesDiscardedByMessageCountLimit() != 0) ++failures;
  } else {
    std::printf("debug layer not available\n");
  }
  std::printf(failures ? "FAILED (%d)\n" : "passed\n", failures);
  return failures ? 1 : 0;
}
