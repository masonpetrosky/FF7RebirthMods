// Stage 2 in game: our sun visibility written into the game's light attenuation texture at the sun's draw
// (docs/plan.md, "Stage 2 in game"). With no ReShade in it, so an offline test can drive it against fake game state.
// At the sun's draw (Kalm 14481) the texture holds the game's shadow projections and is in a shader resource state;
// the pass puts it in RENDER_TARGET, binds our own render target view of it, draws one full-screen triangle with
// sun_shadow.hlsl's SunVS/SunPS (write mask .x and .y: the game's .z and .w stay), puts the texture back in its state
// and then the game's state back, so that the game's draw runs exactly as it would have: its render targets and depth,
// graphics root signature and every root argument it set, pipeline and primitive topology. Viewports, scissors and
// descriptor heaps are not touched: the pass draws over the game's viewport and reads the scene depth and G-buffers
// through the game's own descriptors of that draw (one-descriptor tables into its table), so no heap changes.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>
#include <vector>

namespace ff7rt::sun {

// The game's graphics state at its draw, as far as our pass changes it.
struct GameState {
  struct RootArg {
    enum class Kind : uint8_t { kNone, kTable, kCbv, kSrv, kUav, kConstants };
    Kind kind = Kind::kNone;  // kNone: not set in this list (left undefined, as the game left it)
    uint64_t value = 0;       // the table's GPU handle or the view's GPU address
    std::vector<uint32_t> constants;
  };
  ID3D12RootSignature* root_signature = nullptr;
  std::vector<RootArg> args;  // per root parameter
  ID3D12PipelineState* pipeline = nullptr;
  D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;  // undefined: not set in this list
  uint32_t render_target_count = 0;
  D3D12_CPU_DESCRIPTOR_HANDLE render_targets[8] = {};
  D3D12_CPU_DESCRIPTOR_HANDLE depth_stencil = {};  // 0: none
};

// What the pass reads and writes.
struct Inputs {
  ID3D12Resource* attenuation = nullptr;          // the light attenuation texture
  D3D12_RESOURCE_STATES attenuation_state = {};   // its state at the draw (put back after the pass)
  // The scene depth's depth plane, G-buffer A and G-buffer B: descriptors in the game's bound heap.
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {}, gbuffer_a = {}, gbuffer_b = {};
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, light = 0;  // the game's View and DeferredLightUniforms of the draw
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;  // ours (alpha.hlsli), readable
  float normal_bias = 2.0f, normal_scale = 0.002f, light_bias = 1.0f, hair_bias = 8.0f;  // sun_shadow.hlsl
};

class Pass {
 public:
  bool Initialize(ID3D12Device* device, std::string* error);
  void Shutdown();
  // Records the pass and puts the game's state back. False (nothing recorded) when the texture's format has no
  // pipeline of ours.
  bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, const GameState& game, std::string* why);

 private:
  ID3D12PipelineState* PipelineFor(DXGI_FORMAT format, std::string* why);
  D3D12_CPU_DESCRIPTOR_HANDLE TargetFor(ID3D12Resource* texture, DXGI_FORMAT format);

  ID3D12Device* device_ = nullptr;
  ID3D12RootSignature* root_ = nullptr;
  std::vector<std::pair<DXGI_FORMAT, ID3D12PipelineState*>> pipelines_;
  ID3D12DescriptorHeap* targets_ = nullptr;  // our render target views (not shader visible)
  static constexpr uint32_t kTargets = 8;    // a ring: a view is made again when its texture changes
  struct Target {
    ID3D12Resource* texture = nullptr;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  } views_[kTargets];
  uint32_t next_view_ = 0;
  UINT target_increment_ = 0;
};

// The render target format of a texture format (typeless ones as the game views them: UNORM).
DXGI_FORMAT TargetFormat(DXGI_FORMAT format);

}  // namespace ff7rt::sun
