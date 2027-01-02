// Environment, character, prop, and TLAS scene capture manager (no ReShade dependency; usable by offline tests).
// Tracks game culling/base/shadow/masked dispatches, builds per-prefab BLASes and per-view TLASes, captures material
// masks and albedo, and times GPU/CPU passes. Thread-safe across command-list recording threads.
// Implementation internals live in capture_internal.hpp (Manager::Impl) and capture_*.cpp.
// SPDX-License-Identifier: MIT

#pragma once
#include <d3d12.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "capture/scene_memory.hpp"
#include "capture/survey.hpp"
#include "geometry/draws.hpp"
#include "geometry/mesh_views.hpp"

namespace ff7rt::capture {

struct Settings {
  bool owned_uv = false;                          // InspectMeshViews=2, close-time typed control
  mesh_views::Registry* inspect_views = nullptr;  // session-only, outlives this manager's use of the device
  mesh_views::Registry* wind_views = nullptr;     // InspectMeshViews=4, CPU metadata only, normal decode
  bool wind_probe = false;                        // InspectMeshViews=5, diagnostic only
  bool wind_cache = false;                        // InspectMeshViews=7, verify and stage the wall palm clip
  bool wind_map = false;                          // InspectMeshViews=8, retain the matching triangle indices too
  bool wind_pose = false;                         // InspectMeshViews=9 to 12, animate the Costa palm
  bool wind_shared = false;                       // InspectMeshViews=11 and 12, share four poses among its placements
  bool wind_refit = false;                        // InspectMeshViews=12, update an already built set in place
  uint32_t copies_mb = 256, work_mb = 256, soup_mb = 512, blas_mb = 768, scratch_mb = 256;
  // Frames between surveys of every dispatch: they find the groups that come into view (to build, with their masks
  // and albedo) and those the shadow passes alone draw (off screen, casting into it). Every 60 frames until session
  // 112, a place first seen stood up to a second missing from our scene and then in the neutral grey (albedo.hlsli),
  // brighter than most of the game's materials: its light too bright for a second or two (docs/plan.md, "Light that
  // comes back with the view").
  uint32_t survey_every = 5;
  uint32_t max_instances = 1u << 18;
  uint32_t check_step = 4;  // depth check pixel stride in x and y
  bool native_vegetation = false;
  bool grass_lod = true;
  bool foliage_wind = false;
  bool vegetation_image = false;  // paired hit distances and hard sun visibility, in place of the normal image
  bool check_image = false;       // read depth-check distances back for an image
  bool caster_image = false;      // replace the distance dump with sunlight blocker origins
  // A group whose resident mips changed is rebuilt at most every rebuild_frames, max_rebuilding groups at a time. A
  // cut that is only coarser than the one in use (the game streamed mips out: the group out of view, or its residents
  // wavering at rest) is left until it has stood coarsen_frames, or memory runs short, and the base pass draws the
  // group: the finer meshes are there when the view comes back (0: taken at once). Until session 110 every cut was
  // taken, 300 frames apart and 2 at a time: a wall looked at again stood in its coarse cut for 3 s.
  uint32_t rebuild_frames = 20, max_rebuilding = 8, coarsen_frames = 1800;
  uint32_t stuck_frames = 300;
  uint32_t keep_unseen_frames = 18000, keep_free_percent = 12;
  uint32_t blas_builds_per_frame = 64, blas_triangles_per_frame = 1u << 19;
  uint32_t blas_builds_on_cut = 0;  // optional higher count for new shapes only
  bool compact = true;         // the environment's BLASes copied into the room they take once built (RecordCompaction)
  uint32_t mask_slots = 2048;  // 32 KB mask slots (survey::kMaskSlotBytes)
  uint32_t albedo_tiles = 4096;      // 16 KB environment albedo tiles (survey::kAlbedoTileBytes)
  uint32_t albedo_sections = 16384;  // 32 B character/prop section slots (survey::kSectionBytes)
  bool pause_when_off = false;       // pause surveys between lighting sessions, except for explicit checks
  bool frame_scene = true;           // keep characters/props and build per-view TLAS every frame
  uint32_t character_rebuild_frames = 64;
  bool spike_checks = true;  // start a depth check on a sun-pass timing spike (disabled in offline tests)
  uint32_t break_soup = 0;   // offline tests: no free piece of the soup longer than so many triangles (0: unbroken)
};

// Hash identifying a frame's view from View_StateFrameIndex + View_PreViewTranslation (0 = unread).
inline uint64_t ViewKey(uint32_t frame_index, const float pre_view_translation[3]) {
  // A stationary camera can move a few float steps on X while Y and Z stay fixed.
  // Keep X and the frame index in separate halves before mixing. Their low bits
  // used to cancel, gathering several frames of skinned geometry into one TLAS.
  uint64_t h = 0x9E3779B97F4A7C15ull ^ (uint64_t{frame_index} << 32);
  for (int i = 0; i < 3; ++i) {
    uint32_t bits = 0;
    static_assert(sizeof(float) == 4);
    memcpy(&bits, &pre_view_translation[i], 4);
    h = (h ^ bits) * 0x100000001B3ull;
    h ^= h >> 29;
  }
  // Keep the frame's low byte independent of all translation bits. Views within
  // the eight-present draw history must stay distinct, even across index wrap.
  h = (h & ~uint64_t{255}) | (frame_index & 255u);
  return h != 0 ? h : 256;
}

struct DepthInfo {
  ID3D12Resource* depth = nullptr;
  DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, globals = 0;  // View (b1) and $Globals (b0)
  uint64_t view_key = 0;                            // 0 = unread
  uint32_t view_frame = 0xFFFFFFFFu;
  // $Globals' MassiveEnvironmentOrigin read on the CPU as the dispatch is recorded (origin_read), for the scenes: the
  // game's buffer is single-frame memory, written over once the game stops drawing the world (a Queen's Blood match).
  float origin[3] = {};
  bool origin_read = false;
};

struct DrawRecord {
  bool skinned = false;
  draws::Geometry geometry;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, primitive = 0;
  uint64_t view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
  D3D12_GPU_VIRTUAL_ADDRESS ids = 0;
  uint32_t id_stride = 4, id_bytes = 0, instance_count = 1;
  D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
  ID3D12DescriptorHeap* heap = nullptr;
  bool casts = true;    // drawn in the game's shadow maps
  bool shadow = false;  // recorded from a shadow depth pass
  bool masked = false;
  bool may_mask = false;  // its pixel shader cuts it out by a mask (`masked`: whose descriptors were found)
  // What a masked character's section is, by the shading model its base pass draws it with (DrawLayout::model): its
  // hair, or something else (alpha.hlsli, kAlphaClothes). A shadow pass's draw does not say.
  enum class Cut : uint8_t { kUnsaid, kHair, kOther };
  Cut cut = Cut::kUnsaid;
  bool body = false;       // its base pass draws it as skin, hair, fur or eyes (DrawLayout::of_body)
  bool one_sided = false;  // its pipeline leaves out faces seen from behind (a shadow pass's draw does not say)
  uint64_t material = 0;   // its pixel shader's digest, the first half
  D3D12_GPU_DESCRIPTOR_HANDLE mask = {};
  // ... and of one that a second texture cuts out too (draw_pipelines.hpp, DrawLayout::strands): that texture, the one
  // that says where it does, and how far behind a vertex's first UVs those for it are.
  struct Strands {
    D3D12_GPU_DESCRIPTOR_HANDLE atlas = {}, where = {};
    uint32_t at = draws::kNoStrands;
    bool there() const { return at != draws::kNoStrands && atlas.ptr != 0 && where.ptr != 0; }
  } strands;
  // A masked prop's: the buffer its vertex shader fetches its UVs from (through the game's descriptor) and its LocalVF
  // constants (draw_pipelines.hpp).
  draws::UvFetch uv_fetch;
  uint64_t section = 0;
  // The base and shadow passes draw the same character with the same Primitive buffer (docs/recon.md).
  uint64_t CharacterKey() const { return (primitive * 0x9E3779B97F4A7C15ull) ^ section; }
  // Shader-visible tables and Primitive buffers rotate. Only the source view identifies
  // a skinned section's mask across frames. Without a descriptor mirror keep section
  // sharing, as for props whose other draws may have no texture or UV binding.
  uint64_t mask_view = 0;
  uint64_t MaskKey() const { return skinned ? (mask_view * 0x9E3779B97F4A7C15ull) ^ section : section; }
  // A cut-out prop's: the section of the same mesh drawn solid. The game draws some props twice, solid and then a layer
  // that a mask cuts out (sand over rock): where a solid draw stands, the layer is left out (draw_geometry.hlsl).
  uint64_t over = 0;
  static constexpr uint32_t kNoStage = 0xFFFFFFFFu;
  uint32_t stage = kNoStage, stage_rows = 0, stage_stamp = 0;
  bool stage_reused = false;
};

// List uploads must be prepared before ExecuteCommandLists, retirement must wait for its return.
struct StagedUvs {
  uint32_t offset = 0, stamp = 0, triangles = 0;
  uint64_t frame = 0;
};
struct Copies {
  struct Mask {
    uint32_t slot;
    uint64_t frame;
  };
  std::unordered_map<uint64_t, Mask> masks;
  std::unordered_map<uint64_t, StagedUvs> uvs;
  bool Empty() const { return masks.empty() && uvs.empty(); }
};
struct Submission {
  Submission() = default;
  Submission(const Submission&) = delete;
  Submission& operator=(const Submission&) = delete;
  ID3D12CommandQueue* queue = nullptr;
  uint64_t epoch = 0;
  Copies staged;
  std::vector<uint32_t> records;
  bool check_sampled = false;
};

// Per-command-list capture bookkeeping (stored in ReShade private data or test harness).
struct ListWork {
  uint64_t epoch = 0;
  Copies staged;
  std::vector<uint32_t> resets;
  // The live add-on records the scene TLAS through ReShade. The standalone replay tools have
  // only a native D3D12 list. This binding follows the list across resets, never its frame data.
  struct SceneBuilder {
    void* context = nullptr;
    void (*build)(void*, D3D12_GPU_VIRTUAL_ADDRESS, uint32_t, ID3D12Resource*, D3D12_GPU_VIRTUAL_ADDRESS) = nullptr;
  } scene_builder;
  struct Base {
    survey::GameBindings game;
    ID3D12DescriptorHeap* heap = nullptr;
    std::shared_ptr<mesh_views::Trace> views;
    D3D12_GPU_DESCRIPTOR_HANDLE foliage[4] = {};
  };
  struct StageMask {
    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE mask = {};
    uint32_t slot = 0;
    bool hair = false;  // CopyMask writes kHairMaskSlots from this slot
  };
  // A cut-out prop's UVs to copy out of the game's vertex fetch buffer: its section's indices, and their slot in the
  // staging ring.
  struct StageUvs {
    ID3D12DescriptorHeap* heap = nullptr;
    draws::UvFetch fetch;
    draws::Geometry geometry;
    uint32_t offset = 0, stamp = 0;
  };
  enum class State : uint8_t { kCommon, kUav, kRead, kReadPixel, kCopySource, kCopyDest };
  std::vector<uint32_t> records;
  std::vector<std::pair<uint32_t, uint8_t>> timings;
  std::vector<uint64_t> mesh_records;  // the groups whose mesh records it writes (written again when it never runs)
  // The list's mesh pass dispatches whose surveys are still to run, with the bindings the game gave them: base pass
  // and shadow mesh, masked prepass, base pass materials (Manager::ReplayKept).
  std::vector<Base> bases;
  std::vector<Base> masked;
  std::vector<Base> materials;
  bool mesh_pass = false;  // one was kept in this list (its close has our work, whatever ran before it)
  std::vector<DrawRecord> draws;
  std::vector<draws::MeshletDispatch> meshlets;
  std::vector<StageMask> stage_masks;
  std::vector<StageUvs> stage_uvs;
  DepthInfo depth;
  bool depth_touched = false;
  uint32_t draw_first = 0, draw_count = 0, draw_view_frame = 0xFFFFFFFFu;
  uint64_t draw_view_key = 0;
  uint64_t kept_serial = 0;
  // Its draws before its own light draw, staged and kept there for that draw's batch (Manager::AtLightDraw, once a
  // list): their serial and view.
  uint64_t light_serial = 0, light_view_key = 0;
  uint32_t light_view_frame = 0xFFFFFFFFu;
  bool check_sampled = false;
  uint32_t pass_timing = 0xFFFFFFFFu;
  uint8_t pass_kind = 0;
  State survey = State::kCommon, copies = State::kCommon, work = State::kCommon, soup = State::kCommon,
        soup_uv = State::kCommon, masks = State::kCommon, records_state = State::kCommon,
        scene_instances = State::kCommon, draw_instances = State::kCommon, stage = State::kCommon,
        albedo = State::kCommon, albedo_records = State::kCommon, sections = State::kCommon, places = State::kCommon;
  // One of its props, whose descriptor the game's table of all of them is copied through at its close (WantPlaces).
  struct {
    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
  } places_from;
  // Reset fields while keeping vector capacities so steady-state frames avoid RHI-thread allocations.
  void Clear() {
    ListWork fresh;
    fresh.scene_builder = scene_builder;
    const auto keep = [](auto& to, auto& from) {
      from.clear();
      to.swap(from);
    };
    keep(fresh.records, records);
    keep(fresh.timings, timings);
    keep(fresh.mesh_records, mesh_records);
    keep(fresh.bases, bases);
    keep(fresh.masked, masked);
    keep(fresh.materials, materials);
    keep(fresh.draws, draws);
    keep(fresh.meshlets, meshlets);
    keep(fresh.stage_masks, stage_masks);
    keep(fresh.stage_uvs, stage_uvs);
    *this = std::move(fresh);
  }
  bool HasWork() const {
    return !staged.Empty() || !resets.empty() || !records.empty() || draw_count != 0 || kept_serial != 0 ||
           light_serial != 0 || depth.globals != 0 || check_sampled || !mesh_records.empty();
  }
};

inline constexpr uint32_t kCheckImageBytes = 16;  // four floats per sample (depth_check.hlsl)

struct CheckResult {
  uint64_t frame = 0;
  uint32_t samples = 0, sky_both = 0, sky_ours_hit = 0, game_hit_ours_missed = 0, within = 0, farther = 0, nearer = 0;
  uint32_t bins[64] = {};
  uint32_t alpha_out_of_range = 0;
  // Of ours nearer or hitting the sky: those on a one-sided face met from behind (the game's rasterizer culls it), and
  // those that stay nearer or on the sky seen as the game shows (depth_check.hlsl: past culled faces and the
  // characters and props the game hides around its camera; what the fit's judgement counts).
  uint32_t behind = 0, as_seen = 0;
  uint32_t samples_x = 0, samples_y = 0;
  std::vector<float> image;
  uint32_t groups = 0, instances = 0, draw_instances = 0;
};

class Manager {
 public:
  enum TimingKind : uint8_t {
    kChainSurveys,
    kBaseSurveys,
    kCuts,
    kBlasBuilds,
    kCheck,
    kDraws,
    kTlas,
    kScene,
    kMarksPass,
    kSunPass,
    kAoPass,
    kLocalPass,
    kGiSky,
    kGiRays,
    kGiReuse,
    kGiBlend,
    kGiSample,
    kGiExtra,
    kReflectRays,
    kReflectResolve,
    kGiCache,
    kDirectLight,
    kTimingKinds
  };
  // (The last four: AtLightDraw's wait for the lock, then its steps under it, which kCpuLight holds too.)
  enum CpuKind : uint8_t {
    kCpuClose,
    kCpuDraws,
    kCpuLight,
    kCpuSubmit,
    kCpuPresent,
    kCpuLightWait,
    kCpuLightOwn,
    kCpuLightBatch,
    kCpuLightScene,
    kCpuKinds
  };
  static constexpr uint32_t kMaxDrawsPerList = 4096;
  static constexpr uint32_t kSceneDrawSlots = 4096;

  Manager();
  ~Manager();
  Manager(const Manager&) = delete;
  Manager& operator=(const Manager&) = delete;

  bool Initialize(ID3D12Device* device, const Settings& settings, std::string* error);
  void Shutdown();

  bool Wants(PassKind kind) const;
  bool base_surveys_wanted() const;
  bool AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game);

  struct Upload {
    uint32_t bank = UINT32_MAX;
    uint64_t generation = 0;
  };
  Upload ReserveUpload(ListWork* work, uint32_t banks);
  bool RetainUpload(ListWork* work, Upload upload);
  bool WantsDraws() const;
  bool WantsNonCasters() const;
  void SetWantNonCasterProps(bool want);
  bool WantsNonCasterProps() const;
  void SetWantNonCasterSkinned(bool want);
  void SetNonCasterSkinnedCast(bool cast);
  bool CastsNow(bool casts, bool skinned) const;
  bool TakesDraw(bool casts, bool skinned) const;
  bool EveryFrame(bool skinned) const;
  void AtDraw(ListWork* work, const DrawRecord& record) {
    if (work->draws.size() < kMaxDrawsPerList) work->draws.push_back(record);
  }

  void AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                      const DepthInfo& depth);
  void AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);
  void AtAlbedoDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);
  // Before a compute dispatch of the game's in a list with mesh pass dispatches kept: their surveys and captures now,
  // while the buffers they read are still theirs (the game fills a view's work lists, counts and offsets with compute
  // dispatches, a frame's shadow batches all into the same buffers: 2026-12-09, replayed at the close an earlier
  // batch's tables were read with the last batch's work list, and the GPU faulted on what its entries named). `heaps`
  // are the descriptor heaps the game has bound, which stay: a kept dispatch of another heap is dropped. True when
  // anything was recorded (the caller puts the game's compute state back).
  bool ReplayKept(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12DescriptorHeap* const* heaps, size_t count);
  // ... or, when the game's compute state could not be put back after them, the kept dispatches dropped: surveyed
  // later they would read buffers the game has filled anew.
  void DropKept(ListWork* work);

  // Records pending surveys/cuts/BLASes/readbacks at list close; ends by returning our buffers to COMMON.
  void AtClose(ID3D12GraphicsCommandList* list, ListWork* work);
  void ReturnToCommon(ID3D12GraphicsCommandList* list, ListWork* work);
  // ReShade calls AtExecute before native execution. Pass the same Submission to
  // FinishExecute afterwards. Only serialized offline replays may omit it.
  void AtExecute(ID3D12CommandQueue* queue, ListWork* work, Submission* pending = nullptr);
  void FinishExecute(ID3D12CommandQueue* queue, Submission* pending);
  void AtReset(ListWork* work);
  void AtPresent(const float* to_sun = nullptr);
  void RequestCheck();

  struct SceneView {
    D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;
    uint32_t alpha_limits[3] = {};
    D3D12_GPU_VIRTUAL_ADDRESS albedo_records = 0, sections = 0;
    uint32_t sample_cell = 0xFFFFFFFFu, section_slots = 0;
    uint32_t environment_instances = 0;
    uint32_t changes = 0;  // how many of the environment's groups got their structures or went, so far
    uint32_t serial = 0, frame = 0;
    D3D12_GPU_VIRTUAL_ADDRESS albedo_tiles = 0, soup = 0;
    uint32_t albedo_tile_count = 0;
    // Its instance descriptions, readable, from its first (the environment's, then kSceneDrawSlots of characters and
    // props): lamp_scan.hpp's copies.
    D3D12_GPU_VIRTUAL_ADDRESS instances = 0;
    // The game's table of its props as last copied (scene_places.h), readable; 0 while nobody has wanted it for a
    // while.
    D3D12_GPU_VIRTUAL_ADDRESS places = 0;
  };
  // Has the game's table of its props copied, at the close of the next list that draws one (SceneView::places).
  void WantPlaces();
  void AlphaLimits(uint32_t limits[3]) const;
  // `bound_heap`: the shader-visible view heap the game has bound in `list` here, when the caller knows it. The list's
  // own characters and props of the view, drawn before this point with descriptors in that heap, then join the scene
  // (the game records a frame with few draws in one list, lighting and all: a Queen's Blood match, 2026-12-08).
  bool AtLightDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, uint64_t view_key,
                   SceneView* scene, std::string* why, TimingKind pass = kSunPass,
                   ID3D12DescriptorHeap* bound_heap = nullptr);
  bool AtGiPass(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, uint64_t view_key,
                SceneView* scene, std::string* why, ID3D12DescriptorHeap* bound_heap = nullptr);
  void NextPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind next);
  void BeginPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind kind);
  void AtPassDone(ID3D12GraphicsCommandList* list, ListWork* work);
  void SetSceneOn(bool on);

  std::vector<std::string> Report();
  std::vector<CheckResult> TakeChecks();

  struct Stats {
    uint64_t surveys[kPassKinds] = {}, no_slot = 0, stale = 0, processed = 0, late_slots = 0;
    uint64_t requests_sent = 0, copies_done = 0, sizes_differ = 0, out_of_range = 0, no_room = 0, no_status = 0;
    uint64_t arrays_changed = 0, cuts_recorded = 0, cuts_done = 0, sizes_done = 0, decodes_done = 0;
    uint64_t blas_built = 0, blas_triangles = 0;
    uint64_t blas_compacted = 0, compacted_from = 0, compacted_to = 0;  // copies in use, and their bytes before, after
    uint64_t soup_shared_out = 0;  // generations whose triangles lie in several pieces of the soup
    uint64_t groups_new = 0, groups_dropped = 0, checks = 0, check_skipped_touched = 0;
    uint64_t kept_dropped_age = 0, kept_dropped_room = 0;
    // Mesh pass surveys and captures recorded before a compute dispatch of the game's instead of at their list's
    // close, and kept dispatches dropped there (another descriptor heap than the game has bound, or the game's compute
    // state could not be put back).
    uint64_t replays_early = 0, replays_dropped = 0;
    uint64_t first_builds = 0, rebuilds = 0, rebuilds_done = 0, rebuilds_unchanged = 0;
    uint64_t rebuilds_held = 0, coarsenings = 0;  // cuts only coarser: left; taken later (Settings::coarsen_frames)
    uint64_t uv_rebuilds = 0, shadow_decodes = 0;
    uint64_t same_revisited = 0, coarser_revisited = 0;  // known decisions, no GPU rebuild
    uint64_t meshes_finer = 0, meshes_coarser = 0, meshes_unexpected = 0, prefabs_rebuilt = 0, prefabs_reused = 0;
    uint64_t gpu_ns[kTimingKinds] = {}, gpu_blocks = 0;
    uint64_t cpu_ns[kCpuKinds] = {};
    uint64_t draws = 0, draw_triangles = 0, draws_no_room = 0, draw_inactive = 0, draw_bones_out = 0;
    uint64_t draw_geometry = 0, draw_counters_read = 0;
    uint64_t mask_rounds = 0, mask_rounds_found = 0, mask_rounds_claimed = 0, mask_rounds_partial = 0;
    uint64_t masks_masked = 0, masks_opaque = 0, masks_transparent = 0, masks_no_room = 0, masks_refined = 0;
    uint64_t masks_not_kept = 0;  // masked prepass dispatches past what a list keeps
    uint64_t albedo_rounds = 0, albedo_rounds_found = 0, albedo_rounds_claimed = 0, albedo_rounds_partial = 0;
    uint64_t albedo_tiles = 0, albedo_none = 0, albedo_no_room = 0;
    uint64_t section_slots_taken = 0, section_no_room = 0, section_resets = 0, section_samplings = 0;
    uint64_t draw_records_no_room = 0;
    uint64_t draws_masked = 0, draw_masks_copied = 0, draw_masks_no_room = 0, draw_masks_dropped = 0;
    uint64_t draws_with_strands = 0;                    // ... of those masked, by a second texture too
    uint64_t draws_split = 0, draws_whole = 0;          // ... in two geometries (CutOutSection); clothes without a hole
    uint64_t prop_uvs_staged = 0, prop_uvs_missed = 0;  // cut-out props' UVs copied; not there when a build wanted them
    // A prop's draws that name no mask, cut out by the one another draw of their section named; those left out because
    // their batch built the section otherwise; and cut-out ones of a mesh that their batch has drawn solid too.
    uint64_t draws_mask_lent = 0, sections_at_odds = 0, draws_layers = 0, draws_one_sided = 0;
    uint64_t sections_built = 0, sections_refit = 0, sections_kept = 0, sections_waiting = 0, sections_dropped = 0;
    uint64_t scene_environments = 0, scene_tlases = 0, scene_no_globals = 0, scene_no_tables = 0, late_draw_lists = 0;
    uint64_t scene_draws_over = 0, scene_copies = 0, scenes_counted = 0, scene_groups_left_out = 0;
    // Scenes built without the environment because no base pass drew it lately; their origin from the game's buffer.
    uint64_t scene_environment_undrawn = 0, scene_origin_unread = 0;
    uint64_t groups_absent = 0, groups_back = 0, scene_groups_absent = 0, fit_read = 0, fit_names = 0;
    uint64_t camera_cuts = 0, groups_cut = 0;
    uint64_t draws_other_view = 0, sections_pending = 0, sections_prior = 0, checks_sun_scene = 0, checks_own_scene = 0;
    uint64_t checks_no_scene = 0;
    uint64_t draws_shadow = 0, draws_repeated = 0, draws_noncasting_left_out = 0;
    uint64_t draws_kept = 0, batches_sun = 0, batches_present = 0, batches_check = 0, draw_lists_in_place = 0;
    uint64_t draws_kept_dropped = 0;
    // Batches left out whole, so that the view's people and props miss from its scene; the times a batch's builds
    // started over in their scratch (accel::ScratchTurns).
    uint64_t batches_refused = 0, scratch_turns = 0;
    // Lists whose own draws before their light draw were staged and batched there; draws of such a list left for its
    // close because their descriptors are in another heap than the one bound at the light draw.
    uint64_t draw_lists_at_light = 0, draws_other_heap = 0;
    uint64_t meshlet_triangles = 0, meshlet_overflows = 0;
    uint64_t meshlet_draws = 0, meshlet_lists = 0, meshlet_skipped = 0;
    uint64_t meshlet_mixed = 0, meshlet_space = 0;
    uint64_t meshlet_placed = 0, meshlet_copies = 0, meshlet_misses = 0, meshlet_builds = 0;
    uint64_t meshlet_deferred = 0, meshlet_bad = 0, meshlet_evicted = 0, meshlet_frames = 0;
    uint64_t draws_staged = 0, stage_bytes = 0, draws_unstaged = 0, bone_rows_learned = 0;
    uint64_t guarded_character_triangles = 0, guarded_prop_triangles = 0, guarded_instances = 0, checks_named = 0;
    uint64_t guarded_control_points = 0, pass_spikes = 0, spike_checks = 0;
    // Generations given up before their decode because the game no longer held a mip their cut takes, with how many
    // of their meshes had lost one; those whose mips changed too, with nothing lost; rebuilds given up while they
    // waited for their group to be drawn again.
    uint64_t generations_lost = 0, meshes_lost = 0, tables_moved = 0, rebuilds_parted = 0;
    uint64_t stale_decodes = 0, stale_triangles = 0, decodes_unchecked = 0, sized_past_meshlet = 0;
    uint64_t characters_built = 0, characters_refit = 0, characters_dropped = 0;
  };
  Stats stats();

  struct CutView {
    uint32_t mesh_count = 0, runs = 0, entries = 0, capacity = 0;
    uint32_t counters[4] = {};
  };
  bool CutOf(uint64_t fingerprint, CutView* view);
  // Per mesh of the group's generation in use its first triangle in the soup and how many it has there.
  bool SoupOf(uint64_t fingerprint, std::vector<uint32_t>* mesh_first, std::vector<uint32_t>* mesh_triangles);

  struct GroupView {
    uint32_t serial = 0, building = 0;
    bool has_origin = false;
    float origin[3] = {};
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;
    std::vector<uint64_t> blas;
    uint64_t found_ago[kPassKinds] = {};
    bool absent = false, fit_drawn = false;
    uint64_t named = 0;
    uint64_t drawn_ago = ~0ull, named_ago = ~0ull;
  };
  bool GroupOf(uint64_t fingerprint, GroupView* view);

  // What a scene (its serial; one of the last few) was read back to hold of the environment: of so many control points
  // of its groups those the game would draw by their size, those placed and at which step (group_instances.h), in how
  // much room, and where each group's instances begin. Serial 0: not read back yet, or no more known.
  struct EnvironmentView {
    uint32_t serial = 0, points = 0, wanted = 0, placed = 0, step = 0, room = 0;
    std::vector<std::pair<uint32_t, uint64_t>> groups_at;
  };
  EnvironmentView EnvironmentOf(uint32_t serial);

  struct FitJudgement {
    uint64_t record = 0;
    uint32_t verdict = 0, serial = 0, frame = 0;
    const uint32_t* names = nullptr;
    uint32_t count = 0;
    // Per row two floats (or none): where on its ray the row's named instance was met, the game's distance there.
    const float* met = nullptr;
  };
  void NoteFit(const FitJudgement& judgement);
  uint32_t NoteCut();
  // A shot's first frame (its View frame index), before that frame's scene is built: its environment gets room for
  // every control point, whatever the shot before it needed.
  void NoteShot(uint32_t view_frame);
  void NoteCutGoesOn();
  uint32_t absent_groups();

  bool CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes);
  bool Ready(uint64_t fingerprint);
  size_t group_count();
  uint32_t kept_groups();
  void SetKeep(uint32_t unseen_frames, uint32_t free_percent);
  void SetCoarsenFrames(uint32_t frames);  // Settings::coarsen_frames
  // The least size on screen of what a scene holds of the environment, in percent of the game's own (0: every size).
  void SetLeastSize(uint32_t percent);
  uint32_t status_words_in_use();
  void InUse(uint64_t bytes[5]);

  ID3D12Resource* copies() const;
  ID3D12Resource* work_buffer() const;
  ID3D12Resource* soup() const;
  ID3D12Resource* soup_uv() const;
  ID3D12Resource* masks() const;
  // The angular images live beyond the last allocatable mask. The next
  // reader transitions this resource back through the usual list tracker.
  D3D12_GPU_VIRTUAL_ADDRESS WriteLampPattern(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t key);
  ID3D12Resource* records() const;
  ID3D12Resource* albedo() const;
  ID3D12Resource* albedo_records() const;
  uint32_t albedo_tiles() const;
  uint32_t last_scene_copies() const;
  ID3D12Resource* section_albedo() const;
  uint32_t section_slots() const;
  uint32_t section_slots_in_use() const;
  std::vector<uint32_t> SectionSlots();
  ID3D12Resource* tlas() const;
  ID3D12Resource* instances() const;
  uint64_t instances_offset() const;

  struct SceneCounts {
    uint32_t first = 0, environment = 0, draws = 0;
  };
  bool SceneOf(uint64_t view_key, SceneCounts* counts);
  uint32_t SceneInstances(uint64_t view_key);

  ID3D12Resource* draw_ring() const;
  ID3D12Resource* stage_ring() const;
  uint32_t BoneRowsOf(uint64_t section);

  struct ListBlock {
    uint32_t first = 0, count = 0;
  };
  ListBlock KeptBlock(uint64_t serial);
  uint32_t DrawMaskSlot(uint64_t mask_key) const;
  // For the tests: a prop's section as it is kept now (`uvs`: its soup holds its fetched UVs), its first triangle in
  // the soup and its mesh record. False when there is none.
  struct PropView {
    bool opaque = true, uvs = false;
    uint32_t triangles = 0, soup_first = 0, record = 0;
  };
  bool PropOf(uint64_t section, PropView* view) const;
  uint32_t RecordsOf(uint64_t fingerprint);
  bool MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots);
  bool AlbedoOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* tiles);
  uint32_t mask_slots_in_use() const;
  uint32_t albedo_tiles_in_use() const;
  uint32_t capture_rounds_in_flight();
  uint32_t compactions_left();  // BLASes yet to be copied into the room they take, or on their way there

  struct NamedBuffer {
    ID3D12Resource* resource;
    const wchar_t* name;
  };
  std::vector<NamedBuffer> NamedBuffers() const;
  std::string DescribeAddress(D3D12_GPU_VIRTUAL_ADDRESS va);
  std::string DecodeCheckpoints() const;

 private:
#ifdef FF7RT_TEST_SHADERS
  friend struct SubmissionTest;
#endif
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace ff7rt::capture
