// SPDX-License-Identifier: MIT
// Offline test of the layered hair (src/soft_edges.*) with the D3D12 debug layer and GPU-based validation:
//
//   softedges_test
//   softedges_test --time    how long the clears and the passes take (no debug layer)
//
// A strand half see-through before a wall, dithered as the game does it, must come out half and half at every pixel.
// Then frames of random strands and walls, one after another in the same textures, against the same passes worked out
// on the CPU (Reference), and the colour before them that Ray Reconstruction takes.

#ifndef NOMINMAX
#define NOMINMAX
#endif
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

#include "kTestStrandPixel.h"
#include "kTestStrandVertex.h"
#include "soft_edges.hpp"

namespace {

using vegfix::SoftEdges;
constexpr uint32_t kLayers = SoftEdges::kLayers;
constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto kTarget = D3D12_RESOURCE_STATE_RENDER_TARGET;
constexpr auto kCopy = D3D12_RESOURCE_STATE_COPY_SOURCE;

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

// The scene's depth, like the game's: a depth buffer that compute shaders read.
ID3D12Resource* CreateDepth(ID3D12Device* device, uint32_t width, uint32_t height, D3D12_CPU_DESCRIPTOR_HANDLE* dsv) {
  D3D12_HEAP_PROPERTIES heap = {};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC desc = {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  desc.Width = width;
  desc.Height = height;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
  desc.SampleDesc.Count = 1;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  D3D12_CLEAR_VALUE clear = {};
  clear.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  ID3D12Resource* depth = nullptr;
  device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
                                  IID_PPV_ARGS(&depth));
  D3D12_DESCRIPTOR_HEAP_DESC dsvs = {};
  dsvs.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  dsvs.NumDescriptors = 1;
  ID3D12DescriptorHeap* dsv_heap = nullptr;  // (kept until the process ends, as all here)
  device->CreateDescriptorHeap(&dsvs, IID_PPV_ARGS(&dsv_heap));
  *dsv = dsv_heap->GetCPUDescriptorHandleForHeapStart();
  D3D12_DEPTH_STENCIL_VIEW_DESC view = {};
  view.Format = clear.Format;
  view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
  device->CreateDepthStencilView(depth, &view, *dsv);
  return depth;
}

struct Color {
  float c[4] = {};
};

// What an 8 bit sRGB texel with this code holds.
float Linear(int code) {
  const float v = static_cast<float>(code) / 255;
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

// A see-through surface as a hair draw leaves it: base colour and opacity, normal and draw ID, depth (0: none).
struct Strand {
  Color albedo, normal;
  float depth = 0;
};

// All a frame's draws leave at a pixel: the layers, the hair the game's own draw left visible, and the lit scene.
struct Pixel {
  std::vector<Strand> strands;
  Strand slice[kLayers + 1];
  float depth = 0;
  Color scene;
};

// Strands before a wall as the game draws them where its noise has this value, the visible one lit to `light`.
Pixel Draw(const std::vector<Strand>& strands, float wall, const Color& wall_color, float noise, float light) {
  Pixel p;
  p.strands = strands;
  p.depth = wall;
  p.scene = wall_color;
  const auto nearest = [&](float threshold, bool before_wall) {
    Strand found;
    for (const Strand& s : strands)
      if (s.albedo.c[3] > threshold && s.depth > found.depth && (!before_wall || s.depth > wall)) found = s;
    return found;
  };
  for (uint32_t k = 0; k < kLayers; ++k) p.slice[k] = nearest(SoftEdges::kThresholds[k], false);
  Strand& visible = p.slice[kLayers];
  visible = nearest(noise, true);
  if (visible.depth > 0) {
    p.depth = visible.depth;
    for (int c = 0; c < 3; ++c) p.scene.c[c] = visible.albedo.c[c] * light;
  }
  return p;
}

// Draws a strand over a rectangle into the layers, as the add-on does a hair draw: each sample keeps the nearest.
struct StrandDraw {
  struct Constants {
    float rect[4];  // left, top, right, bottom in clip space
    float albedo[4], normal[4];
    float depth;
    uint32_t samples;
  };
  ID3D12RootSignature* root = nullptr;
  ID3D12PipelineState *pipeline = nullptr, *over_all = nullptr;  // (the second whatever is there)

  explicit StrandDraw(ID3D12Device* device) {
    D3D12_ROOT_PARAMETER constants = {};
    constants.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    constants.Constants.Num32BitValues = sizeof(Constants) / 4;
    D3D12_ROOT_SIGNATURE_DESC desc = {};
    desc.NumParameters = 1;
    desc.pParameters = &constants;
    ID3DBlob* blob = nullptr;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, nullptr))) return;
    device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC state = {};
    state.pRootSignature = root;
    state.VS = {kTestStrandVertex, sizeof(kTestStrandVertex)};
    state.PS = {kTestStrandPixel, sizeof(kTestStrandPixel)};
    for (auto& target : state.BlendState.RenderTarget) target.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    state.SampleMask = UINT_MAX;
    state.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    state.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    state.DepthStencilState.DepthEnable = TRUE;
    state.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
    state.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    state.NumRenderTargets = SoftEdges::kTargets;
    std::copy_n(SoftEdges::kTargetFormats, SoftEdges::kTargets, state.RTVFormats);
    state.DSVFormat = SoftEdges::kDepthFormat;
    state.SampleDesc.Count = kLayers;
    device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&pipeline));
    state.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    device->CreateGraphicsPipelineState(&state, IID_PPV_ARGS(&over_all));
  }
  void Begin(ID3D12GraphicsCommandList* cmd, const SoftEdges& soft) const {
    const D3D12_CPU_DESCRIPTOR_HANDLE targets = soft.layer_rtvs(), depth = soft.layer_dsv();
    const D3D12_VIEWPORT viewport = {0, 0, static_cast<float>(soft.width()), static_cast<float>(soft.height()), 0, 1};
    const D3D12_RECT all = {0, 0, static_cast<LONG>(soft.width()), static_cast<LONG>(soft.height())};
    cmd->SetGraphicsRootSignature(root);
    cmd->OMSetRenderTargets(SoftEdges::kTargets, &targets, TRUE, &depth);
    cmd->RSSetViewports(1, &viewport);
    cmd->RSSetScissorRects(1, &all);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  }
  static void Draw(ID3D12GraphicsCommandList* cmd, const SoftEdges& soft, const Strand& s, const D3D12_RECT& r,
                   uint32_t samples) {
    const float w = static_cast<float>(soft.width()), h = static_cast<float>(soft.height());
    Constants c = {{static_cast<float>(r.left) / w * 2 - 1, 1 - static_cast<float>(r.top) / h * 2,
                    static_cast<float>(r.right) / w * 2 - 1, 1 - static_cast<float>(r.bottom) / h * 2}};
    std::copy_n(s.albedo.c, 4, c.albedo);
    std::copy_n(s.normal.c, 4, c.normal);
    c.depth = s.depth;
    c.samples = samples;
    cmd->SetGraphicsRoot32BitConstants(0, sizeof(c) / 4, &c, 0);
    cmd->DrawInstanced(4, 1, 0, 0);
  }
};

// The textures of a frame.
struct Frame {
  Gpu& gpu;
  SoftEdges soft;
  int width, height;
  ID3D12Resource *scene = nullptr, *depth = nullptr, *readback = nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE scene_rtv = {}, depth_dsv = {};
  StrandDraw strand_draw;
  std::vector<Pixel> pixels;
  bool ok = false;

  Frame(Gpu& g, int w, int h, DXGI_FORMAT format) : gpu(g), width(w), height(h), strand_draw(g.device) {
    const auto uw = static_cast<uint32_t>(w), uh = static_cast<uint32_t>(h);
    std::string error;
    ok = soft.Initialize(gpu.device, &error) && soft.EnsureSize(uw, uh) && strand_draw.pipeline != nullptr;
    if (!ok) std::printf("soft edges: %s\n", error.c_str());
    scene = CreateScene(gpu.device, uw, uh, format, &scene_rtv);
    depth = CreateDepth(gpu.device, uw, uh, &depth_dsv);
    readback = CreateBuffer(gpu.device, static_cast<uint64_t>(Pitch(8)) * uh, D3D12_HEAP_TYPE_READBACK,
                            D3D12_RESOURCE_STATE_COPY_DEST);
    pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
  }
  uint32_t Pitch(uint32_t bytes) const { return (static_cast<uint32_t>(width) * bytes + 255) / 256 * 256; }
  Pixel& At(int x, int y) {
    return pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
  }

  // `value` over the rectangles, in every texture. (The layers by draws alone: a clear of some rectangles of such a
  // depth buffer, whose samples are all in one place, leaves some of what was there on NVIDIA's driver 32.0.16.2147.)
  // `cleared`: the layers are empty there, by SoftEdges::Clear.
  void Paint(const Pixel& value, const std::vector<D3D12_RECT>& rects, bool cleared = false) {
    constexpr size_t kMost = 16;  // a clear's: NVIDIA's driver 32.0.16.2147 ends the process over 64
    const SIZE_T increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const Strand& visible = value.slice[kLayers];
    for (size_t first = 0; first < rects.size(); first += kMost) {
      const UINT count = static_cast<UINT>(std::min(rects.size() - first, kMost));
      const D3D12_RECT* const some = rects.data() + first;
      gpu.cmd->ClearRenderTargetView(soft.visible_rtvs(), visible.albedo.c, count, some);
      gpu.cmd->ClearRenderTargetView({soft.visible_rtvs().ptr + increment}, visible.normal.c, count, some);
      gpu.cmd->ClearDepthStencilView(depth_dsv, D3D12_CLEAR_FLAG_DEPTH, value.depth, 0, count, some);
      gpu.cmd->ClearRenderTargetView(scene_rtv, value.scene.c, count, some);
    }
    SoftEdges::CentreSamples(gpu.cmd, true);
    strand_draw.Begin(gpu.cmd, soft);
    gpu.cmd->SetPipelineState(strand_draw.over_all);
    for (const D3D12_RECT& r : rects)
      if (!cleared) StrandDraw::Draw(gpu.cmd, soft, {}, r, UINT32_MAX);
    gpu.cmd->SetPipelineState(strand_draw.pipeline);
    for (const Strand& s : value.strands) {
      uint32_t samples = 0;
      for (uint32_t k = 0; k < kLayers; ++k)
        if (s.albedo.c[3] > SoftEdges::kThresholds[k]) samples |= 1u << k;
      for (const D3D12_RECT& r : rects) StrandDraw::Draw(gpu.cmd, soft, s, r, samples);
    }
    SoftEdges::CentreSamples(gpu.cmd, false);
    for (const D3D12_RECT& r : rects)
      for (int y = r.top; y < r.bottom; ++y)
        for (int x = r.left; x < r.right; ++x) At(x, y) = value;
  }
  void Composite(SoftEdges::Settings settings, vegfix::Recording* use = nullptr) {
    settings.depth = depth;
    const auto readable = Transition(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, kRead);
    gpu.cmd->ResourceBarrier(1, &readable);
    soft.Composite(gpu.cmd, scene, kTarget, settings, use);
    const auto back = Transition(depth, kRead, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    gpu.cmd->ResourceBarrier(1, &back);
  }
  bool Finish() { return soft.Finish(gpu.cmd, scene, kTarget); }
  // Puts texels as Read gives them (8 bytes each) into the scene colour.
  void Write(const std::vector<uint8_t>& texels) {
    ID3D12Resource* const upload =
        CreateBuffer(gpu.device, texels.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    upload->Map(0, nullptr, &mapped);
    std::memcpy(mapped, texels.data(), texels.size());
    upload->Unmap(0, nullptr);
    const auto to_copy = Transition(scene, kTarget, D3D12_RESOURCE_STATE_COPY_DEST);
    gpu.cmd->ResourceBarrier(1, &to_copy);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    dst.pResource = scene;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.pResource = upload;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {scene->GetDesc().Format, static_cast<UINT>(width), static_cast<UINT>(height), 1,
                                     Pitch(8)};
    gpu.cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    const auto back = Transition(scene, D3D12_RESOURCE_STATE_COPY_DEST, kTarget);
    gpu.cmd->ResourceBarrier(1, &back);
    gpu.Submit();
    upload->Release();
  }
  // A texture's texels, `bytes` each, once the list has run. Rows are Pitch(bytes) apart.
  std::vector<uint8_t> Read(ID3D12Resource* texture, D3D12_RESOURCE_STATES state, uint32_t bytes) {
    const auto to_copy = Transition(texture, state, kCopy);
    gpu.cmd->ResourceBarrier(1, &to_copy);
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = texture;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint = {texture->GetDesc().Format, static_cast<UINT>(width), static_cast<UINT>(height), 1,
                                     Pitch(bytes)};
    gpu.cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    const auto back = Transition(texture, kCopy, state);
    gpu.cmd->ResourceBarrier(1, &back);
    gpu.Submit();
    void* mapped = nullptr;
    readback->Map(0, nullptr, &mapped);
    const auto* data = static_cast<const uint8_t*>(mapped);
    std::vector<uint8_t> out(data, data + static_cast<size_t>(Pitch(bytes)) * static_cast<size_t>(height));
    readback->Unmap(0, nullptr);
    return out;
  }
};

// soft_edges.hlsl's passes worked out here.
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

  static float Luminance(const float* c) { return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2]; }
  static float Divisor(const Color& albedo, int c) {
    return std::max(albedo.c[c], std::max(Luminance(albedo.c) / 3, 0.01f));
  }
  static float Apart(float a, float b) { return std::fabs(a - b) / std::max(std::max(a, b), 1e-9f); }
  // How alike two strands lie.
  static float Alike(const Color& a, const Color& b) {
    float dot = 0, aa = 0, bb = 0;
    for (int c = 0; c < 3; ++c) {
      const float u = a.c[c] * 2 - 1 + 1e-5f, v = b.c[c] * 2 - 1 + 1e-5f;
      dot += u * v, aa += u * u, bb += v * v;
    }
    return std::clamp(dot / std::sqrt(aa * bb), 0.0f, 1.0f);
  }

  Reference(Frame& f, const SoftEdges::Settings& s) : frame(f), settings(s) {
    for (int i = 0; i < kLevels; ++i) {
      levels[i].width = std::max(f.width >> i, 1);
      levels[i].height = std::max(f.height >> i, 1);
      levels[i].texels.resize(static_cast<size_t>(levels[i].width) * static_cast<size_t>(levels[i].height));
    }
    for (size_t i = 0; i < f.pixels.size(); ++i) {
      const Pixel& p = f.pixels[i];
      const Strand& visible = p.slice[kLayers];
      Texel& out = levels[0].texels[i];
      const bool hair = visible.albedo.c[3] > 0;
      for (int c = 0; c < 3; ++c)
        out.light[c] = hair ? std::min(p.scene.c[c] / Divisor(visible.albedo, c), 64.0f) : p.scene.c[c];
      out.depth = p.depth;
      out.id = hair ? visible.normal.c[3] : 0;
    }
    for (int i = 1; i < kLevels; ++i)
      for (int y = 0; y < levels[i].height; ++y)
        for (int x = 0; x < levels[i].width; ++x) Average(&levels[i - 1], x * 2, y * 2, &levels[i].At(x, y));
  }

  static void Average(Level* from, int x, int y, Texel* out) {
    Texel s[4];
    for (int i = 0; i < 4; ++i)
      s[i] = from->At(std::min(x + i % 2, from->width - 1), std::min(y + i / 2, from->height - 1));
    float nearest = 0, id = 0;
    for (const Texel& t : s)
      if (t.id > 0 && t.depth > nearest) nearest = t.depth, id = t.id;
    int count = 0;
    for (const Texel& t : s) {
      if (id == 0 || t.id != id || Apart(t.depth, nearest) > 0.03f) continue;
      for (int c = 0; c < 3; ++c) out->light[c] += t.light[c];
      ++count;
    }
    if (count == 0) return;
    for (float& c : out->light) c /= static_cast<float>(count);
    out->depth = nearest;
    out->id = id;
  }

  bool FarLight(int x, int y, float id, float depth, float* light) {
    float weight = 0;
    for (int i = 1; i < kLevels && weight == 0; ++i) {
      Level& level = levels[i];
      const float scale = static_cast<float>(1 << i);
      const float cx = (static_cast<float>(x) + 0.5f) / scale - 0.5f,
                  cy = (static_cast<float>(y) + 0.5f) / scale - 0.5f;
      const int bx = static_cast<int>(std::floor(cx + 0.5f)), by = static_cast<int>(std::floor(cy + 0.5f));
      for (int k = 0; k < 9; ++k) {
        const int qx = std::clamp(bx + k % 3 - 1, 0, level.width - 1),
                  qy = std::clamp(by + k / 3 - 1, 0, level.height - 1);
        const Texel& t = level.At(qx, qy);
        if (t.id != id || Apart(t.depth, depth) > 0.06f) continue;
        const float dx = static_cast<float>(qx) - cx, dy = static_cast<float>(qy) - cy;
        const float share = 1 / (1 + dx * dx + dy * dy);
        for (int c = 0; c < 3; ++c) light[c] += t.light[c] * share;
        weight += share;
      }
    }
    for (int c = 0; c < 3 && weight > 0; ++c) light[c] /= weight;
    return weight > 0;
  }

  template <typename F>
  void Round(int x, int y, F&& f) {
    for (int dy = -2; dy <= 2; ++dy)
      for (int dx = -2; dx <= 2; ++dx)
        if (x + dx >= 0 && y + dy >= 0 && x + dx < frame.width && y + dy < frame.height)
          f(frame.At(x + dx, y + dy), levels[0].At(x + dx, y + dy), static_cast<float>(dx * dx + dy * dy));
  }

  Color Resolve(int x, int y) {
    const Pixel& p = frame.At(x, y);
    if (p.slice[0].albedo.c[3] <= 0) return p.scene;
    const float own_id = levels[0].At(x, y).id;
    float color[3] = {}, covered = 0, weight = 0, last = p.depth + 1;
    float light_sum[3] = {}, unknown[3] = {}, unknown_share = 0;
    const Strand* unknown_layer = nullptr;
    for (uint32_t k = 0; k < kLayers; ++k) {
      const Strand& layer = p.slice[k];
      if (layer.albedo.c[3] <= 0) continue;
      float lit[3] = {}, base[3] = {}, known = 0, hidden = 0, open = 0;
      Round(x, y, [&](const Pixel& there, const Texel& t, float d2) {
        const float close = std::exp(-0.7f * d2);
        if (there.depth <= layer.depth * 1.0001f) open += close;
        else if (t.id <= 0 && there.depth < p.depth) hidden += close;
        if (t.id <= 0 || t.id != layer.normal.c[3]) return;
        const Strand& visible = there.slice[kLayers];
        const float w = std::exp(-0.5f * d2 / (settings.tune[0] * settings.tune[0])) *
                        std::exp(-Apart(there.depth, layer.depth) / settings.tune[1]) *
                        std::pow(Alike(visible.normal, layer.normal), settings.tune[2]);
        known += w;
        for (int c = 0; c < 3; ++c) {
          const float painted = Divisor(visible.albedo, c);
          lit[c] += t.light[c] * painted * w;
          base[c] += painted * w;
        }
      });
      float shown = 1;
      if (own_id <= 0) shown = layer.depth < p.depth ? 0.0f : 1.0f;
      else if (hidden > 0) shown = open / (open + hidden);
      const float share = std::min(layer.albedo.c[3] / settings.tune[3], 1.0f) * shown - covered;
      if (share <= 0) continue;
      covered += share;
      last = std::min(last, layer.depth);
      if (Luminance(base) <= 1e-3f) known = 0;
      const float trust = known > 1e-3f ? std::min(known / 0.15f, 1.0f) : 0;
      for (int c = 0; c < 3; ++c) {
        const float light = known > 1e-3f ? lit[c] / base[c] : 0;
        color[c] += share * trust * Divisor(layer.albedo, c) * light;
        light_sum[c] += share * trust * light;
        unknown[c] += share * (1 - trust) * Divisor(layer.albedo, c);
      }
      weight += share * trust;
      unknown_share += share * (1 - trust);
      if (trust < 1) unknown_layer = &layer;
    }
    if (unknown_layer != nullptr) {
      float others[3] = {};
      bool any = weight >= 0.02f;
      for (int c = 0; c < 3 && any; ++c) others[c] = light_sum[c] / weight;
      if (!any) any = FarLight(x, y, unknown_layer->normal.c[3], unknown_layer->depth, others);
      for (int c = 0; c < 3 && any; ++c) color[c] += unknown[c] * others[c];
      if (any) weight += unknown_share;
    }
    if (weight <= 0) return p.scene;
    const float left = 1 - covered;
    if (left > 0.002f) {
      float back[4] = {};
      float all_round = 0;
      Round(x, y, [&](const Pixel& there, const Texel& t, float d2) {
        const float w = std::exp(-0.7f * d2);
        all_round += w;
        if (there.depth >= last * (1 - 1e-5f) || t.id > 0) return;
        for (int c = 0; c < 3; ++c) back[c] += there.scene.c[c] * w;
        back[3] += w;
      });
      if (back[3] > 0) {
        const float shows = std::min(left, 2 * back[3] / all_round);
        for (int c = 0; c < 3; ++c) color[c] += shows * (own_id <= 0 ? p.scene.c[c] : back[c] / back[3]);
        weight += shows;
      }
    }
    Color out = p.scene;
    for (int c = 0; c < 3; ++c) out.c[c] = color[c] / weight;
    return out;
  }

  static constexpr int kLevels = SoftEdges::kLevels;
  Frame& frame;
  SoftEdges::Settings settings;
  Level levels[kLevels];
};

Strand MakeStrand(int albedo, int opacity, int normal, uint32_t draw, float depth) {
  Strand s;
  s.albedo = {{Linear(albedo), Linear(albedo * 3 / 4), Linear(albedo / 2), static_cast<float>(opacity) / 255}};
  constexpr int kNormals[][3] = {{128, 128, 255}, {230, 128, 204}, {128, 20, 60}};
  for (int c = 0; c < 3; ++c) s.normal.c[c] = static_cast<float>(kNormals[normal][c]) / 255;
  s.normal.c[3] = SoftEdges::DrawId(draw);
  s.depth = depth;
  return s;
}

// The half see-through strand: every pixel half its colour, half the wall's, whichever of the two the game left there.
int CheckHalfStrand(Gpu& gpu) {
  constexpr int kW = 64, kH = 48;
  Frame frame(gpu, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT);
  if (!frame.ok) return 1;
  const Strand strand = MakeStrand(188, 128, 0, 0, 0.05f);
  const Color wall = {{0.25f, 0.25f, 0.25f, 1.0f}};
  frame.soft.Clear(gpu.cmd);
  std::vector<D3D12_RECT> kept, gone;
  for (LONG y = 0; y < kH; ++y)
    for (LONG x = 0; x < kW; ++x) ((x + y) % 2 != 0 ? kept : gone).push_back({x, y, x + 1, y + 1});
  frame.Paint(Draw({strand}, 0.01f, wall, 0.1f, 2.0f), kept);
  frame.Paint(Draw({strand}, 0.01f, wall, 0.9f, 2.0f), gone);
  frame.Composite({});
  const auto texels = frame.Read(frame.scene, kTarget, 8);
  const float opacity = 128.0f / 255 / SoftEdges::Settings().tune[3],
              want = strand.albedo.c[0] * 2 * opacity + wall.c[0] * (1 - opacity);
  float worst = 0;
  for (int y = 0; y < kH; ++y)
    for (int x = 0; x < kW; ++x) {
      const auto* row = reinterpret_cast<const uint16_t*>(texels.data() + static_cast<size_t>(y) * frame.Pitch(8));
      const float error = std::fabs(FromHalf(row[x * 4]) - want);
      if (!std::isfinite(error)) return 1;
      worst = std::max(worst, error);
    }
  // The last 8x8 group has just one valid pixel. Only the diagonal neighbour, in a different group, saw
  // this strand. Lanes outside the picture must still bring in the two-pixel border for the last group.
  Frame corner(gpu, kW + 1, kH + 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
  if (!corner.ok) return 1;
  corner.soft.Clear(gpu.cmd);
  corner.Paint(Draw({}, 0.01f, wall, 0, 0), {{0, 0, kW + 1, kH + 1}}, true);
  corner.Paint(Draw({strand}, 0.01f, wall, 0.1f, 2.0f), {{kW - 1, kH - 1, kW, kH}});
  corner.Paint(Draw({strand}, 0.01f, wall, 0.9f, 2.0f), {{kW, kH, kW + 1, kH + 1}});
  corner.Composite({});
  const auto edge = corner.Read(corner.scene, kTarget, 8);
  const auto* last = reinterpret_cast<const uint16_t*>(edge.data() + kH * corner.Pitch(8));
  const float corner_error = std::fabs(FromHalf(last[kW * 4]) - want);
  const bool ok = worst < 0.002f && corner_error < 0.002f;
  std::printf("half see-through strand: %.3f everywhere, largest difference %.4f, last pixel %.4f%s\n", want, worst,
              corner_error, ok ? "" : "  <-- FAIL");
  return ok ? 0 : 1;
}

// The colour before the blend against what was painted, in both of the formats Ray Reconstruction may ask for.
int CheckSnapshot(Frame& frame, DXGI_FORMAT format) {
  const bool packed = format == DXGI_FORMAT_R11G11B10_FLOAT;
  ID3D12Resource* source = nullptr;
  ID3D12Resource* const snapshot = frame.soft.snapshot(format, &source);
  if (snapshot == nullptr || source != frame.scene || snapshot->GetDesc().Format != format) {
    std::printf("missing or wrong snapshot %d\n", static_cast<int>(format));
    return 1;
  }
  const auto texels = frame.Read(snapshot, kRead, packed ? 4 : 8);
  int wrong = 0;
  for (int y = 0; y < frame.height; ++y)
    for (int x = 0; x < frame.width; ++x) {
      const uint8_t* const row = texels.data() + static_cast<size_t>(y) * frame.Pitch(packed ? 4 : 8);
      uint16_t half[3];
      if (packed) {  // the exponent of a half with 6, 6 and 5 bits of its mantissa
        const uint32_t bits = reinterpret_cast<const uint32_t*>(row)[x];
        half[0] = static_cast<uint16_t>((bits & 2047) << 4);
        half[1] = static_cast<uint16_t>(((bits >> 11) & 2047) << 4);
        half[2] = static_cast<uint16_t>((bits >> 22) << 5);
      } else {
        std::memcpy(half, row + x * 8, sizeof(half));
      }
      for (int c = 0; c < 3; ++c) {
        const float want = frame.At(x, y).scene.c[c];
        wrong += std::fabs(FromHalf(half[c]) - want) > want * (packed ? (c == 2 ? 1 / 32.0f : 1 / 64.0f) : 1 / 1024.0f);
      }
    }
  if (wrong != 0) std::printf("colour before, format %d: %d values wrong\n", static_cast<int>(format), wrong);
  return wrong != 0 ? 1 : 0;
}

// The light kept from frame to frame, on a solid card before a wall: a change of the light comes in by its share of
// what is known, at once on a card at another depth, and an edge of the light on a moving card moves with it.
int CheckKeptLight(Gpu& gpu) {
  constexpr int kW = 192, kH = 48, kStep = 3;
  Frame frame(gpu, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT);
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
  ID3D12Resource* const velocity = CreateScene(gpu.device, kW, kH, DXGI_FORMAT_R16G16_UNORM, &rtv);
  if (!frame.ok || velocity == nullptr) return 1;
  SoftEdges::Settings settings;
  settings.velocity = velocity;
  // One frame: the light left of `edge` and right of it, the card moved by `step` pixels since the frame before.
  const auto run = [&](float left, float right, int edge, int step, float depth, int opacity = 255) {
    const float moved = static_cast<float>(step) / kW / 0.5f * (0.499f * 0.5f) + 32767.0f / 65535.0f;
    const float motion[4] = {moved, 32767.0f / 65535.0f, 0, 0};
    gpu.cmd->ClearRenderTargetView(rtv, motion, 0, nullptr);
    const Strand strand = MakeStrand(188, opacity, 0, 0, depth);
    const Color wall = {{0.25f, 0.25f, 0.25f, 1.0f}};
    frame.soft.Clear(gpu.cmd);
    frame.Paint(Draw({strand}, 0.01f, wall, 0.1f, left), {{0, 0, edge, kH}}, false);
    frame.Paint(Draw({strand}, 0.01f, wall, 0.1f, right), {{edge, 0, kW, kH}}, false);
    const auto readable = Transition(velocity, kTarget, kRead);
    gpu.cmd->ResourceBarrier(1, &readable);
    ++settings.present;
    frame.Composite(settings);
    const auto back = Transition(velocity, kRead, kTarget);
    gpu.cmd->ResourceBarrier(1, &back);
    const auto texels = frame.Read(frame.scene, kTarget, 8);
    std::vector<float> row(kW);
    const auto* half = reinterpret_cast<const uint16_t*>(texels.data() + static_cast<size_t>(kH / 2) * frame.Pitch(8));
    for (size_t x = 0; x < row.size(); ++x) row[x] = FromHalf(half[x * 4]) / strand.albedo.c[0];
    return row;
  };
  float once = 0;  // what one frame knows of a card that shows everywhere
  for (int y = -2; y <= 2; ++y)
    for (int x = -2; x <= 2; ++x) once += std::exp(-0.5f * static_cast<float>(x * x + y * y));
  int failures = 0;
  const auto check = [&](const char* what, float got, float want) {
    const bool ok = std::fabs(got - want) < 0.02f;
    std::printf("kept light, %s: %.3f, expected %.3f%s\n", what, got, want, ok ? "" : "  <-- FAIL");
    failures += !ok;
  };
  constexpr int kMiddle = kW / 2, kFrames = 12;
  const auto warm = [&] {
    settings.present += 100;  // start each case without residual light from the previous change
    for (int i = 0; i < kFrames; ++i) run(2, 2, kMiddle, 0, 0.05f);
  };
  warm();
  const float most = settings.tune[4];
  // Shown is twice that and the light kept round the pixel until then, which was 2.
  float round = 0;
  for (int y = -1; y <= 1; ++y)
    for (int x = -1; x <= 1; ++x) round += std::exp(-0.5f * static_cast<float>(x * x + y * y));
  const float change = (2 * (most * 2 + once) / (most + once) + round * 2) / (2 + round);
  check("a change", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], change);
  warm();
  settings.present += 4;  // run adds one more
  check("five presents", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], change);
  warm();
  settings.present += 5;
  check("six presents", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], change);
  warm();
  settings.present += 11;
  check("two bursts", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], change);
  warm();
  frame.soft.Clear(nullptr);
  ++settings.present;
  check("disabled for a render", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], 1);
  warm();
  frame.soft.Clear(gpu.cmd);
  ++settings.present;
  check("a render without a blend", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], 1);
  warm();
  settings.present += 12;
  check("a long pause", run(1, 1, kMiddle, 0, 0.05f)[kMiddle], 1);
  check("another depth", run(3, 3, kMiddle, 0, 0.07f)[kMiddle], 3);
  // Reconstruction needs the raw noise on opaque scenery drawn by the same shaders as hair.
  settings.noise = 1;
  warm();
  const auto raw = run(1, 3, kMiddle, 0, 0.05f);
  check("opaque, dark side", raw[kMiddle - 1], 1);
  check("opaque, bright side", raw[kMiddle], 3);
  settings.present += 100;
  for (int i = 0; i < kFrames; ++i) run(2, 2, kMiddle, 0, 0.05f, 254);
  check("nearly opaque still keeps light", run(1, 1, kMiddle, 0, 0.05f, 254)[kMiddle], change);
  // At an eight metre view distance a change to another lock 3.2 cm behind it should not bring the
  // previous lock's sunlight to the new one. At the same depth it must still suppress single-frame noise.
  constexpr float kDistance = 800, kNear = 10;
  const auto distant = [&](float distance) {
    settings.present += 100;
    for (int i = 0; i < kFrames; ++i) run(2, 2, kMiddle, 0, kNear / kDistance, 254);
    return run(1, 1, kMiddle, 0, kNear / distance, 254)[kMiddle];
  };
  const float steady = distant(kDistance);
  const float behind = distant(kDistance + 3.2f);
  const bool separate = steady > 1.5f && steady <= 2.01f && std::fabs(behind - 1) < 0.10f;
  std::printf("kept light, distant locks: %.3f same, %.3f behind%s\n", steady, behind, separate ? "" : "  <-- FAIL");
  failures += !separate;
  settings.noise = 0;
  settings.present += 100;
  run(1, 3, 60, 0, 0.05f);
  int edge = 60;
  for (int i = 0; i < kFrames; ++i) run(1, 3, edge += kStep, kStep, 0.05f);
  const auto row = run(1, 3, edge += kStep, kStep, 0.05f);
  check("left of a moving edge", row[static_cast<size_t>(edge - 5)], 1);
  check("right of a moving edge", row[static_cast<size_t>(edge + 4)], 3);
  // The same moved by the camera's jitter alone, which the motion leaves out.
  settings.present += 100;
  edge = 60;
  run(1, 3, edge, 0, 0.05f);
  settings.jitter_back[0] = -kStep;
  for (int i = 0; i < kFrames; ++i) run(1, 3, edge += kStep, 0, 0.05f);
  const auto jittered = run(1, 3, edge += kStep, 0, 0.05f);
  check("left of an edge moved by the jitter", jittered[static_cast<size_t>(edge - 5)], 1);
  check("right of an edge moved by the jitter", jittered[static_cast<size_t>(edge + 4)], 3);
  settings.jitter_back[0] = 0;
  // A stationary light edge falls halfway between two pixels. Straddle the point where the nearest
  // history texel changes. Both sides should see the same mix of the old light and the new flat light.
  const auto at_edge = [&](float shift) {
    settings.present += 100;
    settings.jitter_back[0] = 0;
    for (int i = 0; i < kFrames; ++i) run(1, 3, kMiddle, 0, 0.05f);
    settings.jitter_back[0] = shift;
    return run(2, 2, kMiddle, 0, 0.05f)[kMiddle - 1];
  };
  check("just below half a pixel", at_edge(0.499f), 2);
  check("just above half a pixel", at_edge(0.501f), 2);
  settings.jitter_back[0] = 0;
  // Hair painted 60% opaque before a bright wall, with one pixel in one frame that shows the wall: no flash round it.
  settings.present += 100;
  const auto hole = [&](bool shows) {
    const float centre[4] = {32767.0f / 65535.0f, 32767.0f / 65535.0f, 0, 0};
    gpu.cmd->ClearRenderTargetView(rtv, centre, 0, nullptr);
    const Strand strand = MakeStrand(100, 153, 0, 0, 0.05f);
    const Color wall = {{8, 8, 8, 1}};
    frame.soft.Clear(gpu.cmd);
    frame.Paint(Draw({strand}, 0.01f, wall, 0.1f, 1), {{0, 0, kW, kH}}, false);
    if (shows) frame.Paint(Draw({strand}, 0.01f, wall, 0.9f, 1), {{kMiddle, kH / 2, kMiddle + 1, kH / 2 + 1}});
    const auto readable = Transition(velocity, kTarget, kRead);
    gpu.cmd->ResourceBarrier(1, &readable);
    ++settings.present;
    frame.Composite(settings);
    const auto back = Transition(velocity, kRead, kTarget);
    gpu.cmd->ResourceBarrier(1, &back);
    const auto texels = frame.Read(frame.scene, kTarget, 8);
    const auto* half = reinterpret_cast<const uint16_t*>(texels.data() + static_cast<size_t>(kH / 2) * frame.Pitch(8));
    return FromHalf(half[(kMiddle + 1) * 4]) / strand.albedo.c[0];
  };
  for (int i = 0; i < 3; ++i) hole(false);
  check("beside a hole of one frame", hole(true), 1);
  velocity->Release();
  return failures;
}

// Ray tracing's noise behind thin hair: a wall dark but for one pixel in fifty, two hundred times as bright and another
// one every frame. As noise it must come out with the same light, and not as spots that stay from frame to frame.
int CheckNoise(Gpu& gpu) {
  constexpr int kW = 96, kH = 48, kFrames = 48, kEdge = 4;
  constexpr float kBright = 40;
  const Strand strand = MakeStrand(100, 100, 0, 0, 0.05f);
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
  ID3D12Resource* const velocity = CreateScene(gpu.device, kW, kH, DXGI_FORMAT_R16G16_UNORM, &rtv);
  if (velocity == nullptr) return 1;
  const float still[4] = {32767.0f / 65535.0f, 32767.0f / 65535.0f, 0, 0};
  gpu.cmd->ClearRenderTargetView(rtv, still, 0, nullptr);
  const auto readable = Transition(velocity, kTarget, kRead);
  gpu.cmd->ResourceBarrier(1, &readable);
  struct Seen {
    double light = 0, lit = 0, stay = 0;  // the mean; pixels of hair with a spot; those with one the frame before too
    double wall = 0;                      // the mean of the wall as painted
  };
  const auto run = [&](bool noise) {
    Frame frame(gpu, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT);
    SoftEdges::Settings settings;
    settings.velocity = velocity;
    std::mt19937 random(7);
    std::vector<bool> before(static_cast<size_t>(kW) * kH);
    Seen seen;
    double walls = 0, shown = 0;
    for (int n = 0; n < kFrames; ++n) {
      std::vector<D3D12_RECT> wall, bright;
      std::vector<bool> hair(before.size(), true);
      for (LONG y = 0; y < kH; ++y)
        for (LONG x = 0; x < kW; ++x) {
          if (static_cast<float>(random() % 1000) < 1000 * strand.albedo.c[3] / settings.tune[3]) continue;
          const bool spike = random() % 50 == 0;
          (spike ? bright : wall).push_back({x, y, x + 1, y + 1});
          walls += spike ? kBright : 0.2;
          ++shown;
          hair[static_cast<size_t>(y) * kW + static_cast<size_t>(x)] = false;
        }
      frame.soft.Clear(gpu.cmd);
      frame.Paint(Draw({strand}, 0.01f, {{0.2f, 0.2f, 0.2f, 1}}, 0.1f, 1), {{0, 0, kW, kH}}, false);
      frame.Paint(Draw({strand}, 0.01f, {{0.2f, 0.2f, 0.2f, 1}}, 0.95f, 1), wall);
      frame.Paint(Draw({strand}, 0.01f, {{kBright, kBright, kBright, 1}}, 0.95f, 1), bright);
      ++settings.present;
      settings.noise = noise ? static_cast<uint32_t>(n) + 1 : 0;
      frame.Composite(settings);
      const auto texels = frame.Read(frame.scene, kTarget, 8);
      if (n < 8) continue;
      std::vector<bool> now(before.size());
      for (int y = kEdge; y < kH - kEdge; ++y)
        for (int x = kEdge; x < kW - kEdge; ++x) {
          const auto* half = reinterpret_cast<const uint16_t*>(texels.data() + static_cast<size_t>(y) * frame.Pitch(8));
          const float value = FromHalf(half[static_cast<size_t>(x) * 4]);
          const size_t at = static_cast<size_t>(y) * kW + static_cast<size_t>(x);
          seen.light += value;
          // (The wall's own bright pixels count for the next frame alone: none is there in both but by chance.)
          now[at] = hair[at] && value > 0.8f;
          seen.lit += now[at];
          seen.stay += now[at] && before[at];
        }
      before = now;
    }
    const double pixels = static_cast<double>(kFrames - 8) * (kW - 2 * kEdge) * (kH - 2 * kEdge);
    return Seen{seen.light / pixels, seen.lit / pixels, seen.stay / pixels, walls / shown};
  };
  const Seen averaged = run(false), noise = run(true);
  velocity->Release();
  const double share = std::min(strand.albedo.c[3] / SoftEdges::Settings().tune[3], 1.0f);
  const double want = share * strand.albedo.c[0] + (1 - share) * noise.wall;
  const bool ok = std::fabs(noise.light / want - 1) < 0.04 && noise.stay < 0.1 * averaged.stay && averaged.stay > 0.01;
  std::printf(
      "noise behind thin hair: light %.4f, averaged %.4f, expected %.4f; hair with a bright spot %.2f%%, averaged "
      "%.2f%%; the frame "
      "before too %.3f%%, averaged %.3f%%%s\n",
      noise.light, averaged.light, want, noise.lit * 100, averaged.lit * 100, noise.stay * 100, averaged.stay * 100,
      ok ? "" : "  <-- FAIL");
  return !ok;
}

// Glass between the hair and the wall, drawn after the hair's blend and only where the game shows the wall, and smoke
// before both: as if the wall had been tinted from the start and the smoke added last. With the light kept and without.
int CheckGlass(Gpu& gpu, bool kept, float smoke) {
  constexpr int kW = 96, kH = 64;
  constexpr float kTint[3] = {0.2f, 0.45f, 0.6f}, kShine[3] = {0.02f, 0.03f, 0.9f};  // (blue: more light than before)
  Frame plain(gpu, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT), late(gpu, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT);
  D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
  ID3D12Resource* const velocity = CreateScene(gpu.device, kW, kH, DXGI_FORMAT_R16G16_UNORM, &rtv);
  if (!plain.ok || !late.ok || velocity == nullptr) return 1;
  const float still[4] = {32767.0f / 65535.0f, 32767.0f / 65535.0f, 0, 0};
  gpu.cmd->ClearRenderTargetView(rtv, still, 0, nullptr);
  const auto readable = Transition(velocity, kTarget, kRead);
  gpu.cmd->ResourceBarrier(1, &readable);
  const Color wall = {{4, 2, 1, 1}};
  Color tinted = wall;
  for (int c = 0; c < 3; ++c) tinted.c[c] = wall.c[c] * kTint[c] + kShine[c];
  // Hair at the left, more of it to the right, none at the far right.
  constexpr int kOpacities[] = {40, 90, 128, 165}, kParts = 5;
  std::mt19937 random(11);
  SoftEdges::Settings settings;
  settings.velocity = kept ? velocity : nullptr;
  std::vector<uint8_t> want, got;
  for (int n = 0; n < (kept ? 5 : 1); ++n) {
    plain.soft.Clear(gpu.cmd);
    late.soft.Clear(gpu.cmd);
    std::vector<D3D12_RECT> rects[2][kParts];
    for (LONG y = 0; y < kH; ++y)
      for (LONG x = 0; x < kW; ++x) {
        const int part = static_cast<int>(x) * kParts / kW;
        const float noise = static_cast<float>(random() % 256) * settings.tune[3];
        const bool hair = part < kParts - 1 && noise < static_cast<float>(kOpacities[part]);
        rects[hair ? 1 : 0][part].push_back({x, y, x + 1, y + 1});
      }
    for (int part = 0; part < kParts; ++part)
      for (int hair = 0; hair < 2; ++hair) {
        std::vector<Strand> strands;
        if (part < kParts - 1) strands.push_back(MakeStrand(188, kOpacities[part], 0, 0, 0.05f));
        const float noise = hair != 0 ? 0.0f : 0.99f;
        plain.Paint(Draw(strands, 0.01f, tinted, noise, 0.5f), rects[hair][part], true);
        late.Paint(Draw(strands, 0.01f, wall, noise, 0.5f), rects[hair][part], true);
      }
    ++settings.present;
    settings.later = false;
    plain.Composite(settings);
    settings.later = true;
    late.Composite(settings);
    want = plain.Read(plain.scene, kTarget, 8);
    got = late.Read(late.scene, kTarget, 8);
    for (int y = 0; y < kH; ++y)
      for (int x = 0; x < kW; ++x) {
        auto* texel = reinterpret_cast<uint16_t*>(got.data() + static_cast<size_t>(y) * late.Pitch(8)) + x * 4;
        const bool behind = late.At(x, y).slice[kLayers].depth <= 0;
        for (int c = 0; c < 3; ++c) {
          const float v = FromHalf(texel[c]);
          texel[c] = ToHalf((behind ? v * kTint[c] + kShine[c] : v) + smoke);
        }
      }
    late.Write(got);
    if (!late.Finish() || late.Finish()) return 1;  // (once a blend)
    got = late.Read(late.scene, kTarget, 8);
  }
  float worst = 0;
  int wrong = 0;
  for (int y = 0; y < kH; ++y)
    for (int x = 0; x < kW; ++x)
      for (int c = 0; c < 3; ++c) {
        const size_t row = static_cast<size_t>(y) * late.Pitch(8), at = static_cast<size_t>(x) * 4 + c;
        const float a = FromHalf(reinterpret_cast<const uint16_t*>(want.data() + row)[at]) + smoke,
                    b = FromHalf(reinterpret_cast<const uint16_t*>(got.data() + row)[at]);
        worst = std::max(worst, std::fabs(a - b) / a);
        wrong += std::fabs(a - b) > 0.01f * a;
      }
  // (Thin hair none of which shows near a pixel at the picture's edge lacks its share of the smoke: seen at two.)
  const int allowed = smoke > 0 ? 3 * 2 : 0;
  std::printf("glass behind hair%s%s: largest difference %.4f, %d values wrong%s\n", kept ? ", light kept" : "",
              smoke > 0 ? ", smoke before it" : "", worst, wrong, wrong > allowed ? "  <-- FAIL" : "");
  velocity->Release();
  return wrong > allowed ? 1 : 0;
}

// Frames of random patches one after another: what a frame leaves in the textures must not show in the next.
int CheckRandomFrames(Gpu& gpu) {
  constexpr int kW = 203, kH = 117;  // (neither a whole number of groups)
  constexpr uint32_t kFrames = 12;
  Frame frame(gpu, kW, kH, DXGI_FORMAT_R16G16B16A16_FLOAT);
  if (!frame.ok) return 1;
  std::mt19937 random(7);
  const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<uint32_t>(n)); };
  // (No two of them near any tolerance's edge.)
  constexpr float kDepths[] = {0.02f, 0.05f, 0.06f, 0.2f};
  constexpr int kOpacities[] = {20, 70, 120, 180, 230, 255};
  int failures = 0;
  SoftEdges::Settings settings;
  for (uint32_t n = 0; n < kFrames; ++n) {
    frame.soft.Clear(gpu.cmd);
    frame.Paint(Draw({}, 0.01f, {{0.25f, 0.25f, 0.25f, 1.0f}}, 0, 0), {{0, 0, kW, kH}}, true);
    const int patches = n == 5 ? 0 : 20 + pick(60);
    for (int i = 0; i < patches; ++i) {
      std::vector<Strand> strands(static_cast<size_t>(pick(4)));
      for (Strand& s : strands)
        s = MakeStrand(40 + pick(200), kOpacities[pick(6)], pick(3), static_cast<uint32_t>(pick(3)), kDepths[pick(4)]);
      const float shade = static_cast<float>(1 + pick(16)) / 8;
      const Pixel value = Draw(strands, pick(2) != 0 ? 0.01f : 0.055f, {{shade, shade / 2, shade / 4, 1.0f}},
                               static_cast<float>(pick(256)) / 256, static_cast<float>(1 + pick(24)) / 8);
      const int x = pick(kW), y = pick(kH);
      frame.Paint(value, {{x, y, std::min(x + 1 + pick(24), kW), std::min(y + 1 + pick(20), kH)}});
    }
    settings.present = n + 1;
    settings.snapshot = n % 2 != 0;
    settings.later = n % 4 >= 2;  // (with nothing see-through drawn, Finish must give what Resolve does alone)
    frame.Composite(settings);
    if (frame.Finish() != settings.later) ++failures;
    const auto texels = frame.Read(frame.scene, kTarget, 8);
    Reference reference(frame, settings);
    uint32_t changed = 0, wrong = 0;
    float worst = 0;
    for (int y = 0; y < kH; ++y)
      for (int x = 0; x < kW; ++x) {
        const auto* got =
            reinterpret_cast<const uint16_t*>(texels.data() + static_cast<size_t>(y) * frame.Pitch(8)) + x * 4;
        const Color want = reference.Resolve(x, y);
        float off = 0;
        for (int c = 0; c < 3; ++c) off = std::max(off, std::fabs(FromHalf(got[c]) - want.c[c]) / (0.05f + want.c[c]));
        changed += std::memcmp(&want, &frame.At(x, y).scene, sizeof(want)) != 0;
        wrong += off > 0.0065f;  // (8 bit opacities, divided by the one that counts as solid)
        worst = std::max(worst, off);
      }
    if (settings.snapshot) {
      failures += CheckSnapshot(frame, DXGI_FORMAT_R11G11B10_FLOAT);
      failures += CheckSnapshot(frame, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }
    ID3D12Resource* source = nullptr;
    if (!settings.snapshot && frame.soft.snapshot(DXGI_FORMAT_UNKNOWN, &source) != nullptr) ++failures;
    if (wrong != 0) ++failures;
    std::printf("random frame %2u%s: %5u pixels of hair, largest difference %.4f%s\n", n,
                settings.snapshot ? " (with the colour before)" : "", changed, worst, wrong != 0 ? "  <-- FAIL" : "");
  }

  // Once a snapshot has served there is none, nor after a frame whose layers were not cleared: that one stays as it is.
  ID3D12Resource* source = nullptr;
  settings.snapshot = true;
  frame.soft.Clear(gpu.cmd);
  frame.Composite(settings);
  const auto before = frame.Read(frame.scene, kTarget, 8);
  if (frame.soft.snapshot(DXGI_FORMAT_UNKNOWN, &source) == nullptr || source != frame.scene) ++failures;
  if (frame.soft.snapshot(DXGI_FORMAT_R8G8B8A8_UNORM, &source) != nullptr) ++failures;
  frame.soft.DropSnapshot();
  if (frame.soft.snapshot(DXGI_FORMAT_UNKNOWN, &source) != nullptr) ++failures;
  frame.Paint(frame.At(kW / 2, kH / 2), {{0, 0, 1, 1}});
  const auto painted = frame.Read(frame.scene, kTarget, 8);
  frame.Composite(settings);
  if (frame.Read(frame.scene, kTarget, 8) != painted || frame.soft.snapshot(DXGI_FORMAT_UNKNOWN, &source) != nullptr) {
    std::printf("a frame without cleared layers was changed  <-- FAIL\n");
    ++failures;
  }
  // The debug views, and a new size, for the debug layer to look at.
  for (uint32_t view = 1; view <= 3; ++view) {
    settings.debug = view;
    frame.soft.Clear(gpu.cmd);
    frame.Composite(settings);
    gpu.Submit();
  }
  // Delay a complete blend across a resize. Submit a second recording first,
  // then poll more often than the old 32-present retirement rule allowed.
  vegfix::Recordings pool;
  auto first = pool.Begin(gpu.cmd);
  if (!first) return failures + 1;
  frame.soft.Clear(gpu.cmd, first.get());
  settings = {};
  settings.snapshot = true;
  settings.later = true;
  frame.Composite(settings, first.get());
  if (first->tables.empty() || !frame.soft.Finish(gpu.cmd, frame.scene, kTarget, first.get())) return failures + 1;
  std::weak_ptr<void> table = first->tables.front();
  ID3D12Resource* snapshot = frame.soft.snapshot(DXGI_FORMAT_UNKNOWN, &source, ff7r::gpu::TextureAccess::kAcquire);
  if (!snapshot || source != frame.scene) return failures + 1;
  first->Keep(frame.strand_draw.pipeline);
  gpu.cmd->SetPipelineState(frame.strand_draw.pipeline);
  frame.strand_draw.pipeline->Release();
  frame.strand_draw.pipeline = nullptr;
  first->Close(gpu.cmd);
  first.reset();
  if (!frame.soft.EnsureSize(kW / 2, kH)) ++failures;

  Gpu later(gpu.device);
  auto second = pool.Begin(later.cmd);
  if (!second) return failures + 1;
  std::weak_ptr<vegfix::Recording> newer = second;
  frame.soft.Clear(later.cmd, second.get());
  second->Close(later.cmd);
  second.reset();
  later.Submit();
  for (unsigned poll = 0; poll < 64; ++poll) pool.Collect();
  if (table.expired() || !newer.expired()) ++failures;
  gpu.Submit();
  pool.Collect();
  if (!table.expired() || snapshot->GetDesc().Width != kW) ++failures;
  snapshot->Release();
  std::printf("delayed blend across resize and reverse submission: %s\n", failures ? "check failures" : "passed");
  return failures;
}

// The clears' and the passes' own time (GPU timestamps): the medians of 41, `share` of the picture's height a head of
// hair three strands deep.
std::pair<double, double> Times(Gpu& gpu, int width, int height, float share, bool snapshot, bool later, bool keep,
                                bool noise = false) {
  constexpr uint32_t kRuns = 41;
  Frame frame(gpu, width, height, DXGI_FORMAT_R11G11B10_FLOAT);
  if (!frame.ok) return {-1, -1};
  ID3D12Resource* readback = CreateBuffer(gpu.device, 24, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_QUERY_HEAP_DESC desc = {};
  desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
  desc.Count = 3;
  ID3D12QueryHeap* queries = nullptr;
  gpu.device->CreateQueryHeap(&desc, IID_PPV_ARGS(&queries));
  constexpr LONG kBand = 5;         // rows
  std::vector<D3D12_RECT> kept[2];  // a disc by bands, every other one showing the wall
  const float radius = share * static_cast<float>(height) / 2;
  const LONG cx = width / 2, cy = height / 2, reach = std::min(static_cast<LONG>(radius), cy);
  for (LONG y = -reach; y + kBand <= reach; y += kBand) {
    const float dy = static_cast<float>(y);
    const LONG half = static_cast<LONG>(std::sqrt(std::max(radius * radius - dy * dy, 0.0f)));
    if (half > 0) kept[y / kBand & 1].push_back({cx - half, cy + y, cx + half, cy + y + kBand});
  }
  const std::vector<Strand> strands = {MakeStrand(188, 60, 0, 0, 0.0502f), MakeStrand(150, 140, 0, 0, 0.0501f),
                                       MakeStrand(120, 230, 0, 1, 0.05f)};
  const Color wall = {{0.25f, 0.25f, 0.25f, 1.0f}};
  SoftEdges::Settings settings;
  settings.snapshot = snapshot;
  settings.noise = noise;
  UINT64 frequency = 1;
  gpu.queue->GetTimestampFrequency(&frequency);
  settings.later = later;
  if (keep) {  // (the light of the frames before, of hair that stands still)
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
    settings.velocity = CreateScene(gpu.device, width, height, DXGI_FORMAT_R16G16_UNORM, &rtv);
    if (settings.velocity == nullptr) return {-1, -1};
    const float still[4] = {32767.0f / 65535.0f, 32767.0f / 65535.0f, 0, 0};
    gpu.cmd->ClearRenderTargetView(rtv, still, 0, nullptr);
    const auto readable = Transition(settings.velocity, kTarget, kRead);
    gpu.cmd->ResourceBarrier(1, &readable);
  }
  std::vector<double> clears, passes;
  for (uint32_t run = 0; run < kRuns; ++run) {
    gpu.cmd->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    frame.soft.Clear(gpu.cmd);
    gpu.cmd->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
    gpu.cmd->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback, 0);
    frame.Paint(Draw(strands, 0.01f, wall, 0.1f, 2.0f), kept[0], true);
    frame.Paint(Draw(strands, 0.01f, wall, 0.95f, 2.0f), kept[1], true);
    settings.present = run + 1;
    gpu.Submit();
    const auto took = [&] {
      void* mapped = nullptr;
      readback->Map(0, nullptr, &mapped);
      const auto* ticks = static_cast<const UINT64*>(mapped);
      const double ms = static_cast<double>(ticks[1] - ticks[0]) * 1e3 / static_cast<double>(frequency);
      readback->Unmap(0, nullptr);
      return ms;
    };
    clears.push_back(took());
    gpu.cmd->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
    frame.Composite(settings);
    frame.Finish();
    gpu.cmd->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
    gpu.cmd->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, readback, 0);
    gpu.Submit();
    passes.push_back(took());
  }
  const auto median = [](std::vector<double>& v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
  };
  return {median(clears), median(passes)};
}

int Time() {
  ID3D12Device* device = nullptr;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) return 1;
  Gpu gpu(device);
  for (const auto& [width, height] : {std::pair{1920, 1080}, std::pair{2560, 1440}, std::pair{3840, 2160}})
    for (const float share : {0.0f, 0.03f, 0.3f, 0.9f}) {
      const auto [clear, alone] = Times(gpu, width, height, share, false, false, false);
      const auto [again, both] = Times(gpu, width, height, share, true, false, false);
      const auto [once_more, finished] = Times(gpu, width, height, share, false, true, false);
      const auto [and_again, all] = Times(gpu, width, height, share, true, true, true);
      const double noisy = Times(gpu, width, height, share, true, true, true, true).second;
      std::printf(
          "%dx%d, hair over %2.0f%% of the height: clears %.3f ms, passes %.3f ms, with the colour before %.3f ms, "
          "finished later %.3f ms, all of it with the light kept %.3f ms, before ray-traced light %.3f ms\n",
          width, height, static_cast<double>(share) * 100, std::min({clear, again, once_more, and_again}), alone, both,
          finished, all, noisy);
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
    D3D12_MESSAGE_ID ours[] = {D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
                               D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE};
    D3D12_INFO_QUEUE_FILTER filter = {};
    filter.DenyList.NumIDs = 2;
    filter.DenyList.pIDList = ours;
    if (FAILED(info->AddStorageFilterEntries(&filter))) return 1;
  }

  Gpu gpu(device);
  int failures = CheckHalfStrand(gpu) + CheckKeptLight(gpu) + CheckNoise(gpu);
  for (const float smoke : {0.0f, 0.3f}) failures += CheckGlass(gpu, false, smoke) + CheckGlass(gpu, true, smoke);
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
