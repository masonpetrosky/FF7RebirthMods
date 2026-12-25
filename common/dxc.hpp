// What our add-ons ask of dxcompiler.dll, one copy for all (docs/one-addon.md, step 3c): a shader's resource
// bindings, constants and thread group size by reflection, and DXIL disassembled to text and assembled back into a
// container signed with the open-source DXIL hash the runtime checks.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ff7r {

struct Binding {
  uint32_t reg = 0;
  uint32_t space = 0;
};

// What a shader declares for one resource (D3D12_SHADER_INPUT_BIND_DESC's fields).
struct ResourceInfo {
  Binding binding;
  uint32_t type = 0;         // D3D_SHADER_INPUT_TYPE: 2 texture or typed buffer, 5 structured, 7 byte address
  uint32_t dimension = 0;    // D3D_SRV_DIMENSION: 1 buffer
  uint32_t return_type = 0;  // D3D_RESOURCE_RETURN_TYPE of a typed buffer: 3 sint, 4 uint, 5 float
  uint32_t stride = 0;       // a structured buffer's structure size
  uint32_t count = 0;        // array size (0 when unbounded)
};

// A DXIL container's own digest of its contents (the 16 bytes after "DXBC": Direct3D 12 takes no DXIL whose digest is
// not its contents'), as a key for what depends on the container's bytes alone. False for what is no whole container
// (no "DXBC", another size than its header says) or has no digest of its own (one byte sixteen times: zeros, and the
// ones and twos Direct3D 12 can be set up to take in a digest's place): nothing is remembered for those.
bool ContainerDigest(const void* code, size_t size, uint64_t digest[2]);

// True when `name` occurs in the DXIL container at any bit offset: LLVM bitcode writes a string's characters as 8-bit
// fields that start at any bit, so a plain byte search misses most names (in this game's environment, LOD, culling
// and GPU-scene shaders all of them: shifts 1-7). Remembered a container and name as the reflection's answers are,
// and kept as they are (KeepAnswers): each search reads the container eight times, 0.035 ms a name at 40 KB, and a
// pipeline's creation asks a dozen.
bool ContainsName(const void* code, size_t size, std::string_view name);
// The search itself, nothing remembered (ContainsName's on a container not seen with this name; tests compare).
bool SearchName(const void* code, size_t size, std::string_view name);
// True when the container's shader declares the function `name`: "dx.op.discard" when it can throw its pixel away.
// LLVM's bitcode writes a function's name in 6-bit characters (letters, digits, '.' and '_'), at any bit too.
// Remembered and kept as ContainsName's answers are.
bool ContainsFunction(const void* code, size_t size, std::string_view name);
bool SearchFunction(const void* code, size_t size, std::string_view name);
// Both questions in this process: asked, answered from memory, searched and the time in the searches.
struct NameStats {
  uint64_t asked = 0, remembered = 0, searches = 0, search_ns = 0;
};
NameStats ContainsNameStats();

// Keeps what ContainsName and Dxc's questions answer from one game start to the next, in `folder`/cache/
// shader-answers.bin (the add-on's folder of files, Part::files: FF7RebirthMods/): the answers kept there are read
// now, and each one asked anew is added to the file by the add-on's background thread (common/background.hpp). Before
// it every start asked dxcompiler again: session 112 measured our callbacks at the game's new pipelines at up to 124 ms
// of one present while the game loaded and up to 8 ms of one in the world, nearly all of it dxcompiler's parses, on
// the game's task-graph threads that make its pipelines. Called by each part that asks, at its load, before any
// question: the first call reads the file, later ones do nothing. A line for the part's log, or nothing (no file yet,
// or read already). An answer is kept by the container's digest and the question, a reflection question's with the
// dxcompiler.dll build that answered it (another build asks anew); the file's form and what each question's answer
// holds have one version (dxc.cpp, kStoreVersion). A file of another version or over 64 MB is written afresh, and
// from a batch cut off or changed on (the process ended in its write) the next batch takes its place.
std::string KeepAnswers(const std::filesystem::path& folder);
// The answers KeepAnswers read, those written since, and the writes that failed (their answers go with the next).
struct KeptStats {
  uint64_t read = 0, written = 0, failed_writes = 0;
};
KeptStats KeptAnswersStats();

class Dxc {
 public:
  // Loads dxcompiler.dll from the first of the folders that has one, and dxil.dll (the validator) when it is beside
  // it: the DXC release's folder has it, the add-ons ship dxcompiler.dll alone. Neither is ever unloaded: never
  // FreeLibrary from DllMain. False, with the folders looked in, when none has it.
  bool Initialize(const std::filesystem::path* folders, size_t count, std::string* error);
  bool initialized() const { return create_ != nullptr; }
  bool validating() const { return create_validator_ != nullptr; }
  const std::filesystem::path& path() const { return path_; }

  // The questions below are answered by dxcompiler's reflection, a parse of the container each (0.7 ms on average on
  // this game's shaders and up to 2 ms, on the thread that creates the pipeline: session 109 measured 14 new character
  // pipelines in one frame at 2.3 ms each). An answer depends on the container's bytes, the question and the
  // dxcompiler.dll build alone, so it is remembered by the container's digest (ContainerDigest), the question and the
  // build, for every Dxc of the process (the game makes many pipelines of one shader, and several of our parts ask
  // about the same one), and kept from one game start to the next (KeepAnswers). A question whose answer is false
  // writes nothing to its outputs.

  // Finds a named resource's declaration in a DXIL container. False when it is missing.
  bool DescribeResource(const void* code, size_t size, const char* name, ResourceInfo* info) const;
  // The same for several names with one parse of the container. False when any is missing.
  bool DescribeResources(const void* code, size_t size, const char* const* names, size_t count,
                         ResourceInfo* infos) const;
  // Finds the registers of two named resources in a DXIL container. False when either is missing.
  bool FindPair(const void* code, size_t size, const char* first, const char* second, Binding* first_binding,
                Binding* second_binding) const;
  // Finds a constant buffer's register and the byte offsets of some of its variables (all must exist).
  bool FindConstants(const void* code, size_t size, const char* buffer, const char* const* variables, size_t count,
                     Binding* binding, uint32_t* offsets) const;
  bool FindConstant(const void* code, size_t size, const char* buffer, const char* variable, Binding* binding,
                    uint32_t* offset) const {
    return FindConstants(code, size, buffer, &variable, 1, binding, offset);
  }
  // A compute (or mesh) shader's thread group size, x, y and z. False when the container has none.
  bool ThreadGroupSize(const void* code, size_t size, uint32_t group[3]) const;
  // A number that `read` finds in the container's disassembled text (Disassemble); false when it finds none.
  // Remembered as the reflection's answers are, by `question`: another one when what `read` looks for changes.
  bool FindInText(const void* code, size_t size, const char* question,
                  bool (*read)(const std::string& text, uint32_t* answer), uint32_t* answer) const;

  // What the questions above cost and saved in this process: those asked, those answered from memory, the containers
  // dxcompiler parsed and the time in those parses.
  struct Stats {
    uint64_t asked = 0, remembered = 0, parses = 0, parse_ns = 0;
  };
  static Stats stats();
  // Tests: with `on` false every question parses its container afresh: the answers remembered so far are dropped,
  // and KeepAnswers' file is let go (a later KeepAnswers reads it again, as the next game start would).
  static void Remember(bool on);

  // While one lives, its thread's questions about one container (the same bytes at the same address) share one parse:
  // the two or three questions a pipeline's creation asks of a shader it has not seen cost one. For the span of one
  // creation callback: the bytes must stay as they are while it lives.
  class Scope {
   public:
    Scope();
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
  };

  // A container's DXIL as dxcompiler's disassembler prints it (LLVM IR with its metadata), and a container assembled
  // from such text (IDxcAssembler) and signed with the open-source DXIL hash; with the validator also validated, its
  // signature the same as ours. The Vegetation and Hair Fix's patches and Ray Tracing's composite patch edit the text.
  bool Disassemble(const void* code, size_t size, std::string* text, std::string* error) const;
  bool Assemble(const std::string& text, std::vector<uint8_t>* code, std::string* error) const;

 private:
  using CreateInstanceProc = long(__stdcall*)(const void* clsid, const void* iid, void** object);
  CreateInstanceProc create_ = nullptr;
  CreateInstanceProc create_validator_ = nullptr;
  std::filesystem::path path_;
  uint64_t build_ = 0;  // the dxcompiler.dll's build (its link time and image size): a part of each question
};

}  // namespace ff7r
