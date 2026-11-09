// Our passes at the game's environment passes (game_survey.hlsl): survey a dispatch's referenced rendering groups
// through the game's own descriptors and copy the arrays the capture asked for into our arena. The root signature of
// each pass kind repeats the game's declarations (game_passes.hpp): one descriptor table per game resource, in
// PassResources order, set to the game's descriptors of that dispatch.
// SPDX-License-Identifier: MIT

#pragma once

#include <d3d12.h>

#include <cstdint>
#include <string>

#include "game_passes.hpp"

namespace ff7rt::survey {

constexpr uint32_t kElements = 64;
constexpr uint32_t kMaxRequests = 32;
constexpr uint32_t kRecordBytes = 64 + kElements * 64 + kMaxRequests * 32;  // one dispatch's survey record
constexpr uint32_t kRecordStride = 8192;                                    // records sit this far apart
constexpr uint32_t kRequestBytes = 64;

// Arrays after the control points, per kind (game_survey.hlsl ARRAYS), and their dwords per element.
uint32_t ArrayCount(PassKind kind);
uint32_t DwordsPerElement(PassKind kind, uint32_t array);  // array 0 = the control points

// The game's descriptors and constant buffers of one dispatch.
struct GameBindings {
  PassKind kind = PassKind::kNone;
  D3D12_GPU_DESCRIPTOR_HANDLE tables[12] = {};  // per resource of the kind, PassResources order
  D3D12_GPU_VIRTUAL_ADDRESS globals = 0;       // $Globals (b0)
  D3D12_GPU_VIRTUAL_ADDRESS groups = 0;        // MassiveEnvironmentRenderingGroups (b2), base pass only
};

// Our side: the survey buffer (UAV) and this dispatch's record in it, the arena (UAV) and the requests (kRequestBytes
// each, in a buffer readable as a root SRV): copy requests at the culling-chain passes, decode requests at the base
// pass (which also writes the soup).
struct Outputs {
  D3D12_GPU_VIRTUAL_ADDRESS survey = 0;
  uint32_t survey_offset = 0;
  D3D12_GPU_VIRTUAL_ADDRESS arena = 0;
  uint32_t arena_bytes = 0;
  D3D12_GPU_VIRTUAL_ADDRESS requests = 0;
  uint32_t request_count = 0;
  uint32_t list_capacity = 1u << 20;         // most work entries scanned
  D3D12_GPU_VIRTUAL_ADDRESS soup = 0;        // base pass: 36 bytes a triangle
  D3D12_GPU_VIRTUAL_ADDRESS soup_uv = 0;     // base pass: 12 bytes a triangle, the same slots (three half2 UVs)
  uint32_t soup_triangles = 0;               // their size
  uint32_t max_meshes = 0, max_entries = 0;  // base pass: the largest mesh and entry counts among the requests
};

bool Initialize(ID3D12Device* device, std::string* error);
bool ready();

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
// and entry offsets), mode 2 places them (mesh bases) and decodes them into the soup from soup_first on. Arena
// offsets of the cut's runs and entries and of the decode's own arrays.
struct DecodeRequest {
  uint64_t fingerprint = 0;
  uint32_t mode = 0, status_word = 0, ticket = 0;  // the status word and ticket as for copy requests
  uint32_t runs = 0, entries = 0, mesh_triangles = 0, entry_offsets = 0, mesh_base = 0;
  uint32_t soup_first = 0, soup_triangles = 0, mesh_count = 0, entry_count = 0;
};
void WriteDecodeRequest(void* destination, const DecodeRequest& request);

struct ElementInfo {
  bool referenced = false;
  uint64_t fingerprint = 0;
  uint32_t count[5] = {}, stride[5] = {};  // per array, control points first
  uint64_t mips_hash = 0;                  // culling pass: the resident mips
  float origin[3] = {};                    // base pass: RenderDataPositions
};

struct SurveyRecord {
  PassKind kind = PassKind::kNone;
  uint32_t work_count = 0, scanned = 0, past_elements = 0, group_base = 0, count_index = 0;
  ElementInfo elements[kElements];
  uint32_t request_element[kMaxRequests] = {}, request_status[kMaxRequests] = {};
  uint32_t request_counters[kMaxRequests][4] = {};  // base pass decode requests: decode_core.hlsli's counters
};

// Request status codes.
enum : uint32_t { kNotHere = 0, kCopied = 1, kSizesDiffer = 2, kAlreadyDone = 3, kOutOfArena = 4 };

bool Parse(const void* bytes, uint32_t request_count, SurveyRecord* record);

// The fingerprint game_survey.hlsl computes, on the CPU: `control_points` holds `count` records of `stride` bytes.
uint64_t Fingerprint(const void* control_points, uint32_t count, uint32_t stride);

void Shutdown();

}  // namespace ff7rt::survey
