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

}  // namespace ff7rt
