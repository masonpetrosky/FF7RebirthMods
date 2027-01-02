// Pipeline classification and per-command-list bindings. Only the recording callbacks need these definitions.
// SPDX-License-Identifier: MIT
#pragma once
#include "addon/addon_state.hpp"
#include "common/root_buffer.hpp"

namespace ff7rt::addon {

// The character and GPU scene draws' kinds and layouts (Draw, DrawLayout) are draw_pipelines.hpp's.
using ff7rt::Draw;
using ff7rt::DrawLayout;

// Where our passes read the game's bindings at a light draw: its pixel shader's scene depth, G-buffers A and B, View
// and (the sun's) DeferredLightUniforms; and G-buffer C when it binds it (stage 4: the sections' albedo sampled there).
// 0xFF: not bound by that shader.
struct LightLayout {
  ff7r::Binding depth{0xFF, 0}, gbuffer_a{0xFF, 0}, gbuffer_b{0xFF, 0}, view{0xFF, 0}, light{0xFF, 0};
  ff7r::Binding gbuffer_c{0xFF, 0}, gbuffer_d{0xFF, 0}, gbuffer_e{0xFF, 0}, ao{0xFF, 0}, thin_film{0xFF, 0};
  bool has_direct_inputs() const {
    return depth.reg != 0xFF && gbuffer_a.reg != 0xFF && gbuffer_b.reg != 0xFF && gbuffer_c.reg != 0xFF &&
           gbuffer_d.reg != 0xFF && gbuffer_e.reg != 0xFF && ao.reg != 0xFF && thin_film.reg != 0xFF;
  }
};

// Which of the game's blurs before its upscaler a pipeline starts (blur_guide.hpp).
enum class Blur : uint8_t { none, depth_of_field, motion };

struct PipelineInfo {
  std::array<uint64_t, 2> mesh_digest{};
  uint32_t uv_sets = 0;  // verified half2 entries per vertex for this mesh shader
  ff7rt::PassKind pass = ff7rt::PassKind::kNone;
  Draw draw = Draw::none;
  uint64_t material = 0;      // a draw's pixel shader, the first half of its digest (the check's notes name it)
  bool meshlet_prop = false;  // opaque LocalVF prepass
  bool shadow_depth = false;  // a shadow depth pass's vertex shader (binds ShadowDepthPass)
  bool albedo = false;        // a base pass whose pixel shader binds the materials (stage 4: kAlbedo)
  // A shadow mesh pass (kShadowMesh): the register of its MassiveEnvironmentCullingGroups, and whether it binds the
  // texture coordinates.
  uint32_t groups_register = 2;
  bool texcoords = true;
  bool sun_projection = false;  // projects the sun's shadow maps into the light attenuation texture's .x and .y
  // One of its passes is that of the map of the whole level (sun_map.hpp): what it binds. The others are the cascades':
  // where their $Globals is, when it says how deep in the view they fade out (sun_map::kFadeFromAt).
  ff7rt::sun_map::Bindings level_shadow;
  ff7r::Binding cascade_globals{0xFF, 0};
  bool local_projection = false;  // projects a local light's shadow map into the light attenuation texture's .z and .w
  bool sun_light = false;         // the sun's light draw: a full-screen rectangle with the deferred light pixel shader
  bool sun_scaled = false;        // and its View holds what the game scales the sun by (sun_scale.hlsli)
  bool judge_layout = false;      // `lighting` has the scene depth and the View of one of these draws (JudgeForLights)
  // Stage 3: the game's AO resolve (ResolvePS: NakedTexture and BlurredTexture -> RT0 the AO texture), and a reader of
  // the AO texture (a pixel shader with ScreenSpaceAOTexture, a compute shader with AmbientOcclusionTexture), whose
  // `lighting` is known (ao_layout: its scene depth, G-buffers and View) when our pass can run at its draw.
  bool ao_resolve = false, ao_reader = false, ao_layout = false;
  // The game's AO main draw (8760's 30935: HistoryTexture and CHZBTexture -> NakedTexture) and what may be one of the
  // blurs between it and the resolve (a rectangle reading SourceTexture), for skip_ao (taken only between the two).
  bool ao_main = false, ao_blur = false;
  DrawLayout layout;
  LightLayout lighting;  // the sun's light draw's, or an AO reader's
  // Stage 5: the game's ambient composite (composite::IsComposite) and our clone of its pipeline with its shader
  // patched (0: none, refused or Gi off), bound in its place while ours is on; SampleGI, which writes
  // EnvironmentIrradianceB, and the register of B's UAV in it, through which our pass writes B.
  bool composite = false;
  ff7r::Binding composite_out{0xFF, 0};  // OutTextureColor UAV (stage 7: direct_light writes SceneColor directly)
  LightLayout composite_direct;  // Composite's own Depth/GBufferA-E/AO/ThinFilm SRVs (same heap as OutTextureColor)
  uint64_t clone = 0;            // Mode::kProbes: DDGI probes alone (keeps composite AO)
  uint64_t clone_ours = 0;       // Mode::kOurs: PathIndirect / RR-form per-pixel indirect (occlusion already traced)
  // Stage 6: each clone patched for the specular path too (composite_patch.hpp: SSR's alpha above 1.5 ours, taken
  // whole).
  bool clone_reflects = false, clone_ours_reflects = false;
  // The game's SSR draw (ScreenSpaceReflectionsPS: SSRParams, HZBUvFactorAndInvFactor, HZB and SceneColor): its render
  // target is the ScreenSpaceReflectionsTexture the composite reads; its pixel shader's scene depth, G-buffers A and B
  // and motion vectors (GBufferVelocityTexture), which our reflections' passes at the composite read ("Reflections in
  // motion", C), when it declares them all.
  bool ssr = false, ssr_inputs = false;
  ff7r::Binding ssr_depth{0xFF, 0}, ssr_gbuffer_a{0xFF, 0}, ssr_gbuffer_b{0xFF, 0}, ssr_velocity{0xFF, 0};
  bool sample_gi = false;
  ff7r::Binding gi_b{0xFF, 0};
  uint32_t gi_group[2] = {0, 0};  // SampleGI's thread group size, x and y: our pass covers the pixels its groups do
  // Step 2a, our first light at SampleGI's dispatch: SampleGI's scene depth, G-buffers A and B and View, and whether
  // its View has what our light reads (view_layout.h, with PreExposure).
  ff7r::Binding gi_depth{0xFF, 0}, gi_gbuffer_a{0xFF, 0}, gi_gbuffer_b{0xFF, 0}, gi_view{0xFF, 0};
  ff7r::Binding gi_gbuffer_d{0xFF, 0};  // for hair, which does without if it is not there
  bool gi_light = false;
  // The game's pass that adds its mist up along the view, whose volumes our mirrors' mist is taken from (mist.hpp).
  bool mist = false;
  ff7rt::mist::Bindings mist_at;
  bool gi_view_clip = false;  // its View holds View_TranslatedWorldToClip at +0 (the lamps' frustum)
  // SampleGI's View, or a light draw's (lighting), holds View_CameraCut where view_layout.h has it (FramesSinceCut).
  bool view_cut = false;
  // Stage 5's lamps (docs/plan.md, "Lamps"): a local light's draw (game_passes.hpp, MatchesLocalLight), the register
  // of its DeferredLightUniforms, and whether its pixel shader bindings (Depth, GBufferA/B, View,
  // DeferredLightUniforms) are known for our local-light shadow passes (lighting).
  bool local_light = false;
  bool local_layout = false;
  ff7r::Binding light_uniforms{0xFF, 0};
  ff7r::Binding lamp_pattern{0xFF, 0};
  // Ray-traced water reflections (TranslucentBasePass inline HZB SSR): G-buffer clone + reflect clone + cloned RS.
  bool water = false;
  uint32_t water_pending = 0;  // serial while the two pipeline clones are being built
  uint64_t water_gbuf_pso = 0;
  uint64_t water_reflect_pso = 0;
  uint64_t water_reflect_layout = 0;
  uint32_t water_reflect_param = 0;
  // The game's subsurface pass's recombine draw (8760: 36259; sss_guide.hpp): its pixel shader's scene colour before
  // the pass (SubsurfaceInput0) and G-buffers B and C, which our pass reads right after the draw.
  bool subsurface = false;
  ff7r::Binding subsurface_before{0xFF, 0}, subsurface_gbuffer_b{0xFF, 0}, subsurface_gbuffer_c{0xFF, 0};
  // The game's initial expansion of the low resolution glare picture, before its reduction chain.
  ff7r::Binding glare_globals{0xFF, 0};
  // The first pass of one of the game's blurs before its upscaler (blur_guide.hpp), and the colour it reads: a
  // cutscene's depth of field (20426: the dispatch 8124) or the motion blur (its two draws 8225 and 8232).
  // The motion blur's other textures and its constants: what motion_blur.hpp makes it of again.
  Blur blur = Blur::none;
  ff7r::Binding blur_reads{0xFF, 0}, blur_flat{0xFF, 0}, blur_tile{0xFF, 0}, blur_globals{0xFF, 0};
};

const PipelineRegistry<PipelineInfo>& Pipelines();

using RootBuffer = ff7r::RootBuffer;
struct Bound {
  pipeline_layout layout = {0};
  std::vector<descriptor_table> tables;
  std::vector<RootBuffer> buffers;
  std::vector<std::vector<uint32_t>> constants;

  void Use(pipeline_layout l) {
    if (layout == l) return;
    layout = l;
    tables.clear();
    buffers.clear();
    constants.clear();
  }
  // At a list's reset: nothing bound, the vectors' storage kept (session 25: made anew at every reset, they were
  // regrown on the RHI thread every frame).
  void Reset() {
    layout = {0};
    tables.clear();
    buffers.clear();
    constants.clear();
  }
};

struct __declspec(uuid("3f8c2b6e-91d4-4a7e-b5c0-6e2d8a4f1c97")) CommandListData {
  mesh_views::Recording transfers;
  bool usable = false;  // a direct or compute list (not a bundle or copy list)
  bool live = false;    // g_ours_live at the list's creation or reset: ours follow and record in it
  PipelineInfo current;
  bool current_known = false;
  uint64_t current_pipeline = 0;
  PipelineRegistry<PipelineInfo>::Cache pipeline_cache;
  // Per-list descriptor heap GPU-handle range cache (avoids ReShade's locked get_descriptor_heap_offset per draw).
  struct HeapRange {
    ID3D12DescriptorHeap* heap = nullptr;
    uint64_t start = 0, end = 0;
  };
  HeapRange heap_cache[4] = {};
  uint32_t heap_cache_count = 0;
  // Per-list upload buffer readability cache for ReadUploaded (NoteLamp / ViewIdentityOf).
  struct UploadCacheEntry {
    ID3D12Resource* resource = nullptr;
    uint64_t width = 0;
    bool readable = false;
  };
  UploadCacheEntry upload_cache[4] = {};
  uint32_t upload_cache_count = 0;
  // The batch of the list's last culling dispatch: its index and the groups it holds (0: not known). The LOD and
  // meshlet passes after it work on the same.
  uint32_t batch_index = 0, batch_held = 0;
  // Per-list resolved draw-binding cache keyed by (pipeline, layout) (avoids layout scans per draw).
  struct DrawBindCache {
    uint64_t pipeline = 0, layout = 0;
    ff7r::Layouts::Slot srv = {}, mask = {}, strands = {}, strands_where = {}, uvs = {};
    uint32_t view_param = 0xFFFFFFFFu, primitive_param = 0xFFFFFFFFu, factory_param = 0xFFFFFFFFu;
    bool has_srv = false, has_mask = false, has_strands = false, has_strands_where = false, has_uvs = false;
  };
  DrawBindCache draw_bind_cache[8] = {};
  uint32_t draw_bind_next = 0;
  uint64_t lamp_bind_pipeline = 0, lamp_bind_layout = 0;
  uint32_t lamp_bind_param = 0xFFFFFFFFu;
  Bound graphics;
  Bound compute;
  uint64_t dsv = 0;             // the depth-stencil view bound for drawing
  uint32_t render_targets = 0;  // bound for drawing (the base pass binds the G-buffer: seven)
  uint32_t rtv_count = 0;       // the render target views as bound (CPU descriptor handles), for our passes
  uint64_t rtvs[8] = {};
  bool in_render_pass = false;
  D3D12_PRIMITIVE_TOPOLOGY topology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;  // as set in this list
  // The viewports and scissor rectangles as set in this list (counts 0: not set), for our AO pass to put back.
  uint32_t viewport_count = 0, scissor_count = 0;
  D3D12_VIEWPORT viewports[16] = {};
  D3D12_RECT scissors[16] = {};
  // The light attenuation texture: the render target of the sun's and local lights' shadow projections in this list,
  // its state followed through the list's barriers from there. `local_attenuation_pending` is set by a local shadow
  // projection (mask 0xC, or mask 0x3 after the sun's draw) and consumed by the immediately following local-light draw.
  ID3D12Resource* attenuation = nullptr;
  D3D12_RESOURCE_STATES attenuation_state = D3D12_RESOURCE_STATE_COMMON;
  bool local_attenuation_pending = false;
  bool sun_drawn_in_list = false;
  bool sun_noted_in_list = false;
  SunLight list_sun;
  // The AO texture: RT0 of the game's AO resolve in this list, its state followed through the list's barriers from
  // there, and the resolve's viewport (what it wrote); pending until the first reader after the resolve (our AO pass
  // runs there once).
  ID3D12Resource* ao = nullptr;
  D3D12_RESOURCE_STATES ao_state = D3D12_RESOURCE_STATE_COMMON;
  D3D12_VIEWPORT ao_viewport = {};
  bool ao_pending = false;
  bool ao_chain_skipped = false;  // skip_ao: the game's AO main draw under the predicate in this list, its blurs and
                                  // resolve next
  // skip_shadows 2 and 3: the depth target last asked about, and whose it is (1 the sun's atlas, 2 a lamp's map).
  uint64_t shadow_dsv = 0;
  uint8_t shadow_dsv_kind = 0;
  // The last View constant buffer read in this list (a base pass dispatch's, a character's or prop's, the sun's) and
  // the frame and view it belongs to (ViewIdentityOf: read once per address).
  uint64_t view_address = 0, view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
  float view_pre_exposure = 0;  // its View_PreExposure (0 when not read)
  float view_camera[3] = {};    // its camera's world point (View_TranslatedWorldCameraOrigin - View_PreViewTranslation)
  uint32_t view_size[2] = {};   // its rect (0 when not read)
  float view_clip[16] = {};     // View_TranslatedWorldToClip (row-major, for CullSphere scissor projection)
  float view_pre_translation[3] = {};
  bool view_clip_valid = false;
  // The view and frame whose scene's fit this list judged last (scene_fit.hpp): once per view and frame in a list,
  // before the first of our passes that lights it.
  bool fit_recorded = false;
  uint64_t fit_view_key = 0;
  uint32_t fit_frame = 0xFFFFFFFFu;
  // The same of its body marks (scene_fit.hpp, RecordMarks).
  uint64_t marks_view_key = 0;
  uint32_t marks_frame = 0xFFFFFFFFu;
  // The game's base colour as a light's draw of that view and frame had it bound (NoteColour).
  D3D12_GPU_DESCRIPTOR_HANDLE colour = {};
  uint64_t colour_view_key = 0;
  uint32_t colour_frame = 0xFFFFFFFFu;
  struct VertexBuffer {
    uint64_t buffer = 0, offset = 0;
    uint32_t stride = 0;
    uint64_t gpu_va = 0, buffer_size = 0;
    bool resolved = false;
  };
  VertexBuffer vertex_buffers[16];
  VertexBuffer index_buffer;  // stride: the index size
  ff7rt::capture::ListWork work;
  ff7rt::capture::Submission pending;
  // The lamps this list's local light draws drew (their uniforms read at the draws), taken at its SampleGI.
  std::vector<ff7rt::lamps::Lamp> drawn_lamps;
  // Stage 6: the SSR texture (RT0 of the game's SSR draw in this list, its state followed through the list's barriers
  // from there), and our reflections' rays recorded at this list's SampleGI with their inputs, for the composite.
  ID3D12Resource* ssr_texture = nullptr;
  D3D12_RESOURCE_STATES ssr_state = D3D12_RESOURCE_STATE_COMMON;
  // The SSR draw's descriptors of the scene depth, G-buffers A and B and the motion vectors (0: not found).
  D3D12_GPU_DESCRIPTOR_HANDLE ssr_depth{}, ssr_gbuffer_a{}, ssr_gbuffer_b{}, ssr_velocity{};
  bool reflections_pending = false;
  bool reflections_skip_rays = false;  // The joint indirect pass already wrote reflections::Buffer() at SampleGI
  ff7rt::gi::LightInputs reflections_in;
  ff7rt::reflections::Settings reflections_settings;
  // Stage 7 item 3 (PathTraced): whether we skipped light draws under ReplaceWhereFits, and pending direct_light pass
  // inputs for AtComposite (reads G-buffer/AO/ThinFilm/OutTextureColor directly from Composite's own bound heap).
  ff7rt::capture::Manager::Upload probe_bank;
  bool ReserveProbes() {
    if (!probe_bank.generation) probe_bank = g_manager.ReserveUpload(&work, ff7rt::probes::kUploadViews);
    return probe_bank.generation != 0;
  }
  ff7rt::probes::ViewBindings probe_bindings;
  ff7rt::direct_light::Ticket direct_ticket;
  uint32_t direct_bank = UINT32_MAX;
  void ClearDirectView() {
    direct_bank = UINT32_MAX;
    direct_ticket.reset();
    direct_skipped_lights = direct_has_sun = direct_pending = direct_view_asked = direct_judge_asked = direct_judged =
        false;
  }
  Microsoft::WRL::ComPtr<ID3D12Resource> reflection_source;
  bool direct_skipped_lights = false;
  // Whether they are ours in this view (its size, or none), asked at the first of them and kept for the rest: a present
  // between two of them moves the clock.
  bool direct_view_asked = false;
  lighting::DirectView direct_view;
  uint32_t direct_lights = 0;  // which of them (DirectLights)
  // Our scene judged against the view before the first of them (JudgeForLights): asked, and done.
  bool direct_judge_asked = false, direct_judged = false;
  bool direct_pending = false;
  bool direct_sized = false;
  bool material_pending = false;  // learn surface colours even with sun and AO disabled
  bool direct_has_sun = false;
  float direct_sun_rows[28] = {};
  bool direct_sun_scaled = false;  // PipelineInfo::sun_scaled of its draw
  ff7rt::gi::LightInputs direct_in;
  D3D12_GPU_VIRTUAL_ADDRESS direct_remap = 0;
  uint32_t direct_prev_lamps = 0;
  uint32_t direct_frame = 0;
  bool direct_cut = false;  // NewShot() at that frame's SampleGI
};
inline thread_local WaterIndirect<command_list> t_water_indirect;

inline CommandListData* DataOf(command_list* cmd_list) {
  return ff7r::OwnData<CommandListData>::Of(cmd_list);
}

D3D12_GPU_VIRTUAL_ADDRESS Address(const buffer_range& range);
bool CanRestore(const ff7r::Layouts& layouts, const Bound& bound, std::string* why, const char* stage = "compute");
bool CanRestoreSet(const Bound& bound, std::string* why);
void RestoreCompute(ID3D12GraphicsCommandList* list, const Bound& bound);
void RestoreGraphics(ID3D12GraphicsCommandList* list, const Bound& bound, ID3D12RootSignature* override_root = nullptr);
ID3D12DescriptorHeap* HeapOf(device* dev, uint64_t gpu_handle);
ID3D12DescriptorHeap* HeapOfCached(device* dev, CommandListData& data, uint64_t gpu_handle);
bool MakeBindings(device* dev, const ff7r::Layouts& layouts, const Bound& bound, ff7rt::PassKind kind,
                  shader_stage stage, ff7rt::survey::GameBindings* game, ID3D12DescriptorHeap** heap, std::string* why,
                  uint32_t groups_register = 2);

}  // namespace ff7rt::addon
