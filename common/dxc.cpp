// SPDX-License-Identifier: MIT

#include "common/dxc.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d12shader.h>
#include <dxcapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "DxilHash.h"
#include "common/background.hpp"

namespace ff7r {
namespace {

template <typename T>
struct ComPtr {
  T* p = nullptr;
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ~ComPtr() {
    if (p) p->Release();
  }
  T** operator&() { return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

using CreateInstanceProc = long(__stdcall*)(const void* clsid, const void* iid, void** object);

uint64_t NsSince(std::chrono::steady_clock::time_point start) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count());
}

// --- What containers answered, remembered (dxc.hpp, above Dxc's questions) -----------------------------------------

struct Question {
  uint64_t digest[2] = {};  // the container's (ContainerDigest)
  uint64_t what = 0;        // the question: its kind, its names and the dxcompiler build asked (WhatOf, WhatOfName)
  bool operator==(const Question& o) const {
    return digest[0] == o.digest[0] && digest[1] == o.digest[1] && what == o.what;
  }
};
struct QuestionHash {  // a digest's bits are as good as a hash's
  size_t operator()(const Question& q) const { return static_cast<size_t>(q.digest[0] ^ q.what); }
};
struct Answer {
  bool ok = false;
  std::vector<uint32_t> words;  // what the question's outputs are filled from (none for a name's search)
};

// Never destroyed: a callback of the game's may still ask while the process ends.
struct Memory {
  std::atomic<bool> on{true};
  std::shared_mutex mutex;
  std::unordered_map<Question, Answer, QuestionHash> answers;  // Dxc's questions' and ContainsName's
  std::atomic<uint64_t> asked{0}, remembered{0}, parses{0}, parse_ns{0};
  std::atomic<uint64_t> names_asked{0}, names_remembered{0}, searches{0}, search_ns{0};
  // KeepAnswers' file (empty: none) and, under `mutex`: the length of its header and whole batches, where the next
  // batch goes (0: the file is written afresh, from its header), and the answers remembered since that are not in it
  // yet, as its records.
  std::filesystem::path store;
  uint64_t whole = 0;
  std::string unwritten;
  uint32_t unwritten_count = 0;
  bool write_posted = false;  // a WriteAnswers is posted that has not yet taken `unwritten`
  std::atomic<uint64_t> kept_read{0}, kept_written{0}, failed_writes{0};
};
Memory& TheMemory() {
  static Memory* const memory = new Memory;
  return *memory;
}

constexpr uint8_t kAskResources = 1, kAskConstants = 2, kAskGroup = 3, kAskName = 4, kAskFunction = 5, kAskText = 6;
constexpr uint64_t kFnvBasis = 0xCBF29CE484222325ull;

uint64_t Fnv(uint64_t h, const void* data, size_t n) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < n; ++i) h = (h ^ bytes[i]) * 0x100000001B3ull;
  return h;
}

// A reflection question's kind, the dxcompiler build asked (Dxc::build_) and its names as one number: FNV-1a over
// them, each name with its terminator (so "a", "bc" is not "ab", "c").
uint64_t WhatOf(uint8_t kind, uint64_t build, const char* first, const char* const* names, size_t count) {
  uint64_t h = Fnv(Fnv(kFnvBasis, &kind, 1), &build, sizeof(build));
  if (first != nullptr) h = Fnv(h, first, strlen(first) + 1);
  for (size_t i = 0; i < count; ++i) h = Fnv(h, names[i], strlen(names[i]) + 1);
  return h;
}

// ContainsName's and ContainsFunction's questions: the kind and the name (a search is no dxcompiler's).
uint64_t WhatOfName(uint8_t kind, std::string_view name) {
  return Fnv(Fnv(Fnv(kFnvBasis, &kind, 1), name.data(), name.size()), "", 1);
}

// --- KeepAnswers' file -----------------------------------------------------------------------------------------------

// A header (kStoreMagic, kStoreVersion and a zero), then batches of records, each as one WriteAnswers added it: the
// records' length in bytes, their count and their FNV-1a, then the records. A record: the container's digest, the
// question (`what`), the answer's count of words, its yes or no and a zero (28 bytes), then its words. A read stops at
// a batch cut off or changed, and the next batch is written in its place.
constexpr char kStoreMagic[8] = {'F', 'F', '7', 'R', 'A', 'N', 'S', 'W'};
// The form above and the words each question's answer is kept as (DescribeResources, FindConstants and ThreadGroupSize
// fill them; a ResourceInfo is 7): another version's file is written afresh.
constexpr uint32_t kStoreVersion = 1;
static_assert(sizeof(ResourceInfo) == 7 * sizeof(uint32_t), "a ResourceInfo is kept as 7 words: change kStoreVersion");
constexpr size_t kStoreHeader = 16, kBatchHeader = 16, kRecordHead = 28;
constexpr uint64_t kStoreMost = 64ull << 20;  // a file over this is written afresh (the questions of older builds)
constexpr uint64_t kMostFailedWrites = 8;     // then the file is let go for the rest of the process

void PutRecord(std::string* out, const Question& q, const Answer& a) {
  char head[kRecordHead] = {};
  const uint16_t words = static_cast<uint16_t>(a.words.size());
  memcpy(head, q.digest, 16);
  memcpy(head + 16, &q.what, 8);
  memcpy(head + 24, &words, 2);
  head[26] = a.ok ? 1 : 0;
  out->append(head, kRecordHead);
  if (words != 0) out->append(reinterpret_cast<const char*>(a.words.data()), words * sizeof(uint32_t));
}

// Adds the records of the batch at `at` of `bytes` to `out` and gives the batch's end; false, adding none, when the
// batch is cut off, changed or no records.
bool ReadBatch(const std::string& bytes, size_t at, std::vector<std::pair<Question, Answer>>* out, size_t* end) {
  if (bytes.size() - at < kBatchHeader) return false;
  uint32_t length = 0, count = 0;
  uint64_t check = 0;
  memcpy(&length, bytes.data() + at, 4);
  memcpy(&count, bytes.data() + at + 4, 4);
  memcpy(&check, bytes.data() + at + 8, 8);
  const size_t first = at + kBatchHeader, last = first + length;
  if (bytes.size() - first < length || Fnv(kFnvBasis, bytes.data() + first, length) != check) return false;
  std::vector<std::pair<Question, Answer>> records;
  for (size_t p = first; p < last;) {
    if (last - p < kRecordHead) return false;
    const char* const r = bytes.data() + p;
    Question question;
    Answer answer;
    uint16_t words = 0;
    memcpy(question.digest, r, 16);
    memcpy(&question.what, r + 16, 8);
    memcpy(&words, r + 24, 2);
    answer.ok = r[26] != 0;
    p += kRecordHead;
    if (last - p < words * sizeof(uint32_t)) return false;
    answer.words.resize(words);
    if (words != 0) memcpy(answer.words.data(), bytes.data() + p, words * sizeof(uint32_t));
    p += words * sizeof(uint32_t);
    records.emplace_back(question, std::move(answer));
  }
  if (records.size() != count) return false;
  for (auto& record : records) out->push_back(std::move(record));
  *end = last;
  return true;
}

// Writes `bytes` at `at` of the file and ends the file there; false when any of it failed.
bool WriteAt(const std::filesystem::path& file, uint64_t at, const std::string& bytes) {
  const HANDLE handle =
      CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  LARGE_INTEGER to = {};
  to.QuadPart = static_cast<LONGLONG>(at);
  DWORD wrote = 0;
  const bool ok = SetFilePointerEx(handle, to, nullptr, FILE_BEGIN) &&
                  WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr) &&
                  wrote == bytes.size() && SetEndOfFile(handle);
  CloseHandle(handle);
  return ok;
}

// The background thread's (Remember posts it): the answers remembered since its last run, added to KeepAnswers' file
// as one batch. Those of a failed write go with the next.
void WriteAnswers() {
  Memory& memory = TheMemory();
  std::filesystem::path file;
  std::string records;
  uint32_t count = 0;
  uint64_t at = 0;
  {
    std::unique_lock lock(memory.mutex);
    memory.write_posted = false;
    if (memory.store.empty() || memory.unwritten.empty()) return;
    file = memory.store;
    records.swap(memory.unwritten);
    count = memory.unwritten_count;
    memory.unwritten_count = 0;
    at = memory.whole;
  }
  std::string bytes;
  if (at == 0) {
    const uint32_t version[2] = {kStoreVersion, 0};
    bytes.append(kStoreMagic, sizeof(kStoreMagic));
    bytes.append(reinterpret_cast<const char*>(version), sizeof(version));
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
  }
  const uint32_t length = static_cast<uint32_t>(records.size());
  const uint64_t check = Fnv(kFnvBasis, records.data(), records.size());
  bytes.append(reinterpret_cast<const char*>(&length), sizeof(length));
  bytes.append(reinterpret_cast<const char*>(&count), sizeof(count));
  bytes.append(reinterpret_cast<const char*>(&check), sizeof(check));
  bytes += records;
  const bool ok = WriteAt(file, at, bytes);
  std::unique_lock lock(memory.mutex);
  if (memory.store != file) return;  // let go meanwhile (Dxc::Remember)
  if (ok) {
    memory.whole = at + bytes.size();
    memory.kept_written.fetch_add(count, std::memory_order_relaxed);
  } else if (memory.failed_writes.fetch_add(1, std::memory_order_relaxed) + 1 >= kMostFailedWrites) {
    memory.store.clear();  // a folder that cannot be written: the answers stay in memory alone
  } else {
    memory.unwritten.insert(0, records);
    memory.unwritten_count += count;
  }
}

// Remembers a container's answer to a question; with KeepAnswers' file, it goes there too, written by the background
// thread (a game thread's callback does not wait for the disk).
void Remember(Memory& memory, const Question& question, Answer answer) {
  bool post = false;
  {
    std::unique_lock lock(memory.mutex);
    const auto [at, added] = memory.answers.emplace(question, std::move(answer));
    if (added && !memory.store.empty() && at->second.words.size() <= 0xFFFF) {
      PutRecord(&memory.unwritten, question, at->second);
      ++memory.unwritten_count;
      post = !memory.write_posted;
      memory.write_posted = true;
    }
  }
  if (post) Background().Post(WriteAnswers);
}

// The thread's container parsed last under a Dxc::Scope, for the scope's next question about it.
struct SharedParse {
  int depth = 0;
  const void* code = nullptr;
  size_t size = 0;
  ID3D12ShaderReflection* reflection = nullptr;
};
thread_local SharedParse t_shared;

// A container's reflection. False when dxcompiler.dll is not loaded or cannot read the container.
bool Reflect(CreateInstanceProc create, const void* code, size_t size, ComPtr<ID3D12ShaderReflection>& reflection) {
  if (create == nullptr) return false;
  SharedParse& shared = t_shared;
  if (shared.depth > 0 && shared.reflection != nullptr && shared.code == code && shared.size == size) {
    shared.reflection->AddRef();
    reflection.p = shared.reflection;
    return true;
  }
  const auto start = std::chrono::steady_clock::now();
  ComPtr<IDxcUtils> utils;
  if (FAILED(create(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils)))) return false;
  const DxcBuffer buffer = {code, size, DXC_CP_ACP};
  const bool ok = SUCCEEDED(
      utils->CreateReflection(&buffer, __uuidof(ID3D12ShaderReflection), reinterpret_cast<void**>(&reflection)));
  Memory& memory = TheMemory();
  memory.parses.fetch_add(1, std::memory_order_relaxed);
  memory.parse_ns.fetch_add(NsSince(start), std::memory_order_relaxed);
  if (ok && shared.depth > 0) {
    if (shared.reflection != nullptr) shared.reflection->Release();
    reflection.p->AddRef();
    shared = {shared.depth, code, size, reflection.p};
  }
  return ok;
}

// One question of a container: from memory, else asked (`ask` fills the answer), and remembered then. A container
// dxcompiler cannot read (`ask` is false) has no answer to remember.
template <typename Ask>
bool FromMemory(const void* code, size_t size, uint64_t what, std::vector<uint32_t>* words, const Ask& ask) {
  Memory& memory = TheMemory();
  memory.asked.fetch_add(1, std::memory_order_relaxed);
  Question question;
  question.what = what;
  const bool keyed = memory.on.load(std::memory_order_relaxed) && ContainerDigest(code, size, question.digest);
  if (keyed) {
    std::shared_lock lock(memory.mutex);
    const auto found = memory.answers.find(question);
    if (found != memory.answers.end()) {
      memory.remembered.fetch_add(1, std::memory_order_relaxed);
      *words = found->second.words;
      return found->second.ok;
    }
  }
  Answer answer;
  if (!ask(&answer)) return false;
  if (!answer.ok) answer.words.clear();
  *words = answer.words;
  const bool ok = answer.ok;
  if (keyed) Remember(memory, question, std::move(answer));
  return ok;
}

// ... of its reflection: `ask` fills the answer's words and says whether it is yes.
template <typename Ask>
bool Answered(CreateInstanceProc create, const void* code, size_t size, uint64_t what, std::vector<uint32_t>* words,
              Ask&& ask) {
  if (create == nullptr) return false;
  return FromMemory(code, size, what, words, [&](Answer* answer) {
    ComPtr<ID3D12ShaderReflection> reflection;
    if (!Reflect(create, code, size, reflection)) return false;
    answer->ok = ask(reflection.p, &answer->words);
    return true;
  });
}

void Describe(const D3D12_SHADER_INPUT_BIND_DESC& desc, ResourceInfo* info) {
  info->binding.reg = desc.BindPoint;
  info->binding.space = desc.Space;
  info->type = static_cast<uint32_t>(desc.Type);
  info->dimension = static_cast<uint32_t>(desc.Dimension);
  info->return_type = static_cast<uint32_t>(desc.ReturnType);
  info->stride = desc.Type == D3D_SIT_STRUCTURED || desc.Type == D3D_SIT_UAV_RWSTRUCTURED ? desc.NumSamples : 0;
  info->count = desc.BindCount;
}

std::string BlobText(IDxcBlob* blob) {
  if (blob == nullptr || blob->GetBufferSize() == 0) return {};
  const char* data = static_cast<const char*>(blob->GetBufferPointer());
  size_t size = blob->GetBufferSize();
  while (size > 0 && data[size - 1] == '\0') --size;
  return std::string(data, size);
}

std::string ResultErrors(IDxcOperationResult* result) {
  ComPtr<IDxcBlobEncoding> errors;
  if (FAILED(result->GetErrorBuffer(&errors))) return "unknown error";
  return BlobText(errors.p);
}

// A DXIL container: "DXBC", a 16-byte digest, then the hashed remainder.
constexpr size_t kDigestOffset = 4;
constexpr size_t kHashedOffset = 20;

}  // namespace

bool Dxc::Initialize(const std::filesystem::path* folders, size_t count, std::string* error) {
  std::vector<std::filesystem::path> unique;  // each folder once, in order
  for (size_t i = 0; i < count; ++i)
    if (std::find(unique.begin(), unique.end(), folders[i]) == unique.end()) unique.push_back(folders[i]);
  for (const std::filesystem::path& folder : unique) {
    const std::filesystem::path dll = folder / L"dxcompiler.dll";
    std::error_code ec;
    if (!std::filesystem::exists(dll, ec)) continue;
    HMODULE module =
        LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) continue;
    create_ = reinterpret_cast<CreateInstanceProc>(GetProcAddress(module, "DxcCreateInstance"));
    if (create_ == nullptr) continue;
    path_ = dll;
    // Its build: the link time and image size in the headers of the module as loaded.
    const auto* image = reinterpret_cast<const uint8_t*>(module);
    const auto* headers =
        reinterpret_cast<const IMAGE_NT_HEADERS*>(image + reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew);
    build_ = uint64_t{headers->FileHeader.TimeDateStamp} << 32 | headers->OptionalHeader.SizeOfImage;
    const std::filesystem::path validator = folder / L"dxil.dll";
    if (std::filesystem::exists(validator, ec))
      if (HMODULE v = LoadLibraryExW(validator.c_str(), nullptr,
                                     LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
        create_validator_ = reinterpret_cast<CreateInstanceProc>(GetProcAddress(v, "DxcCreateInstance"));
    return true;
  }
  std::string looked_in;
  for (size_t i = 0; i < unique.size(); ++i)
    looked_in += (i == 0 ? "" : i + 1 == unique.size() ? " or " : ", ") + unique[i].filename().string();
  *error = "no dxcompiler.dll to load in the " + looked_in + (unique.size() == 1 ? " folder" : " folders") +
           " next to the add-on";
  return false;
}

bool ContainerDigest(const void* code, size_t size, uint64_t digest[2]) {
  // "DXBC", the digest, a version, the container's size and its count of parts.
  constexpr size_t kHeaderSize = 32, kSizeOffset = 24;
  const auto* bytes = static_cast<const uint8_t*>(code);
  uint32_t container_size = 0;
  if (code == nullptr || size < kHeaderSize || memcmp(bytes, "DXBC", 4) != 0) return false;
  memcpy(&container_size, bytes + kSizeOffset, sizeof(container_size));
  if (container_size != size) return false;
  memcpy(digest, bytes + kDigestOffset, kHashedOffset - kDigestOffset);
  // One byte sixteen times is no digest of the contents: zeros (unsigned), and the two values Direct3D 12 takes in
  // place of one where it is set up to (ones: any shader; twos: a preview shader model's), which every such
  // container shares.
  const uint64_t repeated = (digest[0] & 0xFF) * 0x0101010101010101ull;
  return digest[0] != repeated || digest[1] != repeated;
}

namespace {

// True when the first `count` bits of `text` (each byte's least significant first) stand in the container, from any
// bit on: from bit `shift` of a byte they fill its high bits, whole bytes after it and the low bits of a last one.
bool SearchBits(const uint8_t* data, size_t size, const std::vector<uint8_t>& text, size_t count) {
  if (count < 24) return false;  // no whole byte at every shift
  std::vector<uint8_t> at;
  for (uint32_t shift = 0; shift < 8; ++shift) {
    const size_t bits = shift + count, bytes = (bits + 7) / 8;
    if (bytes > size) return false;
    at.assign(bytes, 0);
    for (size_t k = 0; k < text.size(); ++k) {
      at[k] |= static_cast<uint8_t>(text[k] << shift);
      if (shift != 0 && k + 1 < bytes) at[k + 1] |= static_cast<uint8_t>(text[k] >> (8 - shift));
    }
    const size_t from = shift != 0 ? 1 : 0, to = bits % 8 != 0 ? bytes - 1 : bytes;  // the whole bytes
    const uint8_t* end = data + size - (bytes - to);
    const auto whole = at.begin() + static_cast<ptrdiff_t>(from), whole_end = at.begin() + static_cast<ptrdiff_t>(to);
    for (const uint8_t* p = data + from; (p = std::search(p, end, whole, whole_end)) != end; ++p) {
      const uint8_t* q = p - from;
      if ((from == 0 || (q[0] >> shift) == (at[0] >> shift)) &&
          (to == bytes || (q[to] & ((1u << (bits % 8)) - 1)) == at[to]))
        return true;
    }
  }
  return false;
}

// A search's answer: asked once a container and question, then from memory.
template <class Search>
bool AskedOnce(const void* code, size_t size, uint64_t what, const Search& search) {
  Memory& memory = TheMemory();
  memory.names_asked.fetch_add(1, std::memory_order_relaxed);
  Question question;
  question.what = what;
  const bool keyed = memory.on.load(std::memory_order_relaxed) && ContainerDigest(code, size, question.digest);
  if (keyed) {
    std::shared_lock lock(memory.mutex);
    const auto found = memory.answers.find(question);
    if (found != memory.answers.end()) {
      memory.names_remembered.fetch_add(1, std::memory_order_relaxed);
      return found->second.ok;
    }
  }
  const auto start = std::chrono::steady_clock::now();
  const bool has = search();
  memory.searches.fetch_add(1, std::memory_order_relaxed);
  memory.search_ns.fetch_add(NsSince(start), std::memory_order_relaxed);
  if (keyed) Remember(memory, question, Answer{has, {}});
  return has;
}

}  // namespace

bool SearchName(const void* code, size_t size, std::string_view name) {
  return SearchBits(static_cast<const uint8_t*>(code), size, std::vector<uint8_t>(name.begin(), name.end()),
                    8 * name.size());
}

bool SearchFunction(const void* code, size_t size, std::string_view name) {
  constexpr std::string_view kSixBit = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._";
  std::vector<uint8_t> text((6 * name.size() + 7) / 8, 0);
  for (size_t i = 0; i < name.size(); ++i) {
    const size_t c = kSixBit.find(name[i]);
    if (c == std::string_view::npos) return false;  // (such a name is written in 7 or 8 bits)
    const size_t bit = 6 * i;
    text[bit / 8] |= static_cast<uint8_t>(c << (bit % 8));
    if (bit % 8 > 2) text[bit / 8 + 1] |= static_cast<uint8_t>(c >> (8 - bit % 8));
  }
  return SearchBits(static_cast<const uint8_t*>(code), size, text, 6 * name.size());
}

bool ContainsName(const void* code, size_t size, std::string_view name) {
  return AskedOnce(code, size, WhatOfName(kAskName, name), [&] { return SearchName(code, size, name); });
}

bool ContainsFunction(const void* code, size_t size, std::string_view name) {
  return AskedOnce(code, size, WhatOfName(kAskFunction, name), [&] { return SearchFunction(code, size, name); });
}

NameStats ContainsNameStats() {
  const Memory& memory = TheMemory();
  return {memory.names_asked.load(), memory.names_remembered.load(), memory.searches.load(), memory.search_ns.load()};
}

std::string KeepAnswers(const std::filesystem::path& folder) {
  Memory& memory = TheMemory();
  const std::filesystem::path file = folder / L"cache" / L"shader-answers.bin";
  {
    std::shared_lock lock(memory.mutex);
    if (!memory.on.load() || !memory.store.empty()) return {};
  }
  const auto start = std::chrono::steady_clock::now();
  std::error_code ec;
  const uintmax_t size = std::filesystem::file_size(file, ec);
  const bool found = !ec;
  std::string bytes;
  if (found && size <= kStoreMost) {
    std::ifstream in(file, std::ios::binary);
    bytes.resize(static_cast<size_t>(size));
    in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<size_t>(in.gcount()));
  }
  std::vector<std::pair<Question, Answer>> records;
  size_t whole = 0;  // where the next batch goes: 0, the file written afresh
  uint32_t version = 0;
  if (bytes.size() >= kStoreHeader) memcpy(&version, bytes.data() + sizeof(kStoreMagic), sizeof(version));
  std::string note;
  if (!found) {
  } else if (size > kStoreMost) {
    note = "; it was over 64 MB, so it is written afresh";
  } else if (bytes.size() < kStoreHeader || memcmp(bytes.data(), kStoreMagic, sizeof(kStoreMagic)) != 0 ||
             version != kStoreVersion) {
    note = "; it was no file of this version, so it is written afresh";
  } else {
    whole = kStoreHeader;
    for (size_t end = 0; ReadBatch(bytes, whole, &records, &end);) whole = end;
    if (whole < bytes.size())
      note = "; its last " + std::to_string(bytes.size() - whole) +
             " bytes were cut off or changed, and the next answers go in their place";
  }
  uint64_t read = 0;
  {
    std::unique_lock lock(memory.mutex);
    if (!memory.store.empty()) return {};
    for (auto& [question, answer] : records) read += memory.answers.emplace(question, std::move(answer)).second ? 1 : 0;
    memory.store = file;
    memory.whole = whole;
  }
  memory.kept_read.store(read, std::memory_order_relaxed);
  if (!found) return {};
  char text[96];
  snprintf(text, sizeof(text), " (%.0f KB, read in %.1f ms)", static_cast<double>(size) / 1024.0,
           static_cast<double>(NsSince(start)) / 1e6);
  return "Shader answers: " + std::to_string(read) + " kept in " + file.string() + text + note + ".";
}

KeptStats KeptAnswersStats() {
  const Memory& memory = TheMemory();
  return {memory.kept_read.load(), memory.kept_written.load(), memory.failed_writes.load()};
}

Dxc::Stats Dxc::stats() {
  const Memory& memory = TheMemory();
  return {memory.asked.load(), memory.remembered.load(), memory.parses.load(), memory.parse_ns.load()};
}

void Dxc::Remember(bool on) {
  Memory& memory = TheMemory();
  memory.on.store(on);
  if (on) return;
  std::unique_lock lock(memory.mutex);
  memory.answers.clear();
  memory.store.clear();
  memory.whole = 0;
  memory.unwritten.clear();
  memory.unwritten_count = 0;
}

Dxc::Scope::Scope() {
  ++t_shared.depth;
}

Dxc::Scope::~Scope() {
  SharedParse& shared = t_shared;
  if (--shared.depth != 0) return;
  if (shared.reflection != nullptr) shared.reflection->Release();
  shared = {};
}

bool Dxc::DescribeResource(const void* code, size_t size, const char* name, ResourceInfo* info) const {
  return DescribeResources(code, size, &name, 1, info);
}

bool Dxc::DescribeResources(const void* code, size_t size, const char* const* names, size_t count,
                            ResourceInfo* infos) const {
  constexpr size_t kWords = 7;  // a ResourceInfo's
  std::vector<uint32_t> words;
  const bool ok = Answered(create_, code, size, WhatOf(kAskResources, build_, nullptr, names, count), &words,
                           [&](ID3D12ShaderReflection* reflection, std::vector<uint32_t>* out) {
                             for (size_t i = 0; i < count; ++i) {
                               D3D12_SHADER_INPUT_BIND_DESC desc = {};
                               if (FAILED(reflection->GetResourceBindingDescByName(names[i], &desc))) return false;
                               ResourceInfo info;
                               Describe(desc, &info);
                               out->insert(out->end(), {info.binding.reg, info.binding.space, info.type, info.dimension,
                                                        info.return_type, info.stride, info.count});
                             }
                             return true;
                           });
  if (!ok || words.size() != count * kWords) return false;
  for (size_t i = 0; i < count; ++i) {
    const uint32_t* w = words.data() + i * kWords;
    infos[i] = {{w[0], w[1]}, w[2], w[3], w[4], w[5], w[6]};
  }
  return true;
}

bool Dxc::FindPair(const void* code, size_t size, const char* first, const char* second, Binding* first_binding,
                   Binding* second_binding) const {
  const char* names[2] = {first, second};
  ResourceInfo infos[2];
  if (!DescribeResources(code, size, names, 2, infos)) return false;
  *first_binding = infos[0].binding;
  *second_binding = infos[1].binding;
  return true;
}

bool Dxc::FindConstants(const void* code, size_t size, const char* buffer, const char* const* variables, size_t count,
                        Binding* binding, uint32_t* offsets) const {
  std::vector<uint32_t> words;
  const bool ok = Answered(create_, code, size, WhatOf(kAskConstants, build_, buffer, variables, count), &words,
                           [&](ID3D12ShaderReflection* reflection, std::vector<uint32_t>* out) {
                             D3D12_SHADER_INPUT_BIND_DESC bind = {};
                             if (FAILED(reflection->GetResourceBindingDescByName(buffer, &bind))) return false;
                             ID3D12ShaderReflectionConstantBuffer* cb = reflection->GetConstantBufferByName(buffer);
                             if (cb == nullptr) return false;
                             out->insert(out->end(), {bind.BindPoint, bind.Space});
                             for (size_t i = 0; i < count; ++i) {
                               ID3D12ShaderReflectionVariable* var = cb->GetVariableByName(variables[i]);
                               D3D12_SHADER_VARIABLE_DESC desc = {};
                               if (var == nullptr || FAILED(var->GetDesc(&desc))) return false;
                               out->push_back(desc.StartOffset);
                             }
                             return true;
                           });
  if (!ok || words.size() != 2 + count) return false;
  binding->reg = words[0];
  binding->space = words[1];
  for (size_t i = 0; i < count; ++i) offsets[i] = words[2 + i];
  return true;
}

bool Dxc::ThreadGroupSize(const void* code, size_t size, uint32_t group[3]) const {
  std::vector<uint32_t> words;
  const bool ok = Answered(create_, code, size, WhatOf(kAskGroup, build_, nullptr, nullptr, 0), &words,
                           [&](ID3D12ShaderReflection* reflection, std::vector<uint32_t>* out) {
                             UINT x = 0, y = 0, z = 0;
                             if (reflection->GetThreadGroupSize(&x, &y, &z) == 0) return false;
                             out->insert(out->end(), {x, y, z});
                             return true;
                           });
  if (!ok || words.size() != 3) return false;
  for (int i = 0; i < 3; ++i) group[i] = words[i];
  return true;
}

bool Dxc::FindInText(const void* code, size_t size, const char* question,
                     bool (*read)(const std::string& text, uint32_t* answer), uint32_t* answer) const {
  if (create_ == nullptr) return false;
  std::vector<uint32_t> words;
  const bool ok = FromMemory(code, size, WhatOf(kAskText, build_, nullptr, &question, 1), &words, [&](Answer* found) {
    const auto start = std::chrono::steady_clock::now();
    std::string text, error;
    const bool read_it = Disassemble(code, size, &text, &error);
    if (read_it) {
      found->words.resize(1);
      found->ok = read(text, found->words.data());
    }
    Memory& memory = TheMemory();
    memory.parses.fetch_add(1, std::memory_order_relaxed);
    memory.parse_ns.fetch_add(NsSince(start), std::memory_order_relaxed);
    return read_it;
  });
  if (!ok || words.size() != 1) return false;
  *answer = words[0];
  return true;
}

bool Dxc::Disassemble(const void* code, size_t size, std::string* text, std::string* error) const {
  ComPtr<IDxcUtils> utils;
  ComPtr<IDxcCompiler> compiler;
  if (create_ == nullptr || FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) ||
      FAILED(create_(&CLSID_DxcCompiler, &__uuidof(IDxcCompiler), reinterpret_cast<void**>(&compiler)))) {
    *error = "dxcompiler.dll not loaded";
    return false;
  }
  ComPtr<IDxcBlobEncoding> source;
  ComPtr<IDxcBlobEncoding> disassembly;
  if (FAILED(utils->CreateBlobFromPinned(code, static_cast<UINT32>(size), DXC_CP_ACP, &source)) ||
      FAILED(compiler->Disassemble(source.p, &disassembly))) {
    *error = "the disassembly failed";
    return false;
  }
  *text = BlobText(disassembly.p);
  if (text->empty()) *error = "the disassembly was empty";
  return !text->empty();
}

bool Dxc::Assemble(const std::string& text, std::vector<uint8_t>* code, std::string* error) const {
  ComPtr<IDxcUtils> utils;
  ComPtr<IDxcAssembler> assembler;
  if (create_ == nullptr || FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) ||
      FAILED(create_(&CLSID_DxcAssembler, &__uuidof(IDxcAssembler), reinterpret_cast<void**>(&assembler)))) {
    *error = "dxcompiler.dll not loaded";
    return false;
  }
  ComPtr<IDxcBlobEncoding> source;
  ComPtr<IDxcOperationResult> assembled;
  HRESULT status = E_FAIL;
  if (FAILED(utils->CreateBlobFromPinned(text.data(), static_cast<UINT32>(text.size()), DXC_CP_UTF8, &source)) ||
      FAILED(assembler->AssembleToContainer(source.p, &assembled)) || FAILED(assembled->GetStatus(&status)) ||
      FAILED(status)) {
    *error = "the assembly failed: " + (assembled ? ResultErrors(assembled.p) : std::string());
    return false;
  }
  ComPtr<IDxcBlob> container;
  if (FAILED(assembled->GetResult(&container)) || container.p == nullptr ||
      container.p->GetBufferSize() <= kHashedOffset) {
    *error = "the assembler gave no container";
    return false;
  }
  // Direct3D 12 takes DXIL only with the digest of its contents.
  const auto* bytes = static_cast<const uint8_t*>(container.p->GetBufferPointer());
  code->assign(bytes, bytes + container.p->GetBufferSize());
  ComputeHashRetail(code->data() + kHashedOffset, static_cast<UINT32>(code->size() - kHashedOffset),
                    code->data() + kDigestOffset);
  if (create_validator_ == nullptr) return true;
  // With the validator: its full validation, and its signature the same as ours.
  ComPtr<IDxcValidator> validator;
  if (FAILED(create_validator_(&CLSID_DxcValidator, &__uuidof(IDxcValidator), reinterpret_cast<void**>(&validator)))) {
    *error = "the validator was not made";
    return false;
  }
  std::vector<uint8_t> checked(code->begin(), code->end());
  std::fill(checked.begin() + kDigestOffset, checked.begin() + kHashedOffset, uint8_t{0});
  ComPtr<IDxcBlobEncoding> signable;
  ComPtr<IDxcOperationResult> validated;
  if (FAILED(utils->CreateBlobFromPinned(checked.data(), static_cast<UINT32>(checked.size()), DXC_CP_ACP, &signable)) ||
      FAILED(validator->Validate(signable.p, DxcValidatorFlags_InPlaceEdit, &validated)) ||
      FAILED(validated->GetStatus(&status)) || FAILED(status)) {
    *error = "the validation failed: " + (validated ? ResultErrors(validated.p) : std::string());
    return false;
  }
  if (checked != *code) {
    *error = "our signature is not the validator's";
    return false;
  }
  return true;
}

}  // namespace ff7r
