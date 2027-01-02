// Our full-screen passes into the game's textures at its light draws, with no ReShade in them, so an offline test can
// drive them against fake game state:
//   kSun (stage 2, docs/plan.md "Stage 2 in game"): our sun visibility into the light attenuation texture's .x and .y
//        at the sun's draw (Kalm 14481), sun_shadow.hlsl's SunVS/SunPS; write mask .x and .y (the game's .z and .w
//        stay);
//   kAo (stage 3, docs/plan.md "Stage 3"): our ray-traced AO, mapped by its strength and power, into the game's AO
//        texture (ScreenSpaceAOTexture, R8 in Kalm) at its first reader after the game's resolve wrote it (Kalm: the
//        first local light, 14287), ao.hlsl's AoPS with SunVS; write mask .x.
// At the draw the texture is in a shader resource state; the pass puts it in RENDER_TARGET, binds our own render target
// view of it, draws one full-screen triangle, puts the texture back in its state and then the game's state back, so
// that the game's draw runs exactly as it would have: its render targets and depth, graphics root signature and every
// root argument it set, pipeline and primitive topology (and its viewports and scissors when the pass set its own). The
// descriptor heaps are not touched: the pass reads the scene depth and G-buffers through the game's own descriptors of
// that draw (one-descriptor tables into its table), so no heap changes.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "lighting/hair_light.hpp"

namespace ff7rt::screen {

// AO only. It needs a short offset to retain the contact between shoes and ground.
// Longer GI and shadow rays keep their own geometric tolerances.
inline constexpr float kDefaultAoRadius = 90.0f;
inline constexpr float kDefaultAoBias = 0.10f;
inline constexpr float kDefaultAoScale = 0.00010f;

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
  // Its viewports and scissor rectangles: put back after a pass with a rectangle of its own (Inputs::own_rect).
  uint32_t viewport_count = 0, scissor_count = 0;
  D3D12_VIEWPORT viewports[16] = {};
  D3D12_RECT scissors[16] = {};
};

enum class Kind : uint8_t { kSun, kAo, kLocal, kLocalComposite };

// Arguments for the game's local-light draw executed into our scratch RT (RecordLocalUnshadowed).
struct DrawCall {
  bool indexed = true;
  uint32_t index_count = 0, instance_count = 1, first_index = 0;
  int32_t vertex_offset = 0;
  uint32_t first_instance = 0;
};

// What the pass reads and writes.
struct Inputs {
  Kind kind = Kind::kSun;
  ID3D12Resource* target = nullptr;         // kSun/kLocal: light attenuation texture; kAo: AO texture
  D3D12_RESOURCE_STATES target_state = {};  // its state at the draw (put back after the pass)
  // The scene depth's depth plane, G-buffer A and G-buffer B: descriptors in the game's bound heap.
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {}, gbuffer_a = {}, gbuffer_b = {};
  // kSun/kLocal/kLocalComposite: G-buffer D, hair's way out of the head, where the game's draw binds it (0: hair with
  // the light behind the head asks for its rays in vain).
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_d = {};
  // The game's View of the draw, and (kSun/kLocal/kLocalComposite) its DeferredLightUniforms (kAo: none needed, 0).
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, light = 0;
  D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;  // ours (alpha.hlsli), readable
  uint32_t alpha_limits[3] = {};  // their sizes (capture::Manager::AlphaLimits; build 3 (8))
  D3D12_GPU_VIRTUAL_ADDRESS leaf_positions = 0;
  uint32_t leaf_limit = 0;
  // kSun/kLocal/kLocalComposite: ray origin biases (cm).
  float normal_bias = 2.0f, normal_scale = 0.002f, light_bias = 1.0f;
  // Every kind: hair_light.hpp's HairWord, where a hair pixel's rays start and what hair lets past (kAo: that alone).
  float hair_bias = kHairStart, hair_lets = kHairLets;
  // kSun, the RR form ("Every effect as NVIDIA intends", docs/plan.md): each pixel's ray at a random point of the sun's
  // disc (its SourceRadius in the light's uniforms), white noise a pixel and `sun_frame`; else at its centre.
  bool shadow_pair = false;  // second independent area sample for the sun and shadowed lamps
  // Every kind, on what the game blurs before Ray Reconstruction (skin, eyes: surface_rays.hlsli, PassRaysOf): log2 of
  // how many times the other pixels' rays such a pixel takes (0-3), drawn as a net over the pixels; or as the others'
  // (tests).
  uint32_t skin_rays_shift = 0;
  bool skin_white = false;
  uint32_t pairs = 1;  // who takes two rays at least, opposite each other (surface_rays.hlsli, BodyRaysLog2)
  bool sun_disc = false;
  uint32_t sun_frame = 0;
  bool sun_scaled = false;  // the View has what the game scales its sun by: no rays where that leaves nothing
  // kSun: the sky's buffer (gi.hpp) with the level's shadow map in it (sun_map.hpp), in the COMMON state; null: none
  // for this light. `level_alone`, a test: that map's shade by itself.
  ID3D12Resource* level_map = nullptr;
  bool level_alone = false;
  // kLocal/kLocalComposite: RR soft area-light sampling (SourceRadius disc + SourceLength segment), frame for white
  // noise, and fixture clearance (cm stopped short of the light source point).
  bool local_soft = false;
  uint32_t local_frame = 0;
  float local_clearance = 0.0f;
  // The light (pre-exposed) of a lamp that is worth its rays in every frame; a pixel it brings less sends them as often
  // as that is a part of it (local_shadow.hlsl, GoesOut). 0: every pixel, every frame.
  float local_sure_light = 0.0f;
  // kAo: ao.hlsl's biases along the normal, radius, and its map: 1 - strength * (1 - ao), to the power; its rays a
  // pixel and the frame (the start of the rays' sequence: low 16 bits).
  float ao_normal_bias = kDefaultAoBias, ao_normal_scale = kDefaultAoScale, ao_radius = kDefaultAoRadius;
  float ao_strength = 1.0f, ao_power = 1.0f;
  uint32_t ao_rays = 2, ao_frame = 0;
  bool ao_white = false;  // the RR form: white noise a pixel and frame in place of the R2 sequence (ao.hlsl)
  // kAo while stage 5's probes light the picture (the probes' build 5): the radius ao_probe_spacing_factor times the
  // spacing of the probe cascades that serve each point (ao.hlsl's RadiusAt; their spacings and their reach, kDims / 2
  // - 2 cells each way, and each cascade's z shift, from src/indirect/probes.hpp's CascadesForAo); 0: ao_radius.
  float ao_probe_spacing_factor = 0.0f, ao_probe_spacings[3] = {}, ao_probe_reach[3] = {}, ao_probe_z_shift[3] = {};
  // kAo: the instances its rays meet (0: what casts, the add-on's; the tests' 0x02: the environment alone).
  uint32_t ao_trace_mask = 0;
  // A rectangle of its own (kAo: the game's resolve's viewport, scissored to it): our triangle covers what the resolve
  // wrote, whatever the reader's draw has set (a light's draw may scissor to the light); the game's viewports and
  // scissors (GameState) are put back after it. Otherwise the pass draws over the game's viewport and scissor.
  bool own_rect = false;
  D3D12_VIEWPORT viewport = {};
  // A narrower scissor rect alone (kLocal: the light's projected CullSphere box, keeping the game's full viewport so
  // SV_Position stays in RT pixel coordinates); restored from GameState when game.scissor_count > 0.
  bool own_scissor = false;
  D3D12_RECT scissor = {};
  // Stage 4 (section_albedo.hlsli): the sections' albedo sampled at one cell of the grid, `sample_cell`
  // (survey::kNoSampleCell: none), from G-buffer C (the game's sRGB view of it, a descriptor in its heap; when the draw
  // binds none, any of its descriptors, never read) through AlbedoRecords into `sections` (`section_slots` of them,
  // writable); both ours.
  D3D12_GPU_DESCRIPTOR_HANDLE gbuffer_c = {};
  // The sun and the lamps: hair's highlight as a strand's (hair_gleam.hlsli). Off where the light is the game's look.
  bool hair_gleam = false;
  D3D12_GPU_VIRTUAL_ADDRESS albedo_records = 0, sections = 0;
  uint32_t sample_cell = 0xFFFFFFFFu, section_slots = 0;
  // Whether our scene fits the view (scene_fit.hpp's buffer, in UNORDERED_ACCESS or COMMON; a word of 0 at its start
  // when it fits, as a zeroed buffer of the tests' says): where not, the pass discards and the game's texture stays.
  D3D12_GPU_VIRTUAL_ADDRESS fit = 0;

  // Ours from the scene at the light draw (capture::Manager::SceneView, which AtLightDraw fills): its TLAS, the alpha
  // test's buffers and limits, the albedo records, the sections' slots and the cell this pass samples.
  template <class SceneView>
  void TakeScene(const SceneView& s) {
    tlas = s.tlas;
    records = s.records;
    uv_soup = s.uv_soup;
    leaf_positions = s.soup;
    leaf_limit = s.environment_instances;
    masks = s.masks;
    for (int i = 0; i < 3; ++i) alpha_limits[i] = s.alpha_limits[i];
    albedo_records = s.albedo_records;
    sections = s.sections;
    section_slots = s.section_slots;
    sample_cell = s.sample_cell;
  }
};

// The shaders' constants (b0 space99): sun_shadow.hlsl's eight, or ao.hlsl's ten, then the sampling's two ([10] the
// cell, [11] the slots); [4] (out_pitch, the compute forms' only) is 0; then ao.hlsl's probe cascades ([12] the spacing
// factor, [13-15] the spacings, [16-18] the reach, [19] the trace mask, [20-22] the cascades' z shifts). The offline
// test's compute forms take the same with their pitch in [4].
constexpr uint32_t kConstants = 23;
void PackConstants(const Inputs& in, uint32_t constants[kConstants]);
// Restores the game's graphics state (RTVs/DSV, graphics root signature + args, pipeline, topology, and optional
// viewports/scissors) after a pass recorded at a light draw.
void RestoreGame(ID3D12GraphicsCommandList* list, const GameState& game, bool restore_viewports = false,
                 bool restore_scissors = false);

// Materials sampled from the bound heap. AtCompositeDirect reads OutTextureColor and GBufferB/C. At SampleGI
// a new shot needs only depth, GBufferB/C, the scene, the fit verdict and the environment records.
struct EmissiveUavInputs {
  D3D12_GPU_DESCRIPTOR_HANDLE depth = {}, gbuffer_b = {}, gbuffer_c = {}, scene_color = {};
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, tlas = 0, records = 0, uv_soup = 0, masks = 0;
  D3D12_GPU_VIRTUAL_ADDRESS albedo_records = 0, sections = 0, fit = 0;
  uint32_t alpha_limits[3] = {};
  uint32_t section_slots = 0;
  uint32_t width = 0, height = 0;
  float inv_pre_exposure = 0.0f;
  uint32_t emissive_cell = 0xFFFFFFFFu;
  uint32_t albedo_subcell = 0;
  bool sample_emissive = true;
  bool sample_albedo = true;
};

class Pass {
 public:
  bool Initialize(ID3D12Device* device, std::string* error);
  void Shutdown();
  // Records the pass and puts the game's state back. False (nothing recorded) when the texture's format has no
  // pipeline of ours.
  bool Record(ID3D12GraphicsCommandList* list, const Inputs& in, const GameState& game, std::string* why);
  // Samples pre-lamp SceneColor (base-pass emissive only) on a 4x4 grid into SectionAlbedo (+48..+63) using the game's
  // already-bound descriptor heap (in.depth) and a placed-footprint copy of `scene_color` (no SetDescriptorHeaps call).
  // Leaves `scene_color` in `scene_color_state`. Caller restores compute state if needed. `also`: another pass that
  // reads the copy, recorded while it is readable (its rows `pitch` bytes apart, a half4 a pixel).
  using ReadsRows =
      std::function<void(D3D12_GPU_VIRTUAL_ADDRESS rows, uint32_t pitch, uint32_t width, uint32_t height)>;
  bool RecordEmissive(ID3D12GraphicsCommandList* list, const Inputs& in, ID3D12Resource* scene_color,
                      D3D12_RESOURCE_STATES scene_color_state, float inv_pre_exposure, uint32_t emissive_cell,
                      const ReadsRows& also = {});
  // At a cut, sample only visible environment colours before GI reads their records. The caller gives the records
  // in UNORDERED_ACCESS and transitions them back for reading. No SceneColor or section buffers are needed.
  bool RecordEnvironmentAtCut(ID3D12GraphicsCommandList* list, const EmissiveUavInputs& in);
  // Zero-copy PathTraced variant run at AtCompositeDirect right before DirectLightPT: reads OutTextureColor UAV and
  // GBufferB/C directly from the bound heap (no CopyTextureRegion, no SceneColor barriers). Caller transitions
  // SectionAlbedo into/out of UNORDERED_ACCESS and restores compute state after.
  bool RecordEmissiveUav(ID3D12GraphicsCommandList* list, const EmissiveUavInputs& in);
  // Preserve the angular emission while the game still has its descriptor bound.
  void RecordLampPattern(ID3D12GraphicsCommandList* list, const GameState& game, D3D12_GPU_DESCRIPTOR_HANDLE source,
                         D3D12_GPU_VIRTUAL_ADDRESS target, const float axis[3], const float tangent[3], uint32_t key);

  // Tier 2 local-light shadows (unshadowed local lights): redirects the game's `draw` to a scratch R16G16B16A16_FLOAT
  // RT (cleared over `box`), sub-rect copies `box` into a linear root-SRV buffer (no SetDescriptorHeaps), runs
  // LocalCompositePS additively onto `scene_color` (game RTV0, discarding empty/shadowed pixels), and puts the game's
  // full graphics state back. False when preconditions fail (nothing recorded; caller lets the game draw normally).
  bool RecordLocalUnshadowed(ID3D12GraphicsCommandList* list, const Inputs& in, const GameState& game,
                             ID3D12Resource* scene_color, const D3D12_RECT& box, const DrawCall& draw,
                             std::string* why);

 private:
  bool RecordMaterials(ID3D12GraphicsCommandList* list, const EmissiveUavInputs& in, bool at_cut);
  ID3D12PipelineState* PipelineFor(Kind kind, DXGI_FORMAT format, std::string* why);
  D3D12_CPU_DESCRIPTOR_HANDLE TargetFor(ID3D12Resource* texture, DXGI_FORMAT format);
  ID3D12Resource* EmissiveRowsFor(uint64_t bytes);
  ID3D12Resource* LocalRtFor(uint32_t width, uint32_t height, DXGI_FORMAT format);
  ID3D12Resource* LocalRowsFor(uint64_t bytes);

  ID3D12Device* device_ = nullptr;
  ID3D12RootSignature* root_ = nullptr;
  ID3D12RootSignature* pattern_root_ = nullptr;
  ID3D12PipelineState* pattern_pso_ = nullptr;
  ID3D12RootSignature* emissive_root_ = nullptr;
  ID3D12PipelineState* emissive_pso_ = nullptr;
  ID3D12RootSignature* emissive_uav_root_ = nullptr;
  ID3D12PipelineState* emissive_uav_pso_ = nullptr;
  ID3D12PipelineState* arrival_pso_ = nullptr;
  ID3D12PipelineState* arrival_means_ = nullptr;
  ID3D12Resource* emissive_rows_ = nullptr;
  uint64_t emissive_rows_bytes_ = 0;
  std::vector<ID3D12Resource*> old_emissive_rows_;
  ID3D12Resource* local_rt_ = nullptr;
  uint32_t local_rt_width_ = 0, local_rt_height_ = 0;
  DXGI_FORMAT local_rt_format_ = DXGI_FORMAT_UNKNOWN;
  std::vector<ID3D12Resource*> old_local_rts_;
  ID3D12Resource* local_rows_ = nullptr;
  uint64_t local_rows_bytes_ = 0;
  std::vector<ID3D12Resource*> old_local_rows_;
  struct Pipeline {
    Kind kind;
    DXGI_FORMAT format;
    ID3D12PipelineState* pso;  // null: none could be made (not tried again)
  };
  std::vector<Pipeline> pipelines_;
  ID3D12DescriptorHeap* targets_ = nullptr;  // our render target views (not shader visible), a ring
  static constexpr uint32_t kTargets = 64;
  uint32_t next_view_ = 0;
  UINT target_increment_ = 0;
};

// The render target format of a texture format (typeless ones as the game views them: UNORM).
DXGI_FORMAT TargetFormat(DXGI_FORMAT format);

}  // namespace ff7rt::screen
