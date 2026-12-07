// Shader resource bindings by name, from DXIL through dxcompiler.dll's reflection.
// SPDX-License-Identifier: MIT

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ff7rt {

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

class ShaderReflection {
 public:
  // Loads dxcompiler.dll from the first directory that has one. The module is never unloaded (DllMain).
  bool Initialize(const std::filesystem::path* directories, size_t count, std::string* error);
  bool initialized() const { return create_ != nullptr; }
  const std::filesystem::path& path() const { return path_; }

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

  // A container's DXIL as dxcompiler's disassembler prints it (LLVM IR with its metadata), and a container assembled
  // from such text (IDxcAssembler) and signed with the open-source DXIL hash the runtime checks; with dxil.dll beside
  // dxcompiler.dll (the tests' DXC folder) also validated, its signature the validator's. As the Vegetation and Hair
  // Fix's DxilPatcher (FF7RebirthMods) does it: stage 5's composite patch (composite_patch.hpp) edits the text.
  bool Disassemble(const void* code, size_t size, std::string* text, std::string* error) const;
  bool Assemble(const std::string& text, std::vector<uint8_t>* code, std::string* error) const;
  bool validating() const { return create_validator_ != nullptr; }

 private:
  using CreateInstanceProc = long(__stdcall*)(const void* clsid, const void* iid, void** object);
  CreateInstanceProc create_ = nullptr;
  CreateInstanceProc create_validator_ = nullptr;
  std::filesystem::path path_;
};

}  // namespace ff7rt
