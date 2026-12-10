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
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "DxilHash.h"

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

struct Digest {
  uint64_t v[2] = {};
  bool operator==(const Digest& o) const { return v[0] == o.v[0] && v[1] == o.v[1]; }
};
struct Question {
  Digest digest;
  uint64_t what = 0;  // the question's kind and names, hashed (WhatOf)
  bool operator==(const Question& o) const { return digest == o.digest && what == o.what; }
};
struct QuestionHash {  // a digest's bits are as good as a hash's
  size_t operator()(const Question& q) const { return static_cast<size_t>(q.digest.v[0] ^ q.what); }
  size_t operator()(const Digest& d) const { return static_cast<size_t>(d.v[0]); }
};
struct Answer {
  bool ok = false;
  std::vector<uint32_t> words;  // what the question's outputs are filled from
};
struct NameBits {
  uint64_t known = 0, found = 0;  // a bit a name of Memory::names
};

// Never destroyed: a callback of the game's may still ask while the process ends.
struct Memory {
  std::atomic<bool> on{true};
  std::shared_mutex mutex;
  std::unordered_map<Question, Answer, QuestionHash> answers;
  std::atomic<uint64_t> asked{0}, remembered{0}, parses{0}, parse_ns{0};
  // ContainsName's: the names asked so far (a name's place is its bit; a 65th would be searched each time) and what
  // each container has of them.
  std::shared_mutex names_mutex;
  std::vector<std::string> names;
  std::unordered_map<Digest, NameBits, QuestionHash> shaders;
  std::atomic<uint64_t> names_asked{0}, names_remembered{0}, searches{0}, search_ns{0};
};
Memory& TheMemory() {
  static Memory* const memory = new Memory;
  return *memory;
}

constexpr uint8_t kAskResources = 1, kAskConstants = 2, kAskGroup = 3;

// A question's kind and names as one number: FNV-1a over the kind and each name with its terminator (so "a", "bc" is
// not "ab", "c").
uint64_t WhatOf(uint8_t kind, const char* first, const char* const* names, size_t count) {
  uint64_t h = 0xCBF29CE484222325ull;
  const auto add = [&](const char* text, size_t n) {
    for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<uint8_t>(text[i])) * 0x100000001B3ull;
  };
  add(reinterpret_cast<const char*>(&kind), 1);
  if (first != nullptr) add(first, strlen(first) + 1);
  for (size_t i = 0; i < count; ++i) add(names[i], strlen(names[i]) + 1);
  return h;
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

// One question of a container: from memory, else of its reflection (`ask` fills the answer's words and says whether
// it is yes), and remembered then. A container dxcompiler cannot read has no answer to remember.
template <typename Ask>
bool Answered(CreateInstanceProc create, const void* code, size_t size, uint64_t what, std::vector<uint32_t>* words,
              Ask&& ask) {
  if (create == nullptr) return false;
  Memory& memory = TheMemory();
  memory.asked.fetch_add(1, std::memory_order_relaxed);
  Question question;
  question.what = what;
  const bool keyed = memory.on.load(std::memory_order_relaxed) && ContainerDigest(code, size, question.digest.v);
  if (keyed) {
    std::shared_lock lock(memory.mutex);
    const auto found = memory.answers.find(question);
    if (found != memory.answers.end()) {
      memory.remembered.fetch_add(1, std::memory_order_relaxed);
      *words = found->second.words;
      return found->second.ok;
    }
  }
  ComPtr<ID3D12ShaderReflection> reflection;
  if (!Reflect(create, code, size, reflection)) return false;
  Answer answer;
  answer.ok = ask(reflection.p, &answer.words);
  if (!answer.ok) answer.words.clear();
  *words = answer.words;
  const bool ok = answer.ok;
  if (keyed) {
    std::unique_lock lock(memory.mutex);
    memory.answers.emplace(question, std::move(answer));
  }
  return ok;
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

bool SearchName(const void* code, size_t size, std::string_view name) {
  // Starting at bit `shift` of byte q, a name of n characters fills the high bits of byte q, all of bytes q+1 ..
  // q+n-1 and, for a non-zero shift, the low bits of byte q+n (the least significant bit first).
  const auto* data = static_cast<const uint8_t*>(code);
  const auto* text = reinterpret_cast<const uint8_t*>(name.data());
  const size_t n = name.size();
  if (n < 2 || size <= n) return false;
  std::vector<uint8_t> middle(n - 1);
  for (int shift = 0; shift < 8; ++shift) {
    for (size_t k = 1; k < n; ++k)
      middle[k - 1] = static_cast<uint8_t>(text[k] << shift | (shift != 0 ? text[k - 1] >> (8 - shift) : 0));
    const int first = text[0] & (0xFF >> shift);
    const int last = shift != 0 ? text[n - 1] >> (8 - shift) : 0;
    const uint8_t* end = data + size - (shift != 0 ? 1 : 0);
    for (const uint8_t* p = data + 1; (p = std::search(p, end, middle.begin(), middle.end())) != end; ++p) {
      if ((p[-1] >> shift) == first && (shift == 0 || (p[n - 1] & ((1 << shift) - 1)) == last)) return true;
    }
  }
  return false;
}

bool ContainsName(const void* code, size_t size, std::string_view name) {
  Memory& memory = TheMemory();
  memory.names_asked.fetch_add(1, std::memory_order_relaxed);
  Digest digest;
  const bool keyed = memory.on.load(std::memory_order_relaxed) && ContainerDigest(code, size, digest.v);
  const auto bit_of = [&]() {
    for (size_t i = 0; i < memory.names.size(); ++i)
      if (memory.names[i] == name) return static_cast<int>(i);
    return -1;
  };
  int bit = -1;
  if (keyed) {
    std::shared_lock lock(memory.names_mutex);
    bit = bit_of();
    const auto found = bit >= 0 ? memory.shaders.find(digest) : memory.shaders.end();
    if (found != memory.shaders.end() && (found->second.known >> bit & 1) != 0) {
      memory.names_remembered.fetch_add(1, std::memory_order_relaxed);
      return (found->second.found >> bit & 1) != 0;
    }
  }
  const auto start = std::chrono::steady_clock::now();
  const bool has = SearchName(code, size, name);
  memory.searches.fetch_add(1, std::memory_order_relaxed);
  memory.search_ns.fetch_add(NsSince(start), std::memory_order_relaxed);
  if (keyed) {
    std::unique_lock lock(memory.names_mutex);
    bit = bit_of();  // afresh: another thread may have asked for the name meanwhile, or a test emptied the names
    if (bit < 0 && memory.names.size() < 64) {
      bit = static_cast<int>(memory.names.size());
      memory.names.emplace_back(name);
    }
    if (bit >= 0) {
      NameBits& bits = memory.shaders[digest];
      bits.known |= uint64_t{1} << bit;
      if (has) bits.found |= uint64_t{1} << bit;
    }
  }
  return has;
}

NameStats ContainsNameStats() {
  Memory& memory = TheMemory();
  NameStats stats = {memory.names_asked.load(), memory.names_remembered.load(), memory.searches.load(),
                     memory.search_ns.load()};
  std::shared_lock lock(memory.names_mutex);
  stats.names = memory.names.size();
  return stats;
}

Dxc::Stats Dxc::stats() {
  const Memory& memory = TheMemory();
  return {memory.asked.load(), memory.remembered.load(), memory.parses.load(), memory.parse_ns.load()};
}

void Dxc::Remember(bool on) {
  Memory& memory = TheMemory();
  memory.on.store(on);
  if (on) return;
  {
    std::unique_lock lock(memory.mutex);
    memory.answers.clear();
  }
  std::unique_lock lock(memory.names_mutex);
  memory.shaders.clear();
  memory.names.clear();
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
  const bool ok = Answered(create_, code, size, WhatOf(kAskResources, nullptr, names, count), &words,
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
  const bool ok = Answered(create_, code, size, WhatOf(kAskConstants, buffer, variables, count), &words,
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
  const bool ok = Answered(create_, code, size, WhatOf(kAskGroup, nullptr, nullptr, 0), &words,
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
