// Our passes at the game's environment passes (game_survey.hlsl): survey a dispatch's referenced rendering groups
// through the game's own descriptors and copy the arrays the capture asked for into our arena. The root signature of
// each pass kind repeats the game's declarations (game_passes.hpp): one descriptor table per game resource, in
// PassResources order, set to the game's descriptors of that dispatch.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "capture/game_passes.hpp"

namespace ff7rt::survey {

constexpr uint32_t kElements = 64;
constexpr uint32_t kBatchGroups = 128;  // the most groups the game's tables take for one batch (its constants' size)
constexpr uint32_t kMaxRequests = 32;
constexpr uint32_t kUvTile = 131072;  // triangles per temporary UV buffer, at most 1.5 MiB per pending decode
constexpr uint32_t kRangesAt = 64 + kElements * 64 + kMaxRequests * 32;
constexpr uint32_t kRecordBytes = kRangesAt + kMaxRequests * 20;  // including optional vertex ranges
constexpr uint32_t kRecordStride = 8192;                          // records sit this far apart
constexpr uint32_t kRequestBytes = 64;

// A generation being built, for the culling passes to compare the resident mips with the copy it was cut from (`mips`,
// the copy's offset in the arena, of `meshes`): the meshes that lost the mip it takes are counted in the group's
// element (ElementInfo::lost), and a decode of this frame is refused by its ticket in its status word. The ticket
// belongs to a single work status word: reusing the word for another request cannot inherit its rejection. kNoDecode:
// the generation has no decode on offer.
struct ResidencyWatch {
  static constexpr uint32_t kNoDecode = 0xFFFFFFFFu;
  uint64_t fingerprint = 0;
  uint32_t mips = 0, meshes = 0, status_word = kNoDecode, ticket = 0;
};
static_assert(sizeof(ResidencyWatch) == 24);
constexpr uint32_t kWatchOffset = kMaxRequests * kRequestBytes;

// Where a group's triangles lie in the soup: in one piece of it, or shared out between several where none is long
// enough, each mesh whole in one (soup_map.hlsli). Per piece its first triangle within the group and where that one
// lies.
constexpr uint32_t kSoupPieces = 8;
struct SoupMap {
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  struct Piece {
    uint32_t first = kNone, at = 0;
  } pieces[kSoupPieces];
  // The slot in the soup of the group's triangle `triangle`.
  uint32_t At(uint32_t triangle) const {
    uint32_t i = 0;
    while (i + 1 < kSoupPieces && pieces[i + 1].first <= triangle) ++i;
    return pieces[i].at + (triangle - pieces[i].first);
  }
};
static_assert(sizeof(SoupMap) == 8 * kSoupPieces);
// The decode requests' maps, in their order: where a culling pass, which has none, has its watches.
constexpr uint32_t kSoupMapsOffset = kWatchOffset;
constexpr uint32_t kDecodeRequestBytes = kSoupMapsOffset + kMaxRequests * sizeof(SoupMap);

// Arrays after the control points, per kind (game_survey.hlsl ARRAYS), and their dwords per element.
uint32_t ArrayCount(PassKind kind);
uint32_t DwordsPerElement(PassKind kind, uint32_t array);  // array 0 = the control points

// The game's descriptors and constant buffers of one dispatch.
struct GameBindings {
  PassKind kind = PassKind::kNone;
  D3D12_GPU_DESCRIPTOR_HANDLE tables[12] = {};  // per resource of the kind, PassResources order
  D3D12_GPU_VIRTUAL_ADDRESS globals = 0;        // $Globals (b0)
  D3D12_GPU_VIRTUAL_ADDRESS groups = 0;         // b2: base pass MassiveEnvironmentRenderingGroups, masked prepass
                                                // and shadow mesh passes MassiveEnvironmentCullingGroups (the
                                                // culling pass's too: the groups' origins)
  uint32_t uv_sets = 0;  // half2 entries per vertex at the original draw. Zero for unknown or unbound.
  D3D12_GPU_VIRTUAL_ADDRESS pixel_globals = 0;  // masked prepass and albedo: the pixel shader's own $Globals
  // The groups the game's tables hold for this batch, drawn or not, by its own constants (0: not known, those its work
  // list references alone). Every element below it is read: never more than the game says.
  uint32_t held = 0;
};

// Our side: the survey buffer (UAV) and this dispatch's record in it, the arena (UAV) and the requests (kRequestBytes
// each, in a buffer readable as a root SRV): copy requests at the culling-chain passes, decode requests at the base
// pass (which also writes the soup).
struct Outputs {
  uint32_t residency_offset = 0, residency_bytes = 0;  // rejection tickets after the survey records
  uint32_t watch_count = 0;                            // culling only, appended after kMaxRequests request records
  bool owned_uv = false;       // close only: switches to a private descriptor heap, invalidate the caller's heap cache
  bool inspect_views = false;  // diagnostic: no game UV descriptor access, report the indices that would be read
  bool split_decode = false;   // GPU reports: separate index, position, UV read and publish steps
  ID3D12Resource* checkpoint_source = nullptr;
  ID3D12Resource* checkpoint_target = nullptr;
  D3D12_GPU_VIRTUAL_ADDRESS survey = 0;
  uint32_t survey_offset = 0;
  D3D12_GPU_VIRTUAL_ADDRESS arena = 0;
  uint32_t arena_bytes = 0;
  D3D12_GPU_VIRTUAL_ADDRESS requests = 0;
  uint32_t request_count = 0;
  uint32_t list_capacity = 1u << 20;      // most work entries scanned
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;     // base pass: 36 bytes a triangle
  D3D12_GPU_VIRTUAL_ADDRESS soup_uv = 0;  // base pass: 12 bytes a triangle, the same slots (three half2 UVs)
  D3D12_GPU_VIRTUAL_ADDRESS masks = 0;    // masked prepass: the mask pool (kMaskSlotBytes a slot)
  D3D12_GPU_VIRTUAL_ADDRESS albedo = 0;   // albedo: the tile pool (kAlbedoTileBytes a tile)
  uint32_t soup_triangles = 0;            // their size
  uint32_t max_meshes = 0;                // largest Size
  uint32_t decode_triangles[kMaxRequests] = {}, uv_stage[kMaxRequests] = {};
  bool wind_map[kMaxRequests] = {};
  uint32_t decode_entries[kMaxRequests] = {};  // per request, zero for Size
  // Base pass decode (build 3 (7c)): our copies, read for the requests' cull data (a root SRV: set with the soup).
  D3D12_GPU_VIRTUAL_ADDRESS copies = 0;
  uint32_t copies_bytes = 0;
};

constexpr uint32_t kOwnedUvCount = 8175616;  // Chapter 12, group 356869a438b3cbf8
bool Initialize(ID3D12Device* device, std::string* error, bool owned_uv = false, bool wind_map = false);
bool ready();
bool OwnedUvsInVideoMemory();

// Records Clear, Mark and Describe, then the requests with UAV barriers between, on the command list whose descriptor
// heap holds the game's tables: copy requests (Copy, Finish), or at the base pass with a soup given, decode requests
// (Size, Place, Decode, DecodeFinish). Leaves our root signature and pipeline bound: the caller puts the game's state
// back.
void Record(ID3D12GraphicsCommandList* list, const GameBindings& game, const Outputs& out);

// A copy request: the group's fingerprint, which arrays (bit a; 0 = the control points), a status word in the arena
// and the request's ticket (never 0: the pass stores it in the word once the request is done, and skips a request
// whose word holds its ticket), and per array its destination in the arena and its expected element count.
void WriteRequest(void* destination, uint64_t fingerprint, uint32_t mask, uint32_t status_word, uint32_t ticket,
                  const uint32_t* destinations, const uint32_t* expected_counts);

// A base pass decode request (game_survey.hlsl, "Base pass only"): mode 1 sizes the group's meshes (mesh triangles
// and entry offsets), mode 2 places them (mesh bases) and decodes them into the soup where its map says. Arena
// offsets of the cut's runs and entries and of the decode's own arrays; and our copy of the group's cull data (build 3
// (7c): the meshlets' bounds the decode checks each vertex against; cull_count 0: none).
struct DecodeRequest {
  uint64_t fingerprint = 0;
  uint32_t mode = 0, status_word = 0, ticket = 0;  // the status word and ticket as for copy requests
  uint32_t runs = 0, entries = 0, mesh_triangles = 0, entry_offsets = 0, mesh_base = 0;
  SoupMap soup;
  uint32_t soup_triangles = 0, mesh_count = 0, entry_count = 0;
  uint32_t uv_stage = 0;                   // split only: offset in the arena for min(soup_triangles, kUvTile) triples
  uint32_t wind_map = 0;                   // optional generation-owned compact index triples in the arena
  uint32_t cull_data = 0, cull_count = 0;  // in our copies: offset, meshlets
};
// Append to the mapped request region (kDecodeRequestBytes) and its dispatch plan together. The caller reserves one
// free slot.
void AddDecodeRequest(void* requests, Outputs& out, const DecodeRequest& request);

struct DecodeGrid {
  uint32_t x, y;
};
constexpr DecodeGrid GridFor(uint32_t entries) {
  // Balance rows so the final row wastes fewer than y groups even just over the 65535-group limit.
  if (entries == 0) return {};
  const uint32_t rows = 1 + (entries - 1) / 65535;
  return {1 + (entries - 1) / rows, rows};
}

// Masks (game_survey.hlsl, "Masks"): one request per group a round, at the masked prepass. The group's table holds
// kMaskMaterials records then kMaskMaterials copied sizes in the arena, zeroed together. The
// round may use pool slots first_slot to first_slot + capacity - 1, of `slots` in the pool.
constexpr uint32_t kMaskMaterials = 4096;
constexpr uint32_t kMaskTableWords = 2 * kMaskMaterials;
constexpr uint32_t kMaskClaims = 64;
constexpr uint32_t kMaskListBytes = 16 + kMaskClaims * 16;  // four counters, claims, new records, old records
constexpr uint32_t kMaskSlotBytes = 32768;                  // 512 x 512 bits
constexpr uint32_t kMaskOpaque = 0x40000000u, kMaskTransparent = 0x40000001u, kMaskClaimed = 0x80000000u,
                   kMaskMasked = 0xC0000000u;  // masked | (height - 1) << 21 | (width - 1) << 12 | slot
struct MaskRequest {
  uint64_t fingerprint = 0;
  uint32_t status_word = 0, ticket = 0;  // as for copy requests
  uint32_t table = 0, list = 0, first_slot = 0, slots = 0, capacity = kMaskClaims;
  bool foliage = false;  // the pool has space for native grass opacity after the lamp patterns
};
void WriteMaskRequest(void* destination, const MaskRequest& request);

// Albedo (game_survey.hlsl, "Albedo"; stage 4): one request per group a round, at a base pass dispatch whose pixel
// shader binds the materials (PassKind::kAlbedo), laid out as the mask requests: the group's table holds
// kAlbedoMaterials records in the arena, the round's list kAlbedoListBytes, the round may use pool tiles first_tile to
// first_tile + capacity - 1, of `tiles` in the pool. A tile is kAlbedoSide x kAlbedoSide texels, each the base
// colour sRGB-encoded (8 bits a channel) and metallic in the top 8 bits.
constexpr uint32_t kAlbedoMaterials = 4096;
constexpr uint32_t kAlbedoClaims = 64;
constexpr uint32_t kAlbedoListBytes = 16 + kAlbedoClaims * 12;
constexpr uint32_t kAlbedoSide = 64;
constexpr uint32_t kAlbedoTileBytes = kAlbedoSide * kAlbedoSide * 4;
constexpr uint32_t kAlbedoClaimed = 0x80000000u, kAlbedoNone = 0x40000000u,
                   kAlbedoTile = 0xC0000000u;  // a tile: kAlbedoTile | tile
// A mesh's albedo record without a tile (0 or kAlbedoNone) carrying the colour learned where the game shows the mesh:
// this bit, three 9-bit square-root coded channels in bits 0-26 (src/geometry/learned_albedo.hlsli).
constexpr uint32_t kAlbedoLearned = 0x20000000u;
struct AlbedoRequest {
  uint64_t fingerprint = 0;
  uint32_t status_word = 0, ticket = 0;  // as for copy requests
  uint32_t table = 0, list = 0, first_tile = 0, tiles = 0, capacity = kAlbedoClaims;
};
void WriteAlbedoRequest(void* destination, const AlbedoRequest& request);
// The characters' and props' sections (section_albedo.hlsli): a section's albedo record is kAlbedoSection | its slot
// (kind 2 in AlbedoRecords, where a claim in flight never goes), a slot kSectionBytes (64):
//   +0..15:  albedo average (float3, linear) and weight (float)
//   +16..31: albedo frame sums (uint3 at 1 / kSectionSumScale) and count
//   +32..47: emissive average (float3, linear absolute nits) and weight (float)
//   +48..63: emissive frame sums (uint3 at 1 / kEmissiveSumScale) and count
// A view's frame samples one cell of a kSectionGrid x kSectionGrid grid for albedo (SectionSampleCell), and one cell
// of a kEmissiveGrid x kEmissiveGrid grid for pre-lamp SceneColor emissive (SectionEmissiveCell).
constexpr uint32_t kAlbedoSection = 0x80000000u;
constexpr uint32_t kSectionBytes = 64, kSectionSumScale = 1024, kSectionWeightCap = 16384, kSectionGrid = 16;
constexpr uint32_t kEmissiveSumScale = 16, kEmissiveWeightCap = 4096, kEmissiveGrid = 4;
// A sample's emissive at most (nits; section_albedo.hlsl's): no section's glow is brighter, its running mean never
// steps past a frame's mean (Finalize).
constexpr float kEmissiveMaxSample = 2000;
// The cell (x | y << 8) a view's `n`th sampling takes: n's low 8 bits reversed, so each run of frames spreads over the
// grid and every 256 cover it.
constexpr uint32_t SectionSampleCell(uint32_t n) {
  uint32_t r = 0;
  for (uint32_t b = 0; b < 8; ++b) r |= ((n >> b) & 1u) << (7 - b);
  return (r & 15u) | (r >> 4) << 8;
}
// 4x4 bit-reversed sub-pixel cell (x | y << 8) for emissive sampling: covers all 16 sub-pixels every 16 frames.
constexpr uint32_t SectionEmissiveCell(uint32_t n) {
  const uint32_t x = ((n & 1u) << 1) | ((n >> 2) & 1u);
  const uint32_t y = ((n >> 1) & 1u) << 1 | ((n >> 3) & 1u);
  return x | (y << 8);
}
constexpr uint32_t kNoSampleCell = 0xFFFFFFFFu;

struct ElementInfo {
  bool held = false;        // described: in the batch (GameBindings::held), or referenced
  bool referenced = false;  // by the dispatch's work list: the game draws it (or it has passed so far)
  uint64_t fingerprint = 0;
  uint32_t count[5] = {}, stride[5] = {};  // per array, control points first
  uint64_t mips_hash = 0;                  // culling pass: the resident mips
  bool watched = false;                    // ... a watch was on the group
  uint32_t lost = 0;                       // ... the meshes that lost the mip its generation takes
  float origin[3] = {};                    // base pass: RenderDataPositions
  uint32_t first_mask_slot = 0;            // masked prepass: RenderDataCounters.z
};

struct VertexRange {
  uint32_t inverted_first = 0, first_end = 0, end = 0, first_hash = 0, verified_uvs = 0;
  // WindMap uses these five words instead of the mutually exclusive UV diagnostic.
  bool WallMapMatches() const {
    return inverted_first == 59935 && first_end == 0x73100871 && end == 0xadf275f1 && first_hash == 0x7e2c7c80 &&
           verified_uvs == 0x87cf80ca;
  }
};
static_assert(kRecordBytes == kRangesAt + sizeof(VertexRange) * kMaxRequests && kRecordBytes <= kRecordStride);

struct SurveyRecord {
  uint32_t wind[4] = {};  // +48: sample statistics (mode 5) or three checksums and publication state (7/8)
  VertexRange vertices[kMaxRequests];
  PassKind kind = PassKind::kNone;
  uint32_t work_count = 0, scanned = 0, past_elements = 0, group_base = 0, count_index = 0;
  float lod_scale = 0;   // main culling pass, LODParameters.x
  float least_size = 0;  // culling pass: the least size on screen it keeps (recon.md; 0: not one this pass gives)
  ElementInfo elements[kElements];
  uint32_t request_element[kMaxRequests] = {}, request_status[kMaxRequests] = {};
  uint32_t request_counters[kMaxRequests][6] = {};  // base pass decode requests: decode_core.hlsli's counters
};

// Request status codes.
enum : uint32_t {
  kNotHere = 0,
  kCopied = 1,
  kSizesDiffer = 2,
  kAlreadyDone = 3,
  kOutOfArena = 4,
  kResidencyChanged = 5
};

bool Parse(const void* bytes, uint32_t request_count, SurveyRecord* record);

// The fingerprint game_survey.hlsl computes, on the CPU: `control_points` holds `count` records of `stride` bytes.
uint64_t Fingerprint(const void* control_points, uint32_t count, uint32_t stride);

void Shutdown();

}  // namespace ff7rt::survey
