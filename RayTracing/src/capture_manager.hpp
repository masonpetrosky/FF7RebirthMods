// The environment capture inside the game (docs/plan.md, "Stage 1 in game: the capture"), with no ReShade in it so
// an offline test can drive it over simulated frames. Per rendering group, keyed by the fingerprint of its control
// points, it runs:
//   surveys  at the game's culling-chain dispatches (recorded just before the game's own; the caller puts the game's
//            compute state back) and base pass dispatches (at the command list's close), every `survey_every` frames
//            and whenever requests of that kind are pending;
//   copies   of the culling, LOD and meshlet passes' arrays into our copies buffer, repeated until a survey reports
//            them done;
//   then a generation: the cut on the copies (its runs read back), the size and decode through the base pass's own
//            tables (the meshes' triangle counts read back, then their triangles into the generation's soup), and a
//            BLAS per prefab (a range of meshes, PrimitiveInfos read back once), one geometry per mesh;
//   the check once per `RequestCheck`: rays from the camera through the game's depth samples, traced against the
//            scene of their view: the TLAS the sun's pass traces, or one the check builds the same way when there is
//            none (every complete group's control points become instances, then the characters' and props').
// Streaming: when a group's resident mips change (the culling survey hashes them), the mips are copied again and a new
// generation is built beside the one in use, which stays in use until the new one is complete. Only the prefabs with
// a mesh whose cut changed get new BLASes; the others keep theirs (a mesh with the same cut decodes to the same
// triangles in the same order). Rebuilds are spaced `rebuild_frames` apart per group, `max_rebuilding` groups at a
// time, and BLAS builds are budgeted per frame.
// GPU cost: a timestamp pair brackets each block of our work (a chain survey; at a close the base pass surveys, the
// cuts, the BLAS builds, the check), resolved at the list's close into its first record and summed per log window.
// Readbacks: each list's records and range reads are copied to readback buffers at its close; when the list is
// submitted (ReShade's execute event, which comes before the submission) they are tied to that queue, and at the next
// present we signal a fence on the queue; they are read once the fence has passed. Every buffer's state is tracked
// per list (implicit promotion from COMMON at first use, explicit transitions after that).
// A group is kept until the global slot it was seen in shows another group and it has not been seen since; one with a
// generation in use is kept out of view then too (build 50), until memory runs short or it has long been unseen.
// Thread-safe: the game records command lists on several threads.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "draws.hpp"
#include "flat_table.hpp"
#include "pass_times.hpp"
#include "survey.hpp"

namespace ff7rt::capture {

struct Settings {
  uint32_t copies_mb = 256, work_mb = 256, soup_mb = 512, blas_mb = 1024, scratch_mb = 256;
  uint32_t survey_every = 60;  // frames between surveys of every dispatch
  uint32_t max_instances = 1u << 18;
  uint32_t check_step = 4;    // the check traces every check_step-th pixel in x and y
  bool check_image = false;   // read the check's distances back for an image
  // A group whose resident mips changed is rebuilt at most every rebuild_frames frames, max_rebuilding at a time.
  uint32_t rebuild_frames = 300, max_rebuilding = 2;
  // Work that has waited this long for a pass that does not come (its group out of view) is only offered at the
  // surveys of every dispatch, and a rebuild waiting so no longer counts against max_rebuilding.
  uint32_t stuck_frames = 300;
  // Build 50 (session 82: the doors' outdoor groups dropped while the camera looked away and built again when it
  // turned back, our scene unfit for their first build's frames): a group with a generation in use whose global slot
  // shows another (the game gives its slots to the groups in view) is kept, unseen, until it has been unseen
  // keep_unseen_frames (0: dropped kReplacedFrames after, build 49's rule) or one of the buffers its generation holds
  // (copies, work, soup, BLASes, mesh records, the masks' and the albedo's pools) has under keep_free_percent free or
  // a group waited for room: then the kept group unseen the longest goes, one a present.
  uint32_t keep_unseen_frames = 18000, keep_free_percent = 12;
  // BLAS builds recorded a frame, at most (at least one: a prefab larger than the triangle budget is built alone).
  uint32_t blas_builds_per_frame = 64, blas_triangles_per_frame = 1u << 19;  // ~1.5 ms of CPU at 64 builds
  // Masks of the environment's masked materials: slots of 32 KB in the pool (survey::kMaskSlotBytes). Session 30 held
  // up to 811 of 1,024 on the cruise ship's deck, with rounds not planned for want of room.
  uint32_t mask_slots = 2048;
  // Stage 4: the environment's base colour and metallic, a tile of 16 KB a material (survey::kAlbedoTileBytes).
  uint32_t albedo_tiles = 4096;
  // Stage 4: the characters' and props' sections' albedo, a slot of 32 bytes a section (survey::kSectionBytes).
  // Session 29 kept up to 2,855 at once walking through a busy spot (sections are kept 2 s after last drawn).
  uint32_t albedo_sections = 16384;
  // Stage 2, the scene every frame: the characters' and props' sections are kept with their BLASes (a character is
  // skinned again and its BLAS refit every frame, built again every character_rebuild_frames), and at the sun's draw
  // the environment's instances and the TLAS of the view are built.
  bool frame_scene = true;
  uint32_t character_rebuild_frames = 64;
  // Build 3 (7b): a spike of the sun's pass starts a check. The offline tests turn it off (FakeSettings): on a GPU
  // that stalls for a moment it started checks the tests did not plan, whose frames place the sections that cast
  // nothing too (the sun test's late-list cases failed so once, 2026-11-21).
  bool spike_checks = true;
};

// Which frame and view a View constant buffer belongs to (docs/plan.md, "Stage 2 in game": frames by the View's
// contents): its View_StateFrameIndex and View_PreViewTranslation, read by the CPU from the game's upload buffer. The
// game binds copies of a frame's View at different addresses (Kalm: the base pass's and the sun's), with the same
// contents. Presents say nothing about frames: with frame generation ReShade's present comes for every shown frame.
// 0: not read.
inline uint64_t ViewKey(uint32_t frame_index, const float pre_view_translation[3]) {
  uint64_t h = 0x9E3779B97F4A7C15ull ^ frame_index;
  for (int i = 0; i < 3; ++i) {
    uint32_t bits = 0;
    static_assert(sizeof(float) == 4);
    memcpy(&bits, &pre_view_translation[i], 4);
    h = (h ^ bits) * 0x100000001B3ull;
    h ^= h >> 29;
  }
  return h != 0 ? h : 1;
}

// The base pass's scene depth and constant buffers, for the check.
struct DepthInfo {
  ID3D12Resource* depth = nullptr;  // the depth plane is read through an SRV of `srv_format`
  DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, globals = 0;  // View (b1) and $Globals (b0) of that dispatch
  uint64_t view_key = 0;                            // that View's ViewKey and View_StateFrameIndex (0, ~0: not read)
  uint32_t view_frame = 0xFFFFFFFFu;
};

// A skinned or GPU scene draw of the base pass as the add-on finds it at the draw (docs/plan.md, "Stage 1 in game:
// characters and props"): its section's geometry in the game's buffers, its instances' placement, and the descriptor
// heap its BoneMatrices or GPU scene descriptor lives in (bound at the close of its list, where what they hold is
// staged for the batch: build 3 (5b)).
struct DrawRecord {
  bool skinned = false;
  draws::Geometry geometry;
  D3D12_GPU_VIRTUAL_ADDRESS view = 0, primitive = 0;  // View; characters: Primitive
  // The frame and view it belongs to (a frame's lists may close while the next frame's close): its View's ViewKey and
  // View_StateFrameIndex. 0 and ~0: not read.
  uint64_t view_key = 0;
  uint32_t view_frame = 0xFFFFFFFFu;
  D3D12_GPU_VIRTUAL_ADDRESS ids = 0;                  // props: the first drawn instance's primitive ID
  uint32_t id_stride = 4, id_bytes = 0, instance_count = 1;
  D3D12_GPU_DESCRIPTOR_HANDLE scene = {};
  ID3D12DescriptorHeap* heap = nullptr;
  bool casts = true;  // the game draws this section into its shadow maps; false: our sun's rays pass through it
  bool shadow = false;  // drawn by a shadow pass (a caster near enough to shadow the picture, in view or not)
  // A section the game cuts out by a mask in its shadow pass (its shadow pixel shader reads Material_Texture2D_5),
  // with the base pass's descriptor of that texture (in `heap`) and geometry.uvs set: rays test its mask. `section`
  // names it across frames (its index buffer range), for its mask's pool slot.
  bool masked = false;
  D3D12_GPU_DESCRIPTOR_HANDLE mask = {};
  uint64_t section = 0;
  // Its staging slot (StageDraws at its list's close): the offset in the staging ring (kNoStage: none, so the batch
  // leaves it out), the bone rows it holds and its list's stamp.
  static constexpr uint32_t kNoStage = 0xFFFFFFFFu;
  uint32_t stage = kNoStage, stage_rows = 0, stage_stamp = 0;
  bool stage_reused = false;  // shares an earlier staged slot in the same list (no GPU dispatch needed)
};

// What one command list did with us. Lives with the command list (ReShade private data, or the test).
struct ListWork {
  struct Base {  // a base pass or shadow mesh pass dispatch (game.kind)
    survey::GameBindings game;
    ID3D12DescriptorHeap* heap = nullptr;
  };
  struct StageMask {  // a draw mask copy planned under mutex_ and recorded unlocked in StageDrawsRecord
    ID3D12DescriptorHeap* heap = nullptr;
    D3D12_GPU_DESCRIPTOR_HANDLE mask = {};
    uint32_t slot = 0;
  };
  // kReadPixel: read by pixel shaders too (the sun's pass).
  enum class State : uint8_t { kCommon, kUav, kRead, kReadPixel, kCopySource, kCopyDest };
  std::vector<uint32_t> records;  // record slots written in this list
  std::vector<std::pair<uint32_t, uint8_t>> timings;  // timestamp pairs in this list: first query, block kind
  std::vector<Base> bases;        // base pass and shadow mesh pass dispatches, surveyed at the close
  std::vector<Base> masked;       // masked prepass dispatches: their masks at the close
  std::vector<Base> materials;    // base pass dispatches that bind the materials: their albedo at the close
  std::vector<DrawRecord> draws;  // characters and props drawn: kept at the close for their view's batch, or processed
  std::vector<StageMask> stage_masks;
  DepthInfo depth;                // the last base pass dispatch's: the check's sample, its view, the $Globals
  bool depth_touched = false;     // a barrier on the depth came after it: no check in this list
  // This list's character and prop instances, a block of the draw ring, and the view they were drawn in (processed
  // in the list itself); or, kept for their view's batch, the list's serial (build 3 (5b)) with the view.
  uint32_t draw_first = 0, draw_count = 0, draw_view_frame = 0xFFFFFFFFu;
  uint64_t draw_view_key = 0;
  uint64_t kept_serial = 0;
  bool check_sampled = false;  // this list samples the check (dropped when the list never runs)
  // The open timestamp pair of our pass at a light draw (AtLightDraw to AtPassDone: the sun's or the AO's) and its
  // kind.
  uint32_t pass_timing = 0xFFFFFFFFu;
  uint8_t pass_kind = 0;
  State survey = State::kCommon, copies = State::kCommon, work = State::kCommon, soup = State::kCommon,
        soup_uv = State::kCommon, masks = State::kCommon, mesh_records = State::kCommon,
        scene_instances = State::kCommon, draw_instances = State::kCommon, stage = State::kCommon,
        albedo = State::kCommon, albedo_records = State::kCommon, sections = State::kCommon;
  // As a new one, but its vectors keep their storage (a list's work is cleared at every submission and reset: session
  // 25 found the draws and the rest regrown every frame on the RHI thread). A vector not named here is made anew.
  void Clear() {
    ListWork fresh;
    const auto keep = [](auto& to, auto& from) {
      from.clear();
      to.swap(from);
    };
    keep(fresh.records, records);
    keep(fresh.timings, timings);
    keep(fresh.bases, bases);
    keep(fresh.masked, masked);
    keep(fresh.materials, materials);
    keep(fresh.draws, draws);
    keep(fresh.stage_masks, stage_masks);
    *this = std::move(fresh);
  }
  // Whether the manager follows this list at its submission (AtExecute): readbacks, character and prop instances
  // (processed or kept), a base pass's $Globals and frame index, the check's sample. Lists without any skip the call.
  bool HasWork() const {
    return !records.empty() || draw_count != 0 || kept_serial != 0 || depth.globals != 0 || check_sampled;
  }
};

// The check image's bytes a sample (depth_check.hlsl): three floats.
inline constexpr uint32_t kCheckImageBytes = 12;

// One window's check (counters as depth_check.hlsl writes them).
struct CheckResult {
  uint64_t frame = 0;
  uint32_t samples = 0, sky_both = 0, sky_ours_hit = 0, game_hit_ours_missed = 0, within = 0, farther = 0,
           nearer = 0;
  uint32_t bins[64] = {};
  uint32_t alpha_out_of_range = 0;  // build 3 (8): alpha.hlsli's reads that would have left their buffers
  uint32_t samples_x = 0, samples_y = 0;
  std::vector<float> image;  // per sample: ours, the game's, ours against what casts alone (cm; -1 miss or sky; build
                             // 40), when check_image
  uint32_t groups = 0, instances = 0, draw_instances = 0;
};

class Manager {
 public:
  // Our GPU work, timed per kind of block.
  // kCheck: the check's depth sample and its rays; kTlas: the scene a check builds itself (when no sun's draw built
  // one for its view; both once per check). kDraws: the characters and props every frame; kScene: a view's scene at
  // a light draw (environment instances and the TLAS); kSunPass: the sun's pass in game; kAoPass: the AO's (stage 3);
  // our ambient light's at SampleGI's dispatch (stage 5; these every frame) in its parts: kGiSky its sky (the
  // calibration, every 8th frame, and the level), kGiRays its rays (with the reuse its records, else its light; the
  // probes' rays), kGiReuse the reuse, kGiBlend the probes' blend, kGiSample each pixel's light from the probes (in the
  // RR form its first dispatch, PixelLight; kGiExtra the characters' and detail pixels' own, PixelLightExtra; kGiFloor
  // the bake's floor's update after them: build 44, to find where session 72's +1.4 ms with Tier 2 went; kGiCache the
  // bounce cache's update before them, bounce_cache.hlsli); our
  // reflections' (stage 6): kReflectRays at SampleGI's dispatch (their history moved, the list, the rays), kReflectResolve
  // at the composite's (the game's SSR copied in, the sums, the copy back).
  enum TimingKind : uint8_t {
    kChainSurveys, kBaseSurveys, kCuts, kBlasBuilds, kCheck, kDraws, kTlas, kScene, kSunPass, kAoPass, kLocalPass,
    kGiSky, kGiRays, kGiReuse, kGiBlend, kGiSample, kGiExtra, kGiFloor, kReflectRays, kReflectResolve, kGiCache,
    kDirectLight,
    kTimingKinds
  };
  // Our CPU work by kind, timed under the lock (the add-on's own times include waiting for it): a list's close, the
  // light draws (the sun's, the AO's), a list's submission, a present; and of them the characters' and props'
  // sections (their batches at the light draws and presents, build 3 (5b), or a list processed in itself at its close).
  enum CpuKind : uint8_t { kCpuClose, kCpuDraws, kCpuLight, kCpuSubmit, kCpuPresent, kCpuKinds };
  bool Initialize(ID3D12Device* device, const Settings& settings, std::string* error);
  void Shutdown();

  // Cheap: whether this kind of dispatch should be surveyed now (the base pass: or its close is needed, every frame
  // with the scene every frame).
  bool Wants(PassKind kind) const { return wants_[static_cast<int>(kind)].load(std::memory_order_relaxed); }
  // For tests (between frames): whether the next base pass closes survey their dispatches.
  bool base_surveys_wanted() const { return base_surveys_; }

  // A culling-chain dispatch is about to run with the game's state set (its descriptor heap bound): records our
  // survey and the pending copies. True when it recorded something; the caller then puts the game's compute root
  // signature, root arguments and pipeline back.
  bool AtChainDispatch(ID3D12GraphicsCommandList* list, ListWork* work, const survey::GameBindings& game);

  // Cheap: whether the skinned and GPU scene draws of the base pass and the shadow passes are wanted now (every frame
  // with the scene on, else from a check's request until it is traced).
  bool WantsDraws() const { return draws_wanted_.load(std::memory_order_relaxed); }
  // Cheap: whether the base pass's draws of sections that cast nothing in the game are wanted now: only for a check
  // (its depth sees them, the sun's rays do not), from its request until it is traced.
  bool WantsNonCasters() const { return noncasters_wanted_.load(std::memory_order_relaxed); }
  // Static GPU-scene props that cast no shadow (lamp posts, lanterns, string-light bulbs, neon strips) are still kept
  // for reflections and emissive learning without kCasters (sun/AO ignore them).
  void SetWantNonCasterProps(bool want) { noncaster_props_wanted_.store(want, std::memory_order_relaxed); }
  bool WantsNonCasterProps() const { return noncaster_props_wanted_.load(std::memory_order_relaxed); }
  // Build 42 (session 76): the skinned sections that cast no shadow (the heads, eyes and lashes of characters whose
  // heads the game leaves out of its shadow maps) kept every frame without kCasters, so the RR form's character test
  // (IsCharacterSurface, kDynamic) finds those faces and our reflections show them; the shadows stay the game's.
  void SetWantNonCasterSkinned(bool want) { noncaster_skinned_wanted_.store(want, std::memory_order_relaxed); }
  // Build 43 (session 77, FaceShadows): those sections cast our shadows too (the sun's, the lamps' and the AO's rays
  // meet the faces), while they are taken every frame; off, the casters are the game's.
  void SetNonCasterSkinnedCast(bool cast) { noncaster_skinned_cast_.store(cast, std::memory_order_relaxed); }
  // Whether a draw's instances take kCasters: a caster's; a skinned one's that casts nothing in the game while those
  // are taken every frame and cast (never only in a check's frames, whose shadows would differ from the next frame's).
  bool CastsNow(bool casts, bool skinned) const {
    return casts || (skinned && noncaster_skinned_cast_.load(std::memory_order_relaxed) &&
                     noncaster_skinned_wanted_.load(std::memory_order_relaxed));
  }
  // Whether a draw's section is taken now: a caster always; one that casts nothing in the game in a check's frames, or
  // every frame when its kind (skinned or a prop) is wanted so.
  bool TakesDraw(bool casts, bool skinned) const {
    return casts || noncasters_wanted_.load(std::memory_order_relaxed) || EveryFrame(skinned);
  }
  bool EveryFrame(bool skinned) const {
    return (skinned ? noncaster_skinned_wanted_ : noncaster_props_wanted_).load(std::memory_order_relaxed);
  }
  // Such a draw, for its geometry, a BLAS and its instances: kept at the list's close for its view's batch (build 3
  // (5b)), or processed then when its view's scene is already recorded.
  void AtDraw(ListWork* work, const DrawRecord& record) {
    if (work->draws.size() < kMaxDrawsPerList) work->draws.push_back(record);
  }

  // A base pass dispatch, surveyed (and decoded) at the list's close through `heap`; `depth` for the check.
  void AtBaseDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap,
                      const DepthInfo& depth);

  // A masked prepass dispatch: the masks its batch reads, captured at the list's close through `heap`.
  void AtMaskedDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);
  // A base pass dispatch whose pixel shader binds the materials (PassKind::kAlbedo bindings): its albedo at the close.
  void AtAlbedoDispatch(ListWork* work, const survey::GameBindings& game, ID3D12DescriptorHeap* heap);

  // Just before the list is closed (nothing of the game's follows): the base pass surveys and decodes, the cuts and
  // BLAS builds due, the check if one is wanted, and the copies to the readback buffers. Binds descriptor heaps and
  // leaves our state bound.
  void AtClose(ID3D12GraphicsCommandList* list, ListWork* work);
  // Every buffer of ours this list moved out of COMMON goes back to it (lists submitted in one ExecuteCommandLists do
  // not decay between them, and each list's tracking starts from COMMON). AtClose ends with it.
  void ReturnToCommon(ID3D12GraphicsCommandList* list, ListWork* work);

  // The list is about to be submitted to `queue`; or it was reset without being submitted.
  void AtExecute(ID3D12CommandQueue* queue, ListWork* work);
  void AtReset(ListWork* work);

  // At a present (before it): the check sampled lately, recorded in our own command list on its sample's queue once
  // its view's scene is there (or built in that list when none comes); then fences for the submissions since the last
  // present, the readbacks that are done, the rebuilds due, the next frame's wishes. With frame generation the
  // generated frames' presents come too: `frame_` counts presents, not the game's frames.
  void AtPresent();

  // The check runs at the next base pass close with depth information and complete groups.
  void RequestCheck() { check_wanted_ = true; }

  // Stage 2. What the sun's pass reads: its view's TLAS and the masks' buffers, all readable by pixel shaders in the
  // list given to AtLightDraw.
  struct SceneView {
    D3D12_GPU_VIRTUAL_ADDRESS tlas = 0, records = 0, uv_soup = 0, masks = 0;
    uint32_t alpha_limits[3] = {};  // AlphaLimits
    // Stage 4: the albedo records and the sections' slots (writable), and the cell the pass samples: the first pass
    // of a view's frame (the one that built its scene) samples, the others not (survey::kNoSampleCell).
    D3D12_GPU_VIRTUAL_ADDRESS albedo_records = 0, sections = 0;
    uint32_t sample_cell = 0xFFFFFFFFu, section_slots = 0;
    // The TLAS's environment instances (they come first: the rest are characters and props).
    uint32_t environment_instances = 0;
    // Build 61: the scene's serial and the frame it is used in, for the scene's fit judgement to write back with the
    // instances it names (NoteFit).
    uint32_t serial = 0, frame = 0;
    // Stage 5 (AtGiPass): what our light's hits read, all readable: the albedo tiles, the soup's positions (the
    // sections' albedo, readable too then).
    D3D12_GPU_VIRTUAL_ADDRESS albedo_tiles = 0, soup = 0;
    uint32_t albedo_tile_count = 0;
  };
  // The sizes of what alpha.hlsli reads (build 3 (8)): mesh records, UV soup slots, mask slots.
  void AlphaLimits(uint32_t limits[3]) const {
    limits[0] = kRecords;
    limits[1] = soup_triangles_;
    limits[2] = mask_slots_;
  }
  // At a light draw, in the game's list, before our pass there (the sun's, or the AO's at the AO texture's first
  // reader; `pass`: kSunPass or kAoPass, its timing): the scene of the draw's view (`view_key`, the ViewKey of `view`,
  // the draw's View constant buffer), recorded the first time it is asked for: the view's characters and props
  // kept at their lists' closes, in one batch from what those closes staged (build 3 (5b): no descriptor of the game's
  // is read, so the heaps the game has bound stay as they are); the environment's instances by a compute pass with
  // `view`; the character and prop instances of the lists of that view submitted before this one (chosen when this
  // list is submitted: SceneInstances); the TLAS. The caller puts the game's compute state and pipeline back. False,
  // with why, when there is no scene (nothing is recorded then); true starts the timing of the pass, which
  // AtPassDone ends.
  bool AtLightDraw(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, uint64_t view_key,
                   SceneView* scene, std::string* why, TimingKind pass = kSunPass);
  // Stage 5: the same at SampleGI's dispatch for our ambient light (its first part's timing kGiSky), with what its hits
  // read too: the albedo tiles, the soup's positions and the sections' albedo, readable in the list.
  bool AtGiPass(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view, uint64_t view_key,
                SceneView* scene, std::string* why);
  // The pass's timing so far ended (as its kind), the next part's begun as `next` (the ambient light's parts).
  void NextPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind next);
  // A pass's timing begun as `kind` outside the light draws and SampleGI (stage 6's part at the composite's dispatch;
  // one still running ended first); AtPassDone ends it.
  void BeginPassTiming(ID3D12GraphicsCommandList* list, ListWork* work, TimingKind kind);
  void AtPassDone(ID3D12GraphicsCommandList* list, ListWork* work);
  // The scene every frame switched on and off (on while the sun's shadows or the AO are ours: the add-on's keys): off,
  // the characters and props are no longer processed every frame (only in a check's frame) and no scene is built, so
  // the switches compare the cost too.
  void SetSceneOn(bool on) { scene_on_ = on; }

  // Log lines since the last call, and the checks done since (taken).
  std::vector<std::string> Report();
  std::vector<CheckResult> TakeChecks();

  // Running totals since Initialize (the log's numbers per window are their differences).
  struct Stats {
    uint64_t surveys[kPassKinds] = {}, no_slot = 0, stale = 0, processed = 0, dropped_slots = 0;
    uint64_t requests_sent = 0, copies_done = 0, sizes_differ = 0, out_of_range = 0, no_room = 0, no_status = 0;
    uint64_t arrays_changed = 0, cuts_recorded = 0, cuts_done = 0, sizes_done = 0, decodes_done = 0;
    uint64_t blas_built = 0, blas_triangles = 0;
    uint64_t groups_new = 0, groups_dropped = 0, checks = 0, check_skipped_touched = 0;
    uint64_t kept_dropped_age = 0, kept_dropped_room = 0;  // build 50: kept groups dropped, unseen too long or for room
    uint64_t first_builds = 0, rebuilds = 0, rebuilds_done = 0, rebuilds_unchanged = 0;
    uint64_t uv_rebuilds = 0;  // UV-less generations in use found by a pass with the texture coordinates
    uint64_t shadow_decodes = 0;  // decodes run at a shadow mesh pass
    uint64_t meshes_finer = 0, meshes_coarser = 0, meshes_unexpected = 0, prefabs_rebuilt = 0, prefabs_reused = 0;
    uint64_t gpu_ns[kTimingKinds] = {}, gpu_blocks = 0;  // our GPU work by timestamps, per TimingKind
    uint64_t cpu_ns[kCpuKinds] = {};  // our CPU work under the lock, per CpuKind
    uint64_t draws = 0, draw_triangles = 0, draws_no_room = 0, draw_inactive = 0, draw_bones_out = 0;
    uint64_t draw_geometry = 0;       // sections whose geometry ran (built or refit; a kept prop's does not)
    uint64_t draw_counters_read = 0;  // their counters read back: equals draw_geometry once all are back
    // Masks: rounds read back (those whose list drew their group, those that claimed a material), materials captured
    // by kind, rounds not planned for want of pool slots or arena.
    uint64_t mask_rounds = 0, mask_rounds_found = 0, mask_rounds_claimed = 0;
    uint64_t masks_masked = 0, masks_opaque = 0, masks_transparent = 0, masks_no_room = 0;
    // Albedo (stage 4): the same for the base colour and metallic: materials with a tile, without a base colour.
    uint64_t albedo_rounds = 0, albedo_rounds_found = 0, albedo_rounds_claimed = 0;
    uint64_t albedo_tiles = 0, albedo_none = 0, albedo_no_room = 0;
    // The sections' albedo (stage 4): slots taken, wanted with none free, cleared for their new section; scenes whose
    // pass sampled; sections with no mesh record (no room: no albedo either).
    uint64_t section_slots_taken = 0, section_no_room = 0, section_resets = 0, section_samplings = 0;
    uint64_t draw_records_no_room = 0;
    // Masked characters and props: sections drawn with their mask, masks copied, sections left opaque for want of a
    // pool slot or record.
    uint64_t draws_masked = 0, draw_masks_copied = 0, draw_masks_no_room = 0;
    // Sections kept across frames: built (new, rebuilt), refit, kept as they were, left out this frame for want of
    // the frame's build budget, dropped (not drawn for a while).
    uint64_t sections_built = 0, sections_refit = 0, sections_kept = 0, sections_waiting = 0, sections_dropped = 0;
    // The scenes: environment instances written, TLASes built; scenes with no base pass $Globals yet, or with no free
    // table region; lists with characters or props submitted after their view's scene was built (left out of it);
    // draws of another view than their list's first (left out); sections left out of a list because a list not yet
    // submitted builds their BLAS (and they had none before), or taken with the BLAS before (sections_prior). Checks
    // traced against the sun's scene of their view, against one of their own (none came), or dropped (their sample's
    // list never submitted, or no scene could be built).
    uint64_t scene_environments = 0, scene_tlases = 0, scene_no_globals = 0, scene_no_tables = 0, late_draw_lists = 0;
    uint64_t scene_draws_over = 0;  // scenes with more character and prop instances submitted than kSceneDrawSlots
    // Build 51: instances left out of a scene as copies of one before them (scene_gather.hlsl), in the scenes read back.
    uint64_t scene_copies = 0, scenes_counted = 0;
    // Environment groups left out of a scene: their control points past Settings::max_instances, or their prefabs'
    // table past the region's room (counted per scene and group).
    uint64_t scene_groups_left_out = 0;
    // Build 61: groups that left our scene (the game draws them no more) and came back; scenes they were left out of
    // (per scene and group); fit judgements read and the environment instances they named. Build 63: camera cuts
    // given (NoteCut), and of the groups that left those that left at one.
    uint64_t groups_absent = 0, groups_back = 0, scene_groups_absent = 0, fit_read = 0, fit_names = 0;
    uint64_t camera_cuts = 0, groups_cut = 0;
    uint64_t draws_other_view = 0, sections_pending = 0, sections_prior = 0, checks_sun_scene = 0, checks_own_scene = 0;
    uint64_t checks_no_scene = 0;
    // Draws of the shadow passes processed; draws of a character already taken in their frame (the shadow passes and
    // the base pass draw each up to three times); draws of non-casters with no check wanted.
    uint64_t draws_shadow = 0, draws_repeated = 0, draws_noncasting_left_out = 0;
    // Build 3 (5b): draws kept at their lists' closes for their view's batch; batches at a sun's draw, at a present (a
    // view no scene took) and for a check's own scene; lists processed in themselves (closed after their view's scene
    // was recorded, or of no known view); kept draws dropped (never taken, or their list never submitted).
    uint64_t draws_kept = 0, batches_sun = 0, batches_present = 0, batches_check = 0, draw_lists_in_place = 0;
    uint64_t draws_kept_dropped = 0;
    // What the closes staged for the batches (StageDraws): draws staged, their bytes, draws left out for want of room
    // in the staging ring or with no descriptor to stage from; bone rows learned for the sections they belong to.
    uint64_t draws_staged = 0, stage_bytes = 0, draws_unstaged = 0, bone_rows_learned = 0;
    // Build 3 (7), after session 20's fault: triangles stored inactive as none of their mesh's (a character's, a
    // prop's), instances placed nowhere for a transform far from a rigid one; checks that named the instances behind
    // ours nearer (or hitting the sky) on more than kCheckSuspectShare of their samples.
    uint64_t guarded_character_triangles = 0, guarded_prop_triangles = 0, guarded_instances = 0, checks_named = 0;
    // Build 3 (7b): the environment's control points placed nowhere for not being a rigid placement; the sun's pass's
    // spikes (a pass several times its recent median) and the checks they started.
    uint64_t guarded_control_points = 0, pass_spikes = 0, spike_checks = 0;
    // Build 3 (7c): decodes dropped as stale (a meshlet not what their cut and sizes saw: the game's mesh pool changed
    // as it streamed) and their stale triangles; decodes taken as done with no counters (the record of the dispatch
    // that ran one was not read first).
    uint64_t stale_decodes = 0, stale_triangles = 0, decodes_unchecked = 0;
    // Build 3 (5d): characters' BLASes built and refit (their sections count in sections_built and sections_refit),
    // and characters dropped unseen.
    uint64_t characters_built = 0, characters_refit = 0, characters_dropped = 0;
  };
  Stats stats();

  // For tests.
  struct CutView {
    uint32_t mesh_count = 0, runs = 0, entries = 0, capacity = 0;
    uint32_t counters[4] = {};
  };
  // The generation in use: its cut, its soup (first triangle, triangle counts per mesh), its BLASes.
  bool CutOf(uint64_t fingerprint, CutView* view);
  bool SoupOf(uint64_t fingerprint, uint32_t* first, std::vector<uint32_t>* mesh_triangles);
  struct GroupView {
    uint32_t serial = 0, building = 0;  // the generations in use and being built (0: none)
    bool has_origin = false;
    float origin[3] = {};
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;  // first and last mesh
    std::vector<uint64_t> blas;                          // per prefab the BLAS in use (0: none)
    uint64_t found_ago[kPassKinds] = {};  // per pass kind, frames since its last survey found the group (~0: never)
    bool absent = false, fit_drawn = false;  // build 61 (NoteFit)
    uint64_t named = 0;                      // build 61: the judgements read that named it (NoteFit)
    // Build 61: frames since the last frame the base pass drew it, as its surveys recorded, and since the frame judged
    // of its last naming that could count (~0: none).
    uint64_t drawn_ago = ~0ull, named_ago = ~0ull;
  };
  bool GroupOf(uint64_t fingerprint, GroupView* view);
  // Build 61 (docs/plan.md, "A group the game shows only where ours do not fit leaves our scene once it stops drawing
  // it"; session 93's pause menu stage): a judgement of the scene's fit (scene_fit.hpp's Named, the newest done on the
  // GPU, given each present; the same record twice is read once). Where it fits, every group the base pass drew in the
  // frame it judged (by the base pass's surveys recorded in that frame, or else in the last frame before it they were,
  // up to kDrawnWindow frames before), with every judgement read from kDrawnMargin frames before that frame on
  // fitting, is marked drawn where ours fit. Each environment instance it names (one a row of its grid: ours nearer
  // than the game's depth there) names a group by the layout of the scene it traced; one never so marked starts a
  // watch (the base pass surveyed every frame until kWatchFrames after the last such naming) and, once the watch has run
  // kAbsentFrames and the base pass has not found it for as long, leaves our scene (absent: kept, its instances out of
  // every TLAS) until the base pass finds it again.
  struct FitJudgement {
    uint64_t record = 0;
    uint32_t verdict = 0, serial = 0, frame = 0;
    const uint32_t* names = nullptr;  // per row of the grid an instance, or 0xFFFFFFFF
    uint32_t count = 0;
  };
  void NoteFit(const FitJudgement& judgement);
  // Build 63 (docs/plan.md, "The world's light kept through the menu"): the game cut its camera (NPC Motion's
  // FF7NM_CameraCuts moved on), given at the present of the cut's first frame, after NoteFit. Where the newest judgement
  // read did not fit (the view the cut ends: the pause menu), every group in our scene that the base pass drew since the
  // cut before and never where ours fit (the menu's stage) leaves our scene at once, and only a base pass find recorded
  // after the cut brings it back (the finds of the frames before it are read a few frames late). Groups the base pass
  // did not draw in that view (out of view, in the shadow passes alone) stay. Returns how many left.
  uint32_t NoteCut();
  // Build 63b: the game's run of resets goes on at this present (NPC Motion's FF7NM_InCameraCut): the groups a cut took
  // out stay out of a base pass find recorded up to the frame after the next (the game draws the view the cut ends in
  // the run's frames: session 99, the menu's stage in the close's second reset frame brought it back, and our scene
  // fit only 0.6 s after the close). NoteCut alone keeps them out through the frame after its own.
  void NoteCutGoesOn();
  uint32_t absent_groups();
  bool CopyOf(uint64_t fingerprint, PassKind kind, uint32_t array, uint32_t* offset, uint32_t* bytes);
  bool Ready(uint64_t fingerprint);  // a complete generation is in use
  size_t group_count();
  uint32_t kept_groups();  // build 50: groups kept out of their global slots, unseen
  // Build 50's keep_test: Settings::keep_unseen_frames and keep_free_percent changed between frames.
  void SetKeep(uint32_t unseen_frames, uint32_t free_percent);
  uint32_t status_words_in_use();
  // Bytes allocated (quarantined ranges included) in the copies, work, soup (triangles), BLAS and scratch buffers.
  void InUse(uint64_t bytes[5]);
  ID3D12Resource* copies() const { return copies_; }
  ID3D12Resource* work_buffer() const { return work_; }
  ID3D12Resource* soup() const { return soup_; }
  ID3D12Resource* soup_uv() const { return soup_uv_; }  // 12 bytes per soup triangle: its vertices' half2 UVs
  ID3D12Resource* masks() const { return masks_; }      // the mask pool
  ID3D12Resource* records() const { return records_; }  // the mesh records (uint2 each)
  ID3D12Resource* albedo() const { return albedo_; }    // the albedo tiles (survey::kAlbedoTileBytes each)
  // Per mesh record its albedo record (uint each: 0, survey::kAlbedoNone or kAlbedoTile | tile), indexed as records().
  ID3D12Resource* albedo_records() const { return albedo_records_; }
  uint32_t albedo_tiles() const { return albedo_tiles_; }
  uint32_t last_scene_copies() const { return last_scene_copies_; }  // the log's count, the last scene read back
  // The sections' albedo slots (survey::kSectionBytes each: section_albedo.hlsli) and their count.
  ID3D12Resource* section_albedo() const { return section_albedo_; }
  uint32_t section_slots() const { return section_slots_; }
  uint32_t section_slots_in_use() const { return static_cast<uint32_t>(section_alloc_.in_use() / 256); }
  // The slots the kept sections hold (for the offline tests).
  std::vector<uint32_t> SectionSlots();
  // The TLAS the last check traced (its view's scene), and that scene's instances: 64 bytes each in instances() from
  // instances_offset() on.
  ID3D12Resource* tlas() const { return check_region_ < kSceneRegions ? scene_tlas_[check_region_] : nullptr; }
  ID3D12Resource* instances() const { return scene_instances_; }
  uint64_t instances_offset() const { return uint64_t{check_region_ % kSceneRegions} * scene_capacity_ * 64; }
  // A scene's slots for characters and props, after its environment's instances: those of the lists of its view
  // submitted before its own list is, the rest inactive.
  static constexpr uint32_t kSceneDrawSlots = 4096;
  // For tests: the newest scene of a view whose list is submitted (its characters and props are chosen then, build 3
  // (2)): its first instance in instances(), its environment's instances, its characters' and props' (kSceneDrawSlots
  // after the environment's); false when there is none. SceneInstances: the environment's and the others', ~0 with none.
  struct SceneCounts {
    uint32_t first = 0, environment = 0, draws = 0;
  };
  bool SceneOf(uint64_t view_key, SceneCounts* counts) {
    std::lock_guard lock(mutex_);
    bool found = false;
    uint64_t newest = 0;
    for (uint32_t r = 0; r < kSceneRegions; ++r) {
      const Scene& sc = scenes_[r];
      if (sc.view_key != view_key || !sc.filled || (found && sc.built < newest)) continue;
      *counts = {r * scene_capacity_, sc.environment, sc.draws};
      newest = sc.built;
      found = true;
    }
    return found;
  }
  uint32_t SceneInstances(uint64_t view_key) {
    SceneCounts c;
    return SceneOf(view_key, &c) ? c.environment + c.draws : ~0u;
  }
  ID3D12Resource* draw_ring() const { return draw_instances_; }  // the lists' character and prop instances, 64 bytes each
  ID3D12Resource* stage_ring() const { return stage_; }  // what the closes staged for the batches (StageDraws)
  // The bone rows learned for a mesh section (DrawRecord::section), 0 when none yet.
  uint32_t BoneRowsOf(uint64_t section) {
    std::lock_guard lock(mutex_);
    const auto it = bone_rows_.find(section);
    return it != bone_rows_.end() ? it->second : 0;
  }
  // For tests: a list's character and prop instances in draw_ring() when its draws were kept at its close for its
  // view's batch (build 3 (5b)): its share of the batch, by the list's serial (ListWork::kept_serial after the close);
  // count 0 until the batch, or when it placed none. (A list processed in itself has its own block in its ListWork,
  // draw_first and draw_count, from its close until its submission clears it.)
  struct ListBlock {
    uint32_t first = 0, count = 0;
  };
  ListBlock KeptBlock(uint64_t serial) {
    std::lock_guard lock(mutex_);
    ListBlock found;
    for (const DrawBlock& b : draw_blocks_)
      if (serial != 0 && b.serial == serial) found = {b.first, b.count};
    return found;
  }
  // The pool slot of a masked character's or prop's mask (DrawRecord::section), ~0 when it has none.
  uint32_t DrawMaskSlot(uint64_t section) const {
    const auto it = draw_masks_.find(section);
    return it != draw_masks_.end() && it->second.copied != 0 ? it->second.slot : ~0u;
  }
  // The generation in use's first mesh record (kNoWord: none written).
  uint32_t RecordsOf(uint64_t fingerprint);
  // A group's mask table (in work_buffer(), survey::kMaskMaterials records) and the pool slots it holds.
  bool MasksOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* slots);
  // The same for its albedo (survey::kAlbedoMaterials records, the tiles it holds).
  bool AlbedoOf(uint64_t fingerprint, uint32_t* table, std::vector<uint32_t>* tiles);
  uint32_t mask_slots_in_use() const { return static_cast<uint32_t>(mask_alloc_.in_use() / 256); }
  uint32_t albedo_tiles_in_use() const { return static_cast<uint32_t>(albedo_alloc_.in_use() / 256); }
  // Masks and albedo rounds planned and not read back yet (each holds its pool slots, its list and a status word).
  uint32_t capture_rounds_in_flight();

 private:
  static constexpr uint32_t kSlots = 1024;              // records in flight
  static constexpr uint32_t kStatusBytes = 64 * 1024;   // status words at the start of the copies and work buffers
  static constexpr uint32_t kQuarantineFrames = 32;
  static constexpr uint64_t kReplacedFrames = 120;      // a replaced group unseen for this long is dropped
  static constexpr uint32_t kBulkBytes = 32u << 20;     // range readbacks in flight
  static constexpr uint32_t kNoWord = 0xFFFFFFFFu;
  static constexpr uint32_t kNotesPerWindow = 40;
  static constexpr uint32_t kQueryPairs = 4096;
  static constexpr uint32_t kTimingOffset = survey::kRecordBytes;  // in a record slot, past the survey record
  static constexpr uint32_t kMaxTimings = (survey::kRecordStride - kTimingOffset) / 16;

  struct Range {
    uint32_t offset = 0, bytes = 0;
  };
  // First fit over one buffer, 256-byte aligned; freed ranges wait kQuarantineFrames before reuse (a list recorded
  // earlier may still write or read them), unless the GPU is known to be done with them (FreeNow).
  class Allocator {
   public:
    void Reset(uint32_t start, uint32_t bytes) {
      total_ = bytes;
      free_ = {{start, bytes}};
      quarantine_.clear();
    }
    bool Allocate(uint32_t bytes, Range* range);
    void Free(const Range& range, uint64_t frame);
    void FreeNow(const Range& range);
    void Tick(uint64_t frame);
    uint64_t free_bytes() const;
    uint64_t in_use() const { return total_ - free_bytes(); }
    uint64_t total() const { return total_; }

   private:
    void Insert(const Range& range);
    uint64_t total_ = 0;
    std::vector<Range> free_;
    std::vector<std::pair<uint64_t, Range>> quarantine_;
  };
  // Status words (4 bytes) at the start of the copies or work buffer: one per request, taken when the request is
  // planned and given back once its outcome is known or it is dropped; reused after the quarantine with a new ticket.
  class StatusWords {
   public:
    void Reset(uint32_t words) {
      capacity_ = words;
      next_ = in_use_ = 0;
      free_.clear();
      quarantine_.clear();
    }
    bool Take(uint32_t* offset);                  // its byte offset
    void Give(uint32_t offset, uint64_t frame);   // kNoWord: nothing
    void Tick(uint64_t frame);
    uint32_t in_use() const { return in_use_; }

   private:
    uint32_t capacity_ = 0, next_ = 0, in_use_ = 0;
    std::vector<uint32_t> free_;
    std::vector<std::pair<uint64_t, uint32_t>> quarantine_;
  };
  struct CopyRequest {
    bool active = false, done = false;
    uint64_t planned = 0;  // frame
    uint32_t mask = 0, status_word = kNoWord, ticket = 0;
    uint32_t destinations[5] = {}, counts[5] = {};
  };
  // One generation of a group: a cut of its resident mips and what is built from it.
  enum class Stage : uint8_t {
    kNone,      // no generation
    kCopying,   // waiting for the copies; the cut is recorded at a close once they are done
    kCut,       // its cut recorded
    kSize,      // cut; the size request
    kDecode,    // sized; the decode request
    kBuild,     // decoded; the BLASes (once the prefabs are known)
    kComplete,  // the generation in use
  };
  enum class PrefabState : uint8_t { kEmpty, kReuse, kWanted, kRecorded, kBuilt };
  struct Run {  // a mesh's cut (cut.hlsl's runs, the first entry left out)
    uint32_t meshlets = 0, root = 0, limit = 0;  // limit: float bits
    bool operator==(const Run&) const = default;
  };
  struct Generation {
    Generation() { size.status_word = decode.status_word = kNoWord; }
    Stage stage = Stage::kNone;
    uint32_t serial = 0;
    uint64_t started = 0, since = 0;  // frames: when it started, when it entered its stage
    Range runs, entries;   // the cut, in work_
    uint32_t cut_counters[4] = {};
    std::vector<Run> cut;          // per mesh, read back
    std::vector<uint8_t> changed;  // per mesh, a rebuild's: its cut differs from the generation in use
    survey::DecodeRequest size, decode;              // mode 0: not planned; status_word kNoWord once done
    Range mesh_triangles, entry_offsets, mesh_base;  // in work_
    std::vector<uint32_t> triangles, bases;          // per mesh (read back) and their prefix sums
    Range soup;                                      // in soup_, in triangles
    uint32_t decode_counters[5] = {};  // decode_core.hlsli's, of the dispatch that ran the decode
    bool planned = false;  // the prefab states below are set
    std::vector<PrefabState> prefabs;
    std::vector<Range> blas;               // per prefab, its own (a reused one is the other generation's)
    std::vector<uint64_t> blas_addresses;  // per prefab (0: none)
    uint32_t unbuilt = 0, unrecorded = 0;  // prefabs wanted or recorded; wanted
    uint32_t cursor = 0;                   // no prefab before it is wanted
    // In use: per mesh its record for ray queries (mesh_records.hlsl), in records_ (and its albedo record in
    // albedo_records_), written with the group's masks of version records_masks (kNoWord: not written yet) and its
    // albedo of version records_albedo.
    Range records;
    uint32_t records_masks = kNoWord, records_albedo = kNoWord;
    // Its decode was offered to a shadow mesh pass without texture coordinates (after waiting stuck_frames for one
    // with them): its UVs may be zero, so it is built again when a pass with them finds it in use.
    bool uv_less = false;
  };
  struct Group {
    uint64_t fingerprint = 0;
    uint64_t first_frame = 0, last_frame = 0, replaced_frame = 0;
    uint32_t global = 0xFFFFFFFFu;
    // Per pass kind, the frame of the last survey of it that found the group (0: none yet; the masked prepass and
    // the albedo keep theirs in masks and albedo). The stuck line gives them: a group out of the main view is found
    // by the shadow mesh passes alone (session 34).
    uint64_t found_frame[kPassKinds] = {};
    uint32_t counts[kPassKinds][5] = {};
    float origin[3] = {};
    bool has_origin = false, logged = false;
    // Build 61 (NoteFit): out of our scene, the game drawing it no more; drawn by the game in a view ours fit; the
    // last frames whose base pass surveys found it, as recorded (a ring: a judgement is read some frames after the
    // frame it judged, and while a watch runs the base pass finds the group every frame since); the judgements read
    // that named it.
    bool absent = false, fit_drawn = false;
    uint64_t absent_from = 0;  // build 63: out at a cut, a base pass find recorded before this frame does not bring it back
    static constexpr uint32_t kDrawnFrames = 16;
    uint64_t drawn_at[kDrawnFrames] = {};
    uint32_t drawn_next = 0;
    uint64_t named = 0;
    // Its last naming while it was neither: when read, the frame judged, the instance.
    uint64_t named_frame = 0, named_judged = 0;
    uint32_t named_instance = 0;
    uint64_t mips_hash = 0;           // the culling survey's latest
    uint64_t copied_mips_hash = 0;    // the mips the latest copy holds
    uint64_t mips_changed_frame = 0;  // when they first differed (0: they do not)
    uint64_t rebuild_frame = 0;       // when the last generation started
    bool redo_copy = false;  // build 3 (7c): a decode was dropped as stale: the mips are copied again before the next
    CopyRequest copy[kPassKinds];     // culling, LOD, meshlet
    Range copies[kPassKinds][5];      // in copies_ (array 0 = control points)
    // Prefabs (PrimitiveInfos +0 first mesh, +4 last mesh), read back once, and whether any has the LOD hierarchy
    // (+12 bit 1; a group with none is never seen by the LOD pass: its meshes are flat, capture_cut.hlsl).
    bool prefabs_requested = false, prefabs_known = false, lod_prefabs = true;
    std::vector<std::pair<uint32_t, uint32_t>> prefabs;
    Generation active, next;  // in use (kComplete, or kNone before the first is done); being built
    // Captures of its materials through the game's own tables (game_survey.hlsl): its masks at the masked prepass
    // ("Masks"), its base colour and metallic at the base pass ("Albedo", stage 4). Each a table of records in work_
    // (zeroed in the list of its first round), the pool slots its materials hold, the round in flight. The game
    // records a pass in several parallel lists and a round runs in one (its claims, copies and readback in order):
    // each goes to the list that closes `target`-th in its frame among those with dispatches of its pass, and one
    // that claims nothing moves the next to the following list (session 30: rounds in the first list alone never
    // reached the materials the other seven drew).
    struct Capture {
      Range table;
      std::vector<uint32_t> slots;
      uint64_t seen_frame = 0;    // the last survey of its pass that found the group
      uint64_t next_round = 0;    // the frame its next round is due (Manager::EndRound)
      uint32_t target = 0;        // the list (in close order) its next round goes to, modulo the lists in a frame
      uint32_t empty_rounds = 0;  // rounds in a row that claimed nothing
      uint32_t version = 0;       // rounds that captured something
      struct Round {
        bool active = false;
        uint32_t status_word = kNoWord, ticket = 0, first_slot = 0;
        Range list;  // in work_
      } round;
    };
    Capture masks, albedo;
  };
  enum class SlotState : uint8_t { kFree, kRecorded, kSubmitted, kInFlight };
  enum class Purpose : uint8_t { kSurvey, kCut, kBlas, kCheck, kDraws, kScene };  // kScene: only its timings
  struct Bulk {
    enum class What : uint8_t {
      kPrefabs, kTriangles, kRuns, kImage, kDrawCounters, kMaskList, kGroupGuards, kAlbedoList, kSceneCopies
    } what = What::kPrefabs;
    uint64_t fingerprint = 0;
    uint32_t serial = 0;         // triangles and runs: the generation
    uint32_t source_offset = 0;  // the source range's offset when recorded (it must still be the group's)
    Range readback;              // in bulk_
  };
  struct BlasBuild {
    uint64_t fingerprint = 0;
    uint32_t serial = 0, prefab = 0;
  };
  // Who recorded a batch of characters and props (RecordDraws).
  enum DrawPath : uint8_t { kPathInPlace, kPathSun, kPathPresent, kPathCheck };
  // What an instance of the draw ring was when its batch wrote it (build 3 (7): a guard's note or a failed check names
  // it).
  struct RingInfo {
    uint64_t key = 0;     // its section's key in sections_
    uint64_t serial = 0;  // its source list's serial (0: a list processed in itself)
    uint64_t frame = 0;   // our frame the batch was recorded in
    uint32_t triangles = 0;
    // character: 0 a prop's section, 1 a character's section of its own, 2 a character (build 3 (5d): `key` its key
    // in characters_); work: 0 kept, 1 refit, 2 built; path: a DrawPath
    uint8_t character = 0, work = 0, path = 0;
  };
  struct Slot {
    SlotState state = SlotState::kFree;
    Purpose purpose = Purpose::kSurvey;
    PassKind kind = PassKind::kNone;
    bool texcoords = true;     // survey slots of the base pass and shadow mesh passes: the dispatch binds the UVs
    uint64_t fingerprint = 0;  // cut slots: the group and generation
    uint32_t serial = 0;
    // survey slots: the requests that went in, in order (group, ticket: an outcome counts only for the request it
    // was recorded for)
    std::vector<std::pair<uint64_t, uint32_t>> requests;
    std::vector<Bulk> bulk;
    std::vector<BlasBuild> builds;  // BLAS slots
    std::vector<Range> scratch;     // BLAS slots: given back once the builds are done
    std::vector<uint64_t> sections;  // draw slots: the sections whose BLASes the list builds
    std::vector<uint64_t> characters;  // and the characters (build 3 (5d))
    // Draw slots: per geometry pass, in the order of its counters, the mesh section (DrawRecord::section) of a
    // character's (its bone rows are learned from them), 0 for a prop's; and its section's key (build 3 (7): the
    // guard's notes name it). The batch's kind (DrawPath) for those notes.
    std::vector<uint64_t> bone_sections;
    std::vector<uint64_t> geometry_keys;
    uint8_t draw_path = 0;
    // Scene slots (build 3 (7b)): per guard counter of its environment's instance pass, the group's fingerprint.
    std::vector<uint64_t> guard_groups;
    // Check slots (build 3 (7)): what the scene it traced holds, to name the instances behind a failed check: the
    // environment's groups by their first instance, then per character and prop slot what the draw ring held.
    std::vector<std::pair<uint32_t, uint64_t>> check_groups_at;  // first instance, group fingerprint
    std::vector<RingInfo> check_ring;
    uint64_t use = 0;                     // which allocation of the slot (a slot index alone outlives its use)
    uint32_t table_region = 0xFFFFFFFFu;  // scene slots: the table region its scene's instance pass reads
    uint32_t check_groups = 0, check_instances = 0, check_draw_instances = 0, samples_x = 0, samples_y = 0;
    std::vector<uint8_t> timing_kinds;  // the list's timestamp pairs resolved into this record (its first)
    uint64_t frame = 0;
    ID3D12CommandQueue* queue = nullptr;
    uint64_t fence_value = 0;
    uint64_t submit_order = 0;  // its list's submission (build 3 (7c): the slots are read in that order)
    // Taken again: as a new slot, but its vectors keep their storage (build 3 (5f): a draw slot's per-section lists
    // and a survey slot's requests stop reallocating every frame). A vector not named here is simply made anew.
    void Reset() {
      Slot fresh;
      const auto keep = [](auto& to, auto& from) {
        from.clear();
        to.swap(from);
      };
      keep(fresh.requests, requests);
      keep(fresh.bulk, bulk);
      keep(fresh.builds, builds);
      keep(fresh.scratch, scratch);
      keep(fresh.sections, sections);
      keep(fresh.characters, characters);
      keep(fresh.bone_sections, bone_sections);
      keep(fresh.geometry_keys, geometry_keys);
      keep(fresh.guard_groups, guard_groups);
      keep(fresh.check_groups_at, check_groups_at);
      keep(fresh.check_ring, check_ring);
      keep(fresh.timing_kinds, timing_kinds);
      *this = std::move(fresh);
    }
  };
  struct Queue {
    ID3D12Fence* fence = nullptr;
    uint64_t value = 0, frequency = 0;  // frequency: of its timestamps
    std::vector<uint32_t> submitted;    // slots since the last signal
  };

  void Enter(Generation& n, Stage stage) {
    n.stage = stage;
    n.since = frame_;
  }
  uint32_t AllocateSlot(Purpose purpose);  // under mutex_; kSlots when none is free
  static void Use(ID3D12GraphicsCommandList* list, ID3D12Resource* resource, ListWork::State* state,
                  ListWork::State wanted);
  uint32_t Ticket();
  uint32_t BeginTiming(ID3D12GraphicsCommandList* list);  // the pair's first query
  void EndTiming(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t query, uint8_t kind);  // kNoWord: none
  void Note(const std::string& line);
  void Process(uint32_t slot);
  void ProcessSurvey(Slot& s, const survey::SurveyRecord& record);
  void ProcessCut(uint32_t slot, Slot& s, const uint8_t* bytes);
  void ProcessBlas(Slot& s);
  void ProcessCheck(uint32_t slot, Slot& s, const uint8_t* bytes);
  void ProcessBulk(Slot& s, const survey::SurveyRecord* record);
  bool PlanCopy(Group& g, PassKind kind, uint32_t mask);
  void CancelCopy(CopyRequest& r);
  void StartGeneration(Group& g);
  void FreeGeneration(Generation& n);  // its own ranges and status words
  void Swap(Group& g);                 // the generation being built is complete: it replaces the one in use
  void Drop(Group& g);
  // Build 50: a group's work found no room in a buffer (counted; a kept group goes at the next present).
  void NoRoom() {
    ++stats_.no_room;
    short_of_room_ = true;
  }
  // Whether memory runs short for kept groups: a buffer a generation holds has under keep_free_percent free, or a
  // group's work waited for room since the last present.
  bool MemoryShort() const;
  // Drops the groups whose global slot shows another group: those with nothing in use kReplacedFrames after, the
  // kept ones as Settings::keep_unseen_frames says (build 50).
  void DropReplaced();
  void Advance(Group& g);  // plans the building generation's next request once the previous one is done
  void PlanPrefabs(Group& g);
  void PlanRebuilds();
  void RecordCut(ID3D12GraphicsCommandList* list, Group& g, ListWork* work);
  void RecordBlas(ID3D12GraphicsCommandList* list, ListWork* work);
  void RecordSample(ID3D12GraphicsCommandList* list, ListWork* work);
  void ProcessDraws(ID3D12GraphicsCommandList* list, ListWork* work);
  // A group of records in RecordDraws (a source list's, by its serial) and its share of the block: instances
  // [first, first + count) from the block's start.
  struct DrawGroup {
    uint64_t serial = 0;
    uint32_t first = 0, count = 0;
  };
  bool RecordDraws(ID3D12GraphicsCommandList* list, ListWork* work, const std::vector<DrawRecord>& records,
                   const std::vector<uint64_t>& serials, uint32_t* block, std::vector<DrawGroup>* groups,
                   DrawPath path);
  // Build 3 (5b): at a list's close, through its draws' descriptors (their heaps bound in it), what the batches read:
  // each draw's bone rows or its instances' LocalToWorld rows into a slot of the staging ring (DrawRecord::stage), and
  // the masks due into the mask pool. Prep runs under mutex_; Record runs unlocked on the caller's command list.
  void StageDrawsPrep(ListWork* work);
  static void StageDrawsRecord(ID3D12GraphicsCommandList* list, ListWork* work, ID3D12Resource* stage_res,
                               ID3D12Resource* masks_res);
  bool AllocateStage(uint32_t bytes, uint32_t* offset);  // in the staging ring; false when it went round too soon
  void DropSections();  // sections not drawn in the last kSectionUnseenFrames draw frames
  // The captures of the groups' materials (Group::Capture): masks at the masked prepass, albedo at the base pass.
  enum class CaptureKind : uint8_t { kMasks, kAlbedo };
  void RecordCaptures(ID3D12GraphicsCommandList* list, ListWork* work, CaptureKind kind);
  bool RoundDue(const Group::Capture& c) const;
  // The copies a cut needs: the culling and meshlet passes', and the LOD pass's unless the group's prefabs are known
  // to have no LOD hierarchy (session 31: such groups waited for it all session).
  static bool CopiesDone(const Group& g);
  void RecordRecords(ID3D12GraphicsCommandList* list, ListWork* work);  // the generations in use whose records are due
  // A round's list read back (`list` its bytes) or dropped (null): the slots of masked materials stay the group's.
  void EndRound(Group& g, CaptureKind kind, const uint8_t* list);
  void FreeCaptures(Group& g);  // the tables, the slots and the rounds in flight (after the quarantine)
  void RecordCheckList(ID3D12CommandQueue* queue, uint32_t region);  // kSceneRegions: the check builds its own scene
  uint32_t RecordScene(ID3D12GraphicsCommandList* list, ListWork* work, D3D12_GPU_VIRTUAL_ADDRESS view,
                       D3D12_GPU_VIRTUAL_ADDRESS globals, uint64_t view_key, uint8_t timing_kind, std::string* why);
  // Build 3 (5b): a list's draws kept at its close for its view's batch (its serial in work->kept_serial).
  void KeepDraws(ListWork* work);
  // A view's kept draws in one batch in `list`: those of lists already submitted first, then, unless
  // `submitted_only`, those of lists not yet submitted; a block per source list, which joins a scene only once that
  // list is submitted. `kind` counts it (stats).
  void RecordKeptDraws(ID3D12GraphicsCommandList* list, ListWork* work, uint64_t view_key, bool submitted_only,
                       uint64_t* kind);
  void RecordPresentBatches();  // at a present: the kept draws of views no scene took, in a list of ours
  // A list's readbacks before its close: its timings into its first record, its records, their range reads.
  void RecordReadbacks(ID3D12GraphicsCommandList* list, ListWork* work);
  // A command list of ours, recorded at a present and submitted to a queue the game's lists went to (the check's,
  // the kept draws' batch): kOwnAllocators allocators in turn, each reused once the GPU is done with its last list.
  static constexpr uint32_t kOwnAllocators = 3;
  struct OwnList {
    ID3D12CommandAllocator* allocators[kOwnAllocators] = {};
    ID3D12CommandQueue* queues[kOwnAllocators] = {};
    uint64_t values[kOwnAllocators] = {};
    uint32_t next = 0;
    ID3D12GraphicsCommandList4* list = nullptr;
  };
  bool CreateOwnList(OwnList* own, std::string* error);
  void ReleaseOwnList(OwnList* own);
  // The list open on its next allocator for `queue`; null when that allocator's last list is still on the GPU (or on
  // a failure).
  ID3D12GraphicsCommandList4* OpenOwnList(OwnList* own, ID3D12CommandQueue* queue);
  // Its readbacks recorded, closed and submitted to `queue`, its records followed as a game list's are; false (its
  // work undone) when it could not be closed.
  bool SubmitOwnList(OwnList* own, ID3D12CommandQueue* queue, ListWork* work);
  void ResetLocked(ListWork* work);  // AtReset's work, under mutex_
  bool AddBulk(uint32_t slot, Bulk::What what, uint64_t fingerprint, uint32_t serial, const Range& source);
  void UpdateWants();

  mutable std::mutex mutex_;
  ID3D12Device* device_ = nullptr;
  ID3D12Device5* device5_ = nullptr;
  Settings settings_;
  ID3D12Resource* copies_ = nullptr;
  ID3D12Resource* work_ = nullptr;
  ID3D12Resource* soup_ = nullptr;
  ID3D12Resource* soup_uv_ = nullptr;
  ID3D12Resource* masks_ = nullptr;  // the mask pool: settings_.mask_slots slots of survey::kMaskSlotBytes
  ID3D12Resource* albedo_ = nullptr;          // the albedo tiles: settings_.albedo_tiles of survey::kAlbedoTileBytes
  ID3D12Resource* albedo_records_ = nullptr;  // per mesh record its albedo record: kRecords of 4 bytes
  ID3D12Resource* section_albedo_ = nullptr;  // the sections' albedo: section_slots_ of survey::kSectionBytes
  ID3D12Resource* records_ = nullptr;  // mesh records: kRecords of 8 bytes
  static constexpr uint32_t kRecords = 1u << 20;  // an instance's ID (24 bits) holds a record index
  ID3D12Resource* blas_ = nullptr;
  ID3D12Resource* scratch_ = nullptr;
  ID3D12Resource* survey_ = nullptr;
  ID3D12Resource* readback_ = nullptr;
  uint8_t* readback_bytes_ = nullptr;
  ID3D12Resource* bulk_ = nullptr;
  uint8_t* bulk_bytes_ = nullptr;
  ID3D12Resource* upload_ = nullptr;  // requests, kMaxRequests per slot
  uint8_t* upload_bytes_ = nullptr;
  ID3D12QueryHeap* timestamps_ = nullptr;  // pairs, a ring
  uint32_t next_query_ = 0;
  ID3D12DescriptorHeap* heap_ = nullptr;  // the depth's SRV for the check (a ring)
  uint32_t heap_next_ = 0;
  UINT heap_increment_ = 0;
  ID3D12RootSignature* instance_root_ = nullptr;
  ID3D12PipelineState* instance_pso_ = nullptr;
  ID3D12RootSignature* gather_root_ = nullptr;  // a scene's characters and props (scene_gather.hlsl)
  uint32_t last_scene_copies_ = 0;  // the copies the last scene read back left out (build 51)
  ID3D12PipelineState* gather_pso_ = nullptr;
  ID3D12RootSignature* check_root_ = nullptr;
  ID3D12PipelineState* check_clear_ = nullptr;
  ID3D12PipelineState* check_pso_ = nullptr;
  ID3D12PipelineState* check_sample_ = nullptr;
  // The check: its samples, View rows and origin (written at a base pass close, read at the present), our own list.
  static constexpr uint32_t kFrameViewBytes = 4352;  // View rows 0-159 at 0, the origin at 4096, then the samples
  // Characters' and props' instances: each list's in a block of a ring (kMaxDrawInstances at most a list), taken by
  // its view's scene once the list is submitted (docs/plan.md, "Stage 2 in game": frames by the View's contents).
  static constexpr uint32_t kMaxDrawsPerList = 4096, kMaxDrawInstances = 8192, kDrawRing = 8 * kMaxDrawInstances;
  // A block of the draw ring lives this many presents (our frames): the ring does not wrap twice within them, and a
  // scene takes no older block. By presents, not by the game's frame index, which each view counts on its own.
  static constexpr uint64_t kDrawBlockPresents = 8;
  static constexpr size_t kMaxDrawBlocks = 512;
  ID3D12Resource* draw_instances_ = nullptr;
  uint32_t draw_ring_next_ = 0;
  uint64_t draw_ring_lap_ = 0;  // the frame the ring last wrapped in
  std::vector<RingInfo> ring_info_;  // per instance of the draw ring (kDrawRing)
  // Notes of build 3 (7)'s guards and named checks in this log window, at most kGuardNotesPerWindow.
  uint32_t guard_notes_ = 0;
  static constexpr uint32_t kGuardNotesPerWindow = 6;
  // Notes of build 3 (7b)'s spikes of the sun's pass in this log window, at most kSpikeNotesPerWindow.
  uint32_t spike_notes_ = 0;
  static constexpr uint32_t kSpikeNotesPerWindow = 4;
  static constexpr double kCheckSuspectShare = 0.05;
  // The check's suspects in its record (depth_check.hlsl): their count at kSuspectsAt past its counters, then up to
  // kSuspects TLAS instance indices.
  static constexpr uint32_t kSuspectsAt = 384, kSuspects = 255;
  std::string DescribeRing(const RingInfo& r) const;

 public:
  // Build 3 (8): our buffers by name (as SetName gave them), and whose an address is for a GPU crash report: the
  // buffer, its offset, and in the BLAS pool or the soup the range's owner (an environment group's generation and
  // prefab, a character, a section); a few bytes past a buffer's end say so. Called from the crash report's thread:
  // owners only when the lock comes within a second.
  struct NamedBuffer {
    ID3D12Resource* resource;
    const wchar_t* name;
  };
  std::vector<NamedBuffer> NamedBuffers() const;
  std::string DescribeAddress(D3D12_GPU_VIRTUAL_ADDRESS va);

 private:
  static const char* PathName(uint8_t path);
  // Build 3 (7b): the sun's pass's times a present, a check started at a spike (SunPassTimed).
  PassTimes pass_times_;
  uint64_t last_spike_check_ = 0;  // our frame the last spike started a check in (0: never)
  static constexpr uint64_t kSpikeCheckFrames = 600;
  // Build 3 (7c): a first generation dropped as stale starts again no sooner than this many frames after it began.
  static constexpr uint64_t kStaleRetryFrames = 30;
  void SunPassTimed(double ms, uint64_t frame);
  static constexpr uint64_t kNoFrame = ~0ull;
  struct DrawBlock {
    uint32_t first = 0, count = 0;
    uint64_t view_key = 0;
    uint64_t submitted = 0;  // our frame its list was submitted in (kNoFrame: a batch's block whose list is not yet)
    uint64_t serial = 0;     // a batch's block: its source list's serial (0: a list processed in itself)
    uint64_t made = 0;       // our frame its instances were recorded in: blocks live kDrawBlockPresents from it
  };
  std::vector<DrawBlock> draw_blocks_;  // recorded lately, oldest first
  // Build 3 (5b): the draws of lists closed while no scene of their view was recorded, kept for its batch, by view;
  // and each such list by its serial: our frames it was kept and submitted in (kNoFrame: not yet), the queue.
  struct KeptDraws {
    uint64_t view_key = 0;
    uint32_t view_frame = 0xFFFFFFFFu;
    uint64_t kept = 0;  // our frame the first was kept
    std::vector<DrawRecord> draws;
    std::vector<uint64_t> serials;  // per draw: its list's
    FlatTable submitted_characters;  // (primitive, section) keys already staged in submitted lists of this view
  };
  std::vector<KeptDraws> kept_;
  static constexpr size_t kMaxKeptViews = 8;
  struct KeptList {
    uint64_t kept = 0, submitted = kNoFrame;
    uint32_t draws = 0;
    ID3D12CommandQueue* queue = nullptr;
  };
  std::unordered_map<uint64_t, KeptList> kept_lists_;
  uint64_t list_serial_ = 0;
  OwnList batch_own_;  // the present's batches
  // Build 3 (5b) after session 18: what the closes staged for the batches, in a ring: a slot is written once in
  // kStageLapPresents presents at most (a batch takes kept draws within kDrawBlockPresents, and the GPU runs it a few
  // frames later at most). A character's slot holds its section's bone rows as learned (kMaxBoneRows, 16 KB, until
  // then: the batch's counters bring them back a few frames later). Room for a load-in's first frames, when about 800
  // draws a frame are new (some 12 MB each), and for 16 presents of the deck's (about 2 MB each).
  static constexpr uint32_t kStageBytes = 96u << 20;
  static constexpr uint64_t kStageLapPresents = 2 * kDrawBlockPresents;
  ID3D12Resource* stage_ = nullptr;
  uint32_t stage_next_ = 0;
  uint64_t stage_lap_ = 0;     // the frame the ring last wrapped in
  uint32_t stage_stamp_ = 0;   // the last list's stamp (never 0: a slot never written holds 0)
  // Build 3 (5c): what the CPU writes for a batch (its instances' items, draws::InstanceItem), in an upload ring read
  // by the GPU in place, a piece written once in kStageLapPresents presents at most (as the staging ring). The deck's
  // batch takes about 35 KB.
  static constexpr uint32_t kBatchUploadBytes = 4u << 20;
  ID3D12Resource* batch_upload_ = nullptr;
  uint8_t* batch_upload_bytes_ = nullptr;
  uint32_t batch_upload_next_ = 0;
  uint64_t batch_upload_lap_ = 0;  // the frame the ring last wrapped in
  bool AllocateBatchUpload(uint32_t bytes, uint32_t* offset);  // 256-byte aligned; false when it went round too soon
  std::unordered_map<uint64_t, uint32_t> bone_rows_;  // by mesh section: the rows its bones' view holds
  // The newest View frame index of a list submitted (a base pass, characters and props), once one was read.
  uint32_t newest_view_frame_ = 0;
  bool view_frame_known_ = false;
  uint32_t check_region_ = 0xFFFFFFFFu;  // the scene region the last check traced
  uint32_t last_check_instances_ = 0;    // its instances (for the log)
  std::unordered_map<uint64_t, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO> draw_prebuilds_;  // by triangles
  // Masked sections' masks in the pool: per section its slot and the frame it was last copied (copied again every
  // kDrawMaskRefresh frames: the game streams finer mips in by replacing the texture).
  struct DrawMask {
    uint32_t slot = 0;
    uint64_t copied = 0;
  };
  std::unordered_map<uint64_t, DrawMask> draw_masks_;
  static constexpr uint64_t kDrawMaskRefresh = 600;
  static constexpr uint32_t kMaxDrawMasks = 512, kDrawMaskCopiesPerList = 8;
  // A character's or prop's section kept across frames (stage 2): its triangles in our soup and its BLAS. A prop's are
  // built once, and again after kPropRefreshFrames frames it is taken in (the game's buffer range may come to hold
  // another mesh); a character is skinned again and its BLAS refit every frame it is taken in, built again after
  // character_rebuild_frames of them. Counted in its own frames, not in presents: frame generation doubles those, and
  // a check with ours off would find every section due (session 15). Keyed by
  // the draw's section (its index range), for a character also by how many times that range was drawn before it in
  // the frame (two characters of one mesh, each in its own pose).
  struct Section {
    bool skinned = false;
    bool opaque = true;     // its BLAS was built opaque (no mask then)
    uint32_t triangles = 0;
    Range soup, blas;       // soup in triangles
    Range record;           // its mesh record (a 256-byte piece of records_)
    uint32_t albedo = 0xFFFFFFFFu;  // stage 4: its slot in section_albedo_ (none yet: ~0)
    uint64_t built = 0;     // the frame it was last built (0: never)
    uint32_t uses = 0;           // the frames it was taken in since it was last built
    uint32_t rebuild_after = 0;  // ... after how many it is due to be built again
    uint64_t last = 0;      // the draw frame (draw_frames_) it was last drawn in
    // Whether it ages in frames: the game casts with it, or it was last taken as a kind of non-caster wanted every frame
    // (EveryFrame). One taken for checks alone ages in checks: the check (check_serial_) it was last drawn in.
    bool caster = true;
    uint64_t last_check = 0;
    // The list that last built its BLAS (a draw slot and its use): until it is submitted no other list uses that BLAS
    // (the list may run after them on the GPU). They keep to the BLAS before it, `prior` (its opacity and triangle
    // count with it), refit in place or placed as it is, when it is of their draw's shape; a section built again goes
    // into a range of its own for that. The prior is freed once the building list has run.
    uint32_t build_slot = 0xFFFFFFFFu;
    uint64_t build_use = 0;
    Range prior;
    bool prior_opaque = true;
    uint32_t prior_triangles = 0;
    // The prebuild sizes of its BLAS's shape (its key in draw_prebuilds_), kept so that a refit asks no map.
    uint64_t prebuild_key = ~0ull;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild = {};
  };
  std::unordered_map<uint64_t, Section> sections_;
  // Build 3 (5d): a character's BLAS: the sections a batch takes from one list with one Primitive buffer, as casters
  // (each a section in sections_ for its triangles, by the character's key and its mesh section), a geometry a section
  // in the order of their mesh sections, built with updates allowed and refit once a frame; one instance. Its key: its
  // mesh sections and its occurrence among the frame's characters with the same ones (the game gives a character's
  // Primitive buffer another address every frame, session 24). Its signature (the sections' keys, triangle counts and
  // opacities) changes when a section comes, goes or changes: it is built again.
  struct Character {
    Range blas, prior;  // as a section's: the prior while a list not yet submitted builds `blas`
    uint64_t signature = 0, prior_signature = 0;
    uint32_t triangles = 0, sections = 0;
    uint64_t built = 0;  // our frame of its last build (0: never or undone)
    uint32_t uses = 0, rebuild_after = 0;
    uint32_t build_slot = kNoWord;
    uint64_t build_use = 0;
    uint64_t last = 0;  // draw_frames_ it was last taken in
    Range records;      // 8 bytes a geometry when any of its sections is masked (alpha.hlsli)
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild = {};  // for prebuild_signature
    uint64_t prebuild_signature = 0;
  };
  std::unordered_map<uint64_t, Character> characters_;
  void UndoCharacterBuild(Character& c, bool fresh);
  // Presents whose frame's draws were wanted: sections age in these, so they are kept while ours is off (draws are
  // then processed in a check's frame alone) and are all there when it is switched back on. Sections the game does not
  // cast with age in checks instead (check_serial_: a check's period of wanted non-casters, counted at its start):
  // dropped once kNonCasterUnseenChecks checks went by without them.
  uint64_t draw_frames_ = 0;
  uint64_t check_serial_ = 0;
  static constexpr uint64_t kNonCasterUnseenChecks = 2;
  // A build of a list that does not happen after all: the section's new range freed (now when `fresh`: never used),
  // its BLAS before freed (other lists and scenes may still read it), built when next drawn.
  void UndoBuild(Section& s, bool fresh);
  // Per frame and view (the draws' ViewKey): how many times each section range was drawn so far, a character's
  // occurrence, and the characters taken (Primitive buffer and section: the shadow passes and the base pass draw each
  // with the same Primitive buffer, docs/recon.md "The sun's shadow passes' draws"). The last kOccurrenceViews (lists
  // of two frames may close interleaved); a new view takes the oldest's tables, emptied (build 3 (5c): no allocation).
  struct Occurrences {
    uint64_t view_key = 0;  // the draws' ViewKey; when it was not read, our frame with the top bit set
    FlatTable counts;
    FlatTable taken;  // keys only
  };
  static constexpr size_t kOccurrenceViews = 4;
  std::vector<Occurrences> occurrence_views_;
  // Build 3 (5f): the batches' working vectors, kept between calls (under mutex_, one batch at a time), so that a
  // steady frame allocates nothing for them (session 21: allocations were about 1% of the RHI thread's samples).
  enum class DrawWork : uint8_t { kKeep, kBuild, kRefit };
  struct DrawItem {  // RecordDraws: a record taken (or a character's first), with its section and what its BLAS gets
    const DrawRecord* d = nullptr;
    Section* s = nullptr;
    Character* c = nullptr;  // build 3 (5d): a character's item (its sections are draw_members_)
    uint64_t key = 0;        // its section's, or its character's
    uint64_t serial = 0;     // its record's list
    uint32_t member_first = 0, member_count = 0, geometry_first = 0;  // a character's members and BLAS geometries
    bool skip = false;       // a character left out of this frame (decided after its members are known)
    DrawWork work = DrawWork::kKeep;
    uint32_t triangles = 0, instance_first = 0;
    uint32_t mask_record = 0;  // masked: its mask's record (its mask copied at a list's close: StageDraws)
    bool prior = false;   // refits or places the section's prior BLAS (its last build's list is not submitted)
    bool opaque = true;   // its BLAS's opacity: its instance's ID names a mesh record when it is not
    bool fresh = false;   // its BLAS range was allocated in this list (never used by the GPU yet)
    uint64_t taken = 0;   // a character: its identity in the frame's taken set
    Range scratch;
    D3D12_RAYTRACING_GEOMETRY_DESC desc = {};  // its one geometry (`inputs` points at it once the items stay put)
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
  };
  std::vector<DrawItem> draw_items_;
  struct DrawMember {  // RecordDraws (build 3 (5d)): a character's section: its geometry pass and its BLAS geometry
    const DrawRecord* d = nullptr;
    Section* s = nullptr;
    uint64_t key = 0, taken = 0;
    uint32_t item = 0, triangles = 0, mask_record = 0;
    bool opaque = true;
  };
  std::vector<DrawMember> draw_members_;
  std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> draw_geometries_;  // the characters' BLASes' geometries
  FlatTable draw_character_items_;  // a batch's characters: Primitive buffer -> its item + 1 (within the batch only)
  FlatTable stage_seen_;            // StageDrawsPrep: characters already staged in the current list
  std::vector<size_t> batch_order_;           // RecordKeptDraws: the kept draws, the submitted lists' first
  std::vector<DrawRecord> batch_records_;     // and those taken, in that order
  std::vector<uint64_t> batch_serials_;
  std::vector<DrawGroup> batch_groups_;
  std::vector<KeptDraws> kept_spare_;         // the vectors of views taken or dropped, emptied, for the next one kept
  void RecycleKept(KeptDraws& k);
  struct SceneItem {  // RecordScene: an environment group with its first instance and its table's offset
    const Group* g = nullptr;
    uint32_t first_instance = 0, table_offset = 0;
  };
  std::vector<SceneItem> scene_items_;
  static constexpr uint64_t kPropRefreshFrames = 600, kSectionUnseenFrames = 120;
  // DropSections walks every section and character: once in kSectionSweepPresents presents (session 25: every present
  // it was 0.5% of the RHI thread's samples), a section then dropped that many presents late at most.
  static constexpr uint32_t kSectionSweepPresents = 32;
  uint32_t presents_since_sweep_ = 0;
  // The scenes (stage 2), built at the sun's draws, one per view of a frame: the environment's instances and then
  // kSceneDrawSlots of characters and props in a region of scene_instances_, the TLAS over all of them in scene_tlas_
  // of the same region; the BLAS tables the CPU writes for the instance pass in a region of scene_tables_, taken from
  // free_table_regions_ and given back once the GPU is done with the list the scene was built in (its scene slot read
  // back). The characters and props are those of the lists submitted with the scene's view before the scene's own
  // list is (build 3 (2): Unreal may record the lighting before it submits a frame's character lists, session 15):
  // gathered (scene_gather.hlsl) from the draw ring by a table at kBlockTableAt in the scene's table region that
  // FillScene writes at that submission; the slots it does not fill hold inactive instances.
  static constexpr uint32_t kSceneRegions = 2, kSceneTableRegions = 6;
  static_assert(kSceneDrawSlots <= kMaxDrawInstances, "a scene region holds the environment and kMaxDrawInstances");
  static constexpr uint32_t kBlockTableBytes = static_cast<uint32_t>(16 + 16 * kMaxDrawBlocks);  // header, entries
  static constexpr uint32_t kBlockTableAt = (1u << 20) - ((kBlockTableBytes + 255) & ~255u);  // in kTableHalf
  // Before the block table, the slots the scene's Reset clears (RecordSectionAlbedo): kSceneResets, a uint each. The
  // environment's BLAS tables end before it.
  static constexpr uint32_t kSceneResets = 1024, kResetTableAt = kBlockTableAt - 4 * kSceneResets;
  // A scene's table filled now (its list being submitted, or ours about to be): the blocks of its view submitted so
  // far, its draws and total set.
  void FillScene(uint32_t region);
  ID3D12Resource* scene_instances_ = nullptr;
  ID3D12Resource* scene_tables_ = nullptr;
  uint8_t* scene_tables_bytes_ = nullptr;
  ID3D12Resource* scene_tlas_[kSceneRegions] = {};
  ID3D12Resource* scene_tlas_scratch_ = nullptr;
  uint32_t scene_capacity_ = 0;  // instances per scene region
  // The scene each region holds (a region is built again two scenes later), keyed by its view; the scene slot of the
  // list it was built in tells whether that list is submitted (its TLAS can be traced by a list of ours) and when the
  // GPU is done with its table region (given back then).
  struct Scene {
    uint64_t view_key = 0;
    uint32_t environment = 0, draws = 0, total = 0, groups = 0;  // draws, total: once filled
    uint32_t record = 0xFFFFFFFFu;
    uint64_t record_use = 0;
    uint64_t built = 0;  // our frame it was built in
    uint32_t serial = 0;  // build 61: its layout in layouts_
    uint32_t table_region = 0xFFFFFFFFu;  // its region of scene_tables_ (the block table at kBlockTableAt)
    bool filled = false;                  // its characters and props chosen (FillScene)
    // Build 3 (7), to name its instances: each environment group's first instance and fingerprint, and the blocks
    // of the draw ring gathered (their first ring index, count and first character and prop slot).
    std::vector<std::pair<uint32_t, uint64_t>> groups_at;
    struct Gathered {
      uint32_t first = 0, count = 0, at = 0;
    };
    std::vector<Gathered> gathered;
  };
  uint32_t late_notes_ = 0;  // late lists noted in this log window
  static constexpr uint32_t kLateNotesPerWindow = 4;
  Scene scenes_[kSceneRegions];
  uint32_t scene_next_ = 0;  // the region of the next scene
  std::vector<uint32_t> free_table_regions_;
  D3D12_GPU_VIRTUAL_ADDRESS env_globals_ = 0;  // the $Globals of the last base pass list submitted
  uint64_t slot_uses_ = 0;
  // Whether a scene slot's list has been submitted: its use has moved past kRecorded (or the slot was reused).
  bool Submitted(uint32_t slot, uint64_t use) const {
    return slot < slots_.size() && (slots_[slot].use != use || slots_[slot].state != SlotState::kRecorded);
  }
  // Whether a scene's list has run, or is submitted to `queue` (so that a list submitted to it now runs after it). A
  // scene whose list never runs is cleared (ResetLocked): a slot used again means that its list ran.
  bool SceneReady(const Scene& scene, ID3D12CommandQueue* queue) const {
    if (scene.record >= slots_.size()) return false;
    const Slot& s = slots_[scene.record];
    if (s.use != scene.record_use || s.state == SlotState::kFree) return true;
    return s.state != SlotState::kRecorded && s.queue == queue;
  }
  // The check's sample (at a base pass close), traced at a present once its list is submitted (AtPresent); dropped
  // when that does not happen within kCheckWaitFrames. With no sun's scene of its view within kCheckOwnScenePresents
  // of its submission, it builds its own (its blocks live kDrawBlockPresents).
  struct PendingCheck {
    bool sampled = false;
    uint64_t view_key = 0, sampled_frame = 0;  // the sample's view (its ViewKey), and our frame then
    uint32_t view_frame = 0xFFFFFFFFu;         // its View_StateFrameIndex
    uint32_t samples_x = 0, samples_y = 0, step = 1;
    ID3D12CommandQueue* queue = nullptr;  // the queue its list was submitted to (null: not yet)
    uint64_t submitted_frame = 0;         // our frame then
  };
  static constexpr uint64_t kCheckWaitFrames = 240, kCheckOwnScenePresents = 4;
  static_assert(kCheckOwnScenePresents < kDrawBlockPresents, "the blocks of a check's view live until it builds");
  ID3D12Resource* check_frame_ = nullptr;
  uint32_t check_frame_bytes_ = 0;
  PendingCheck pending_check_;
  OwnList check_own_;  // the check's list
  uint32_t copies_bytes_ = 0, work_bytes_ = 0, soup_triangles_ = 0;
  uint32_t mask_slots_ = 0;  // Settings::mask_slots, the pool's slots
  uint32_t albedo_tiles_ = 0;  // Settings::albedo_tiles
  uint32_t section_slots_ = 0;  // Settings::albedo_sections
  uint64_t blas_bytes_ = 0, scratch_bytes_ = 0;
  Allocator copies_alloc_, work_alloc_, soup_alloc_, blas_alloc_, scratch_alloc_, bulk_alloc_;
  Allocator mask_alloc_;  // pool slots, 256 "bytes" each: rounds take kMaskClaims in one piece and give back each
  Allocator albedo_alloc_;  // the same for the albedo tiles
  Allocator section_alloc_;  // the sections' albedo slots, 256 "bytes" each
  // Stage 4: slots taken by a new section since the last scene (cleared by the next scene's Reset, kSceneResets at
  // most a scene); the samplings so far (their cells: survey::SectionSampleCell); the Reset and Finalize pipelines.
  std::vector<uint32_t> section_resets_;
  uint32_t section_samplings_ = 0;
  ID3D12RootSignature* section_root_ = nullptr;
  ID3D12PipelineState* section_reset_pso_ = nullptr;
  ID3D12PipelineState* section_finalize_pso_ = nullptr;
  // A section's albedo record (survey::kAlbedoSection | its slot), its slot taken now if it has none; 0 without room.
  uint32_t SectionAlbedoRecord(Section& s);
  // At a scene's build (RecordScene): new slots cleared, then every slot's sums since the last one taken into its
  // average (section_albedo.hlsl), with `table_region` the scene's (its reset list).
  void RecordSectionAlbedo(ID3D12GraphicsCommandList* list, ListWork* work, uint32_t table_region);
  Allocator records_alloc_;
  ID3D12RootSignature* records_root_ = nullptr;
  ID3D12PipelineState* records_pso_ = nullptr;
  static constexpr uint32_t kLodHierarchyFlag = 2;  // PrimitiveInfo +12: the prefab's meshes have the hierarchy
  // A size or decode goes to the shadow mesh passes once it has waited this long for a base pass (and, without texture
  // coordinates there, stuck_frames). They are surveyed for it only while a shadow pass drew its group lately
  // (kShadowSeenFrames: the surveys of every dispatch tell) and it is younger than twice stuck_frames; else only at
  // the surveys of every dispatch (sessions 32 and 33: surveyed for any waiting request, 5,000-7,000 surveys in 10 s
  // while walking, 0.1-0.15 ms a frame).
  static constexpr uint64_t kShadowAfterFrames = 30;
  static constexpr uint64_t kShadowSeenFrames = 240;
  static constexpr uint32_t kCaptureRoundsPerClose = 4;  // per kind
  static constexpr uint64_t kCaptureSeenFrames = 300;  // a group gets rounds while a survey of its pass found it lately
  static constexpr uint64_t kCaptureRoundFrames = 10;  // after a round that claimed something
  static constexpr uint64_t kCaptureRetryFrames = 1;   // after one that claimed nothing: in the next list
  static constexpr uint32_t kCaptureEmptyRounds = 16;  // in a row (twice round the game's eight lists), then idle
  static constexpr uint64_t kCaptureIdleFrames = 120;
  // Per capture kind (masks, albedo): the lists with dispatches of its pass closed in this frame so far, and in the
  // last frame that had any (at least 1).
  struct CaptureCloses {
    uint64_t frame = ~0ull;
    uint32_t count = 0, lists = 1;
  };
  CaptureCloses capture_closes_[2];
  StatusWords copy_words_, work_words_;
  uint32_t next_ticket_ = 1, next_serial_ = 1;
  uint64_t next_submit_order_ = 0;
  std::vector<uint32_t> ready_slots_;  // at a present: the slots whose fences passed, in submission order
  std::vector<Slot> slots_;
  uint32_t next_slot_ = 0;
  std::unordered_map<ID3D12CommandQueue*, Queue> queues_;
  std::unordered_map<uint64_t, Group> groups_;
  std::unordered_map<uint32_t, uint64_t> globals_;  // global slot -> the group last seen there
  // Build 50: the groups kept out of their slots at the last present's sweep, and whether a group's work waited for
  // room since (NoRoom: a kept group then goes).
  uint32_t kept_groups_ = 0;
  bool short_of_room_ = false;
  // Build 61 (NoteFit): the last scenes' layouts by serial (a judgement is read 8 records after it traced its scene,
  // and kSceneRegions are rebuilt every frame); the last judgement read that did not fit; the watch (the base pass
  // surveyed every frame) from and until; the last judgement read; the last frames whose base pass surveys were read
  // (a ring, as recorded).
  static constexpr uint32_t kLayouts = 32;
  static constexpr uint64_t kDrawnWindow = 64, kDrawnMargin = 16, kWatchFrames = 64, kAbsentFrames = 24;
  struct Layout {
    uint32_t serial = 0, environment = 0;  // serial 0: none
    std::vector<std::pair<uint32_t, uint64_t>> groups_at;  // each group's first instance (rising), its fingerprint
  };
  Layout layouts_[kLayouts];
  uint32_t scene_serial_ = 0;
  uint64_t last_unfit_ = 0, watch_from_ = 0, watch_until_ = 0, last_fit_record_ = ~0ull;
  uint32_t last_verdict_ = 0;  // build 63: the newest judgement's read (NoteFit), 0 fits
  uint64_t last_cut_ = 0;      // build 63: frame_ at the last NoteCut
  static constexpr uint32_t kSurveyedFrames = 64;
  uint64_t surveyed_[kSurveyedFrames] = {};
  uint32_t surveyed_next_ = 0;
  uint64_t frame_ = 0;
  uint32_t builds_this_frame_ = 0, most_builds_ = 0;  // most_builds_: in a frame of this log window
  uint64_t triangles_this_frame_ = 0;
  std::atomic<bool> wants_[kPassKinds] = {};
  std::atomic<bool> check_wanted_{false};
  std::atomic<bool> draws_wanted_{false};
  std::atomic<bool> noncasters_wanted_{false};
  std::atomic<bool> noncaster_props_wanted_{false};
  std::atomic<bool> noncaster_skinned_wanted_{false};
  std::atomic<bool> noncaster_skinned_cast_{false};
  // The first View frame index a check may sample since it was asked for: two past the newest submitted then, so
  // that every list of that frame closed with the non-casters wanted. kNoWord: none asked, or frames not known.
  uint32_t check_first_frame_ = 0xFFFFFFFFu;
  std::atomic<bool> scene_on_{true};
  bool base_surveys_ = true;  // the next closes survey their base pass dispatches (else only their depth is kept)
  bool masked_surveys_ = true;  // the next closes survey their masked prepass dispatches (rounds due, or every)
  bool albedo_surveys_ = true;  // ... and their base pass dispatches' materials
  bool check_recorded_ = false;  // one check in flight at a time (sampled, or recorded at the present)
  Stats stats_, reported_;
  uint64_t reported_frame_ = 0;
  // The window's wall clock at its last report: the frame's own time a present (the whole frame, the game's work and
  // ours, as PresentMon's frame time; CLAUDE.md, "judge a cost by the whole frame").
  std::chrono::steady_clock::time_point reported_time_{};
  std::vector<std::string> notes_;
  uint32_t notes_dropped_ = 0;
  std::vector<CheckResult> checks_;
};

}  // namespace ff7rt::capture
