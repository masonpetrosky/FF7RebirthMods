// SPDX-License-Identifier: MIT

#include "shader_reflection.hpp"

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

#include "DxilHash.h"

namespace ff7rt {
namespace {

template <typename T>
struct ComPtr {
  T* p = nullptr;
  ~ComPtr() {
    if (p) p->Release();
  }
  T** operator&() { return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

}  // namespace

bool ShaderReflection::Initialize(const std::filesystem::path* directories, size_t count, std::string* error) {
  for (size_t i = 0; i < count; ++i) {
    const std::filesystem::path dll = directories[i] / L"dxcompiler.dll";
    if (!std::filesystem::exists(dll)) continue;
    HMODULE module = LoadLibraryExW(dll.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (module == nullptr) continue;
    create_ = reinterpret_cast<CreateInstanceProc>(GetProcAddress(module, "DxcCreateInstance"));
    if (create_ != nullptr) {
      path_ = dll;
      // The validator, when it is beside it (the DXC release's folder; the add-ons ship dxcompiler.dll alone).
      const std::filesystem::path validator = directories[i] / L"dxil.dll";
      if (std::filesystem::exists(validator))
        if (HMODULE v = LoadLibraryExW(validator.c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32))
          create_validator_ = reinterpret_cast<CreateInstanceProc>(GetProcAddress(v, "DxcCreateInstance"));
      return true;
    }
  }
  *error = "dxcompiler.dll not found next to the add-on (FF7RebirthNpcMotion, FF7RebirthVegetationAndHairFix, "
           "FF7RebirthVegetationFix or FF7RebirthHairFix folder)";
  return false;
}

bool ShaderReflection::DescribeResource(const void* code, size_t size, const char* name, ResourceInfo* info) const {
  if (create_ == nullptr) return false;
  ComPtr<IDxcUtils> utils;
  if (FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils)))) return false;
  const DxcBuffer buffer = {code, size, DXC_CP_ACP};
  ComPtr<ID3D12ShaderReflection> reflection;
  if (FAILED(utils->CreateReflection(&buffer, __uuidof(ID3D12ShaderReflection), reinterpret_cast<void**>(&reflection))))
    return false;
  D3D12_SHADER_INPUT_BIND_DESC desc = {};
  if (FAILED(reflection->GetResourceBindingDescByName(name, &desc))) return false;
  info->binding.reg = desc.BindPoint;
  info->binding.space = desc.Space;
  info->type = static_cast<uint32_t>(desc.Type);
  info->dimension = static_cast<uint32_t>(desc.Dimension);
  info->return_type = static_cast<uint32_t>(desc.ReturnType);
  info->stride = desc.Type == D3D_SIT_STRUCTURED || desc.Type == D3D_SIT_UAV_RWSTRUCTURED ? desc.NumSamples : 0;
  info->count = desc.BindCount;
  return true;
}

bool ShaderReflection::DescribeResources(const void* code, size_t size, const char* const* names, size_t count,
                                         ResourceInfo* infos) const {
  if (create_ == nullptr) return false;
  ComPtr<IDxcUtils> utils;
  if (FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils)))) return false;
  const DxcBuffer buffer = {code, size, DXC_CP_ACP};
  ComPtr<ID3D12ShaderReflection> reflection;
  if (FAILED(utils->CreateReflection(&buffer, __uuidof(ID3D12ShaderReflection), reinterpret_cast<void**>(&reflection))))
    return false;
  for (size_t i = 0; i < count; ++i) {
    D3D12_SHADER_INPUT_BIND_DESC desc = {};
    if (FAILED(reflection->GetResourceBindingDescByName(names[i], &desc))) return false;
    infos[i].binding.reg = desc.BindPoint;
    infos[i].binding.space = desc.Space;
    infos[i].type = static_cast<uint32_t>(desc.Type);
    infos[i].dimension = static_cast<uint32_t>(desc.Dimension);
    infos[i].return_type = static_cast<uint32_t>(desc.ReturnType);
    infos[i].stride = desc.Type == D3D_SIT_STRUCTURED || desc.Type == D3D_SIT_UAV_RWSTRUCTURED ? desc.NumSamples : 0;
    infos[i].count = desc.BindCount;
  }
  return true;
}

bool ShaderReflection::FindPair(const void* code, size_t size, const char* first, const char* second,
                                Binding* first_binding, Binding* second_binding) const {
  if (create_ == nullptr) return false;
  ComPtr<IDxcUtils> utils;
  if (FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils)))) return false;
  const DxcBuffer buffer = {code, size, DXC_CP_ACP};
  ComPtr<ID3D12ShaderReflection> reflection;
  if (FAILED(utils->CreateReflection(&buffer, __uuidof(ID3D12ShaderReflection), reinterpret_cast<void**>(&reflection))))
    return false;
  D3D12_SHADER_INPUT_BIND_DESC a = {}, b = {};
  if (FAILED(reflection->GetResourceBindingDescByName(first, &a)) ||
      FAILED(reflection->GetResourceBindingDescByName(second, &b)))
    return false;
  first_binding->reg = a.BindPoint;
  first_binding->space = a.Space;
  second_binding->reg = b.BindPoint;
  second_binding->space = b.Space;
  return true;
}

bool ShaderReflection::FindConstants(const void* code, size_t size, const char* buffer, const char* const* variables,
                                     size_t count, Binding* binding, uint32_t* offsets) const {
  if (create_ == nullptr) return false;
  ComPtr<IDxcUtils> utils;
  if (FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils)))) return false;
  const DxcBuffer dxc_buffer = {code, size, DXC_CP_ACP};
  ComPtr<ID3D12ShaderReflection> reflection;
  if (FAILED(utils->CreateReflection(&dxc_buffer, __uuidof(ID3D12ShaderReflection),
                                     reinterpret_cast<void**>(&reflection))))
    return false;
  D3D12_SHADER_INPUT_BIND_DESC bind = {};
  if (FAILED(reflection->GetResourceBindingDescByName(buffer, &bind))) return false;
  ID3D12ShaderReflectionConstantBuffer* cb = reflection->GetConstantBufferByName(buffer);
  if (cb == nullptr) return false;
  for (size_t i = 0; i < count; ++i) {
    ID3D12ShaderReflectionVariable* var = cb->GetVariableByName(variables[i]);
    D3D12_SHADER_VARIABLE_DESC desc = {};
    if (var == nullptr || FAILED(var->GetDesc(&desc))) return false;
    offsets[i] = desc.StartOffset;
  }
  binding->reg = bind.BindPoint;
  binding->space = bind.Space;
  return true;
}

bool ShaderReflection::ThreadGroupSize(const void* code, size_t size, uint32_t group[3]) const {
  if (create_ == nullptr) return false;
  ComPtr<IDxcUtils> utils;
  if (FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils)))) return false;
  const DxcBuffer buffer = {code, size, DXC_CP_ACP};
  ComPtr<ID3D12ShaderReflection> reflection;
  if (FAILED(utils->CreateReflection(&buffer, __uuidof(ID3D12ShaderReflection), reinterpret_cast<void**>(&reflection))))
    return false;
  UINT x = 0, y = 0, z = 0;
  if (reflection->GetThreadGroupSize(&x, &y, &z) == 0) return false;
  group[0] = x;
  group[1] = y;
  group[2] = z;
  return true;
}

namespace {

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

bool ShaderReflection::Disassemble(const void* code, size_t size, std::string* text, std::string* error) const {
  ComPtr<IDxcUtils> utils;
  ComPtr<IDxcCompiler> compiler;
  if (create_ == nullptr ||
      FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) ||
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
  return !text->empty();
}

bool ShaderReflection::Assemble(const std::string& text, std::vector<uint8_t>* code, std::string* error) const {
  ComPtr<IDxcUtils> utils;
  ComPtr<IDxcAssembler> assembler;
  if (create_ == nullptr ||
      FAILED(create_(&CLSID_DxcUtils, &__uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) ||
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

}  // namespace ff7rt
