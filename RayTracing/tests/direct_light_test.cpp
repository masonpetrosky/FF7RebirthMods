// Offline test of stage 7's direct light (build 66, src/direct_light.hlsli) and ReSTIR DI (build 67,
// src/local_shadow.hlsl DiInitial/DiShade) on capture 9367 (The Hold, cruise ship).
// Exit code 0 when all checks pass and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include "direct_light.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "capture_manager.hpp"
#include "compute.hpp"
#include "direct_light_shared.h"
#include "kLocalDiInitial.h"
#include "kLocalDiShade.h"
#include "kLocalDirect.h"
#include "kLocalSrgbTable.h"
#include "kalm_scene.hpp"
#include "lamps.hpp"
#include "pixel_pass.hpp"
#include "scene_fit.hpp"
#include "screen_pass.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace {

using ff7rt::test::HalfToFloat;

std::vector<std::string> SplitComma(const std::string& s) {
  std::vector<std::string> out;
  std::stringstream ss(s);
  std::string item;
  while (std::getline(ss, item, ','))
    if (!item.empty()) out.push_back(item);
  return out;
}

constexpr float kTier2Clearance = 25.0f;

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 9) {
    std::printf(
        "usage: direct_light_test <survey reference> <depth folder> <View cbuffer> <draws reference> "
        "<G-buffer A raw> <G-buffer B raw> <light attenuation raw> <DeferredLightUniforms cbuffer> "
        "--lights <folder> --direct <prefix>,<dump>,<textured dump>,<scene colour folder>,<sun eid>,<last eid> "
        "[--more-chains <c1,c2,...>] [--lamp <uniforms>,<attenuation>]... [--gbv] [--timing] [--di-sweep] "
        "[--shadows-only] [--shadow-stop pt|rt|bounce] [--offset-scale <factor>] [--preset performance|quality]\n");
    return 2;
  }
  bool gbv = false, timing = false, di_sweep = false, shadows_only = false;
  float offset_scale = 1.0f;
  std::string shadow_stop = "bounce", preset;
  std::vector<std::string> more_chains, direct;
  std::vector<std::vector<std::string>> more_lamps;
  std::string lights_dir;
  for (int i = 9; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--gbv") gbv = true;
    else if (arg == "--timing") timing = true;
    else if (arg == "--di-sweep") di_sweep = true;
    else if (arg == "--offset-scale" && i + 1 < argc) offset_scale = std::stof(argv[++i]);
    else if (arg == "--preset" && i + 1 < argc) preset = argv[++i];
    else if (arg == "--shadows-only") shadows_only = true;
    else if (arg == "--shadow-stop" && i + 1 < argc) shadow_stop = argv[++i];
    else if (arg == "--more-chains" && i + 1 < argc) more_chains = SplitComma(argv[++i]);
    else if (arg == "--lamp" && i + 1 < argc) more_lamps.push_back(SplitComma(argv[++i]));
    else if (arg == "--lights" && i + 1 < argc) lights_dir = argv[++i];
    else if (arg == "--direct" && i + 1 < argc) direct = SplitComma(argv[++i]);
  }
  if (shadow_stop != "pt" && shadow_stop != "rt" && shadow_stop != "bounce") return 2;
  const bool player = !preset.empty();
  if (player) {
    if ((preset != "performance" && preset != "quality") || di_sweep || timing || shadows_only) return 2;
    std::printf("Player path tracing preset %s (material AO, no experimental two-pass sampler)\n", preset.c_str());
    shadow_stop = "pt";
  }
  const float clearance = shadow_stop == "rt" ? 0.0f : kTier2Clearance;
  std::printf("Direct visibility mode %s, %.1f cm clearance\n", shadow_stop.c_str(), clearance);
  if (direct.size() != 6 || lights_dir.empty()) {
    std::printf(
        "--direct needs <prefix>,<dump>,<textured dump>,<scene colour folder>,<sun eid>,<last eid> and --lights\n");
    return 2;
  }

  ff7rt::test::KalmScene scene;
  scene.more_surveys = more_chains;
  std::string error;
  if (!scene.Open(argv[1], argv[2], argv[3], argv[4], gbv, &error, "", !timing)) {
    std::printf("%s\n", error.c_str());
    return 2;
  }
  ff7rt::test::Gpu& gpu = scene.gpu;
  ff7rt::test::Checks& check = scene.check;
  ff7rt::capture::Manager& manager = scene.manager;
  ff7rt::test::FakeFrames& frames = scene.frames();
  const uint32_t width = scene.width, height = scene.height;
  ID3D12Resource* const depth = frames.depth;
  ID3D12Resource* const view = frames.view;
  const std::vector<uint8_t>& view_bytes = frames.view_bytes;

  const std::vector<uint8_t> gbuffer_a_raw = ff7rt::test::ReadFile(argv[5]);
  const std::vector<uint8_t> gbuffer_b_raw = ff7rt::test::ReadFile(argv[6]);
  ID3D12Resource* gbuffer_a =
      ff7rt::test::PixelTexture(gpu, gbuffer_a_raw, width, height, DXGI_FORMAT_R10G10B10A2_UNORM);
  ID3D12Resource* gbuffer_b = ff7rt::test::PixelTexture(gpu, gbuffer_b_raw, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
  const std::vector<uint8_t> light_bytes = ff7rt::test::ReadFile(argv[8]);
  if (gbuffer_a == nullptr || gbuffer_b == nullptr || light_bytes.size() < sizeof(ff7rt::lamps::GameUniforms)) {
    std::printf("missing inputs\n");
    return 2;
  }

  scene.CaptureMasks();
  scene.CheckWithDraws(8, true);

  constexpr UINT kTable = 10, kDirectSlot = 3, kAttenuationSlot = 9;
  const auto data_static = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
  const D3D12_DESCRIPTOR_RANGE1 ranges[2] = {{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, data_static, 0},
                                             {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 7, 7, 0, data_static, kDirectSlot}};
  const auto none = D3D12_ROOT_DESCRIPTOR_FLAG_NONE;
  std::vector<D3D12_ROOT_PARAMETER1> params = {ff7rt::compute::RootTable(ranges)};
  params[0].DescriptorTable.NumDescriptorRanges = 2;
  for (UINT i = 1; i <= 4; ++i)
    params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, i + 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 1, 0, none));
  params.push_back(ff7rt::compute::RootConstants(0, 99, ff7rt::screen::kConstants));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 14, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 15, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, none));
  params.push_back(ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3, 0, none));
  ID3D12RootSignature* root = ff7rt::compute::MakeRootSignature(gpu.device, params, "direct light", &error);
  ID3D12PipelineState* direct_pso =
      root != nullptr
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalDirect, sizeof(kLocalDirect), "direct light", &error)
          : nullptr;
  ID3D12PipelineState* srgb_pso = root != nullptr
                                      ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalSrgbTable,
                                                                     sizeof(kLocalSrgbTable), "sRGB table", &error)
                                      : nullptr;
  ID3D12PipelineState* di_initial_pso =
      root != nullptr ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalDiInitial, sizeof(kLocalDiInitial),
                                                     "DI initial", &error)
                      : nullptr;
  ID3D12PipelineState* di_shade_pso =
      root != nullptr
          ? ff7rt::compute::MakePipeline(gpu.device, root, kLocalDiShade, sizeof(kLocalDiShade), "DI shade", &error)
          : nullptr;
  if (root == nullptr || direct_pso == nullptr || srgb_pso == nullptr || di_initial_pso == nullptr ||
      di_shade_pso == nullptr) {
    std::printf("%s\n", error.c_str());
    return 2;
  }

  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTable,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
  gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap));
  const UINT increment = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart();
  gpu.device->CreateShaderResourceView(depth, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_a, nullptr, cpu);
  cpu.ptr += increment;
  gpu.device->CreateShaderResourceView(gbuffer_b, nullptr, cpu);
  const auto put = [&](UINT slot, ID3D12Resource* texture, DXGI_FORMAT format) {
    D3D12_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = format;
    sd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    sd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    sd.Texture2D.MipLevels = 1;
    D3D12_CPU_DESCRIPTOR_HANDLE at = heap->GetCPUDescriptorHandleForHeapStart();
    at.ptr += size_t{slot} * increment;
    gpu.device->CreateShaderResourceView(texture, &sd, at);
  };
  for (UINT slot = kDirectSlot; slot < kTable; ++slot) put(slot, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);

  ID3D12Resource* hits = gpu.Uav(256);
  ID3D12Resource* light_cb = gpu.Upload(light_bytes);

  ff7rt::screen::Inputs local_constants;
  local_constants.kind = ff7rt::screen::Kind::kLocal;
  if (!(offset_scale >= 0.0f && offset_scale <= 8.0f)) return 2;
  local_constants.normal_bias *= offset_scale;
  local_constants.normal_scale *= offset_scale;
  local_constants.light_bias *= offset_scale;

  const auto dispatch = [&](ID3D12PipelineState* form, ID3D12Resource* cb, ID3D12Resource* into,
                            const std::function<void(uint32_t*)>& adjust) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &heap);
      list->SetComputeRootSignature(root);
      list->SetPipelineState(form);
      list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
      list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(5, into->GetGPUVirtualAddress());
      list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
      manager.AlphaLimits(local_constants.alpha_limits);
      uint32_t constants[ff7rt::screen::kConstants];
      ff7rt::screen::PackConstants(local_constants, constants);
      constants[4] = width;
      if (adjust) adjust(constants);
      list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, constants, 0);
      list->SetComputeRootConstantBufferView(8, cb->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(9, hits->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(10, light_cb->GetGPUVirtualAddress());
      list->SetComputeRootShaderResourceView(11, light_cb->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(12, hits->GetGPUVirtualAddress());
      list->SetComputeRootUnorderedAccessView(13, hits->GetGPUVirtualAddress());
      list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    });
  };

  {
    using ff7rt::test::DumpTexture;
    using ff7rt::test::ReadFile;
    const std::filesystem::path dump = direct[1], textured_dump = direct[2], targets = direct[3];
    const uint32_t sun_eid = static_cast<uint32_t>(std::stoul(direct[4]));
    const uint32_t last_eid = static_cast<uint32_t>(std::stoul(direct[5]));
    const size_t n = size_t{width} * height;
    const auto pixels = [&](const char* name, DXGI_FORMAT format) {
      return ff7rt::test::PixelTexture(gpu, ReadFile(DumpTexture(dump, name)), width, height, format);
    };
    ID3D12Resource* c_tex = pixels("GBufferCTexture", DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    ID3D12Resource* d_tex = pixels("GBufferDTexture", DXGI_FORMAT_B8G8R8A8_UNORM);
    ID3D12Resource* e_tex = pixels("GBufferETexture", DXGI_FORMAT_B8G8R8A8_UNORM);
    const std::vector<uint8_t> ao_raw = ReadFile(DumpTexture(dump, "ScreenSpaceAOTexture"));
    ID3D12Resource* ao_tex =
        ao_raw.size() >= n ? ff7rt::test::UploadTexture(gpu, DXGI_FORMAT_R8_UNORM, width, height, {ao_raw}) : nullptr;
    // The tables' sizes from their dumps' JSON (the thin-film table 32 x 32, 9367's light texture 64 x 64 BC6H).
    const auto table = [&](const std::filesystem::path& bin, DXGI_FORMAT format, size_t texel_bytes) {
      std::string stem = bin.filename().string();
      stem = stem.substr(0, stem.find("_s0_"));
      const std::vector<uint8_t> info = ReadFile(bin.parent_path() / (stem + ".json"));
      const std::string json(info.begin(), info.end());
      const uint32_t w = ff7rt::test::JsonNumber(json, "width"), h = ff7rt::test::JsonNumber(json, "height");
      const std::vector<uint8_t> raw = ReadFile(bin);
      return w == 0 || raw.size() < size_t{w} * h * texel_bytes ? nullptr
                                                                : ff7rt::test::UploadTexture(gpu, format, w, h, {raw});
    };
    ID3D12Resource* film_tex = table(DumpTexture(dump, "View_ThinFilmTableTexture"), DXGI_FORMAT_B8G8R8A8_UNORM, 4);
    ID3D12Resource* source_tex =
        table(DumpTexture(textured_dump, "DeferredLightUniforms_SourceTexture"), DXGI_FORMAT_BC6H_UF16, 1);
    ID3D12Resource* inputs[] = {c_tex, d_tex, e_tex, ao_tex, film_tex, source_tex};
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_UNORM,
                                   DXGI_FORMAT_B8G8R8A8_UNORM,      DXGI_FORMAT_R8_UNORM,
                                   DXGI_FORMAT_B8G8R8A8_UNORM,      DXGI_FORMAT_BC6H_UF16};
    bool inputs_ok = true;
    for (UINT k = 0; k < 6; ++k) {
      inputs_ok = inputs_ok && inputs[k] != nullptr;
      if (inputs[k] != nullptr) put(kDirectSlot + k, inputs[k], formats[k]);
    }
    check(inputs_ok, "--direct: a light draw input missing from the dumps");

    // The GPU's sRGB decode of each byte as DirectLight reads G-buffer C (SrgbTable), for the numpy's check 3:
    // <prefix>_srgb.f32, 256 floats; and how far it is from the formula's.
    {
      std::vector<uint8_t> bytes(256 * 4);
      for (uint32_t b = 0; b < 256; ++b)
        for (uint32_t c = 0; c < 4; ++c) bytes[b * 4 + c] = static_cast<uint8_t>(c == 3 ? 255 : b);
      ID3D12Resource* ramp = ff7rt::test::UploadTexture(gpu, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 256, 1, {bytes});
      ID3D12Resource* table_out = gpu.Uav(1024);
      put(kDirectSlot, ramp, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
      dispatch(srgb_pso, light_cb, table_out, nullptr);
      put(kDirectSlot, c_tex, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
      const std::vector<float> decode = gpu.ReadArray<float>(table_out, 256);
      table_out->Release();
      ramp->Release();
      std::ofstream(direct[0] + "_srgb.f32", std::ios::binary)
          .write(reinterpret_cast<const char*>(decode.data()), 1024);
      double worst = 0.0;
      uint32_t worst_byte = 0;
      for (uint32_t b = 1; b < 256; ++b) {
        const double x = b / 255.0;
        const double exact = x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4);
        if (std::abs(decode[b] / exact - 1) > worst) {
          worst = std::abs(decode[b] / exact - 1);
          worst_byte = b;
        }
      }
      std::printf("direct light: the GPU's sRGB decode is the formula's within %.3f%% (byte %u farthest)\n",
                  100 * worst, worst_byte);
    }

    // The lamps drawn before the sun, and the shader of the textured lamp's draw (its dump's folder: eid_<eid>).
    struct DrawnLight {
      uint32_t eid;
      std::string shader;
    };
    std::vector<DrawnLight> before_sun;
    std::string textured_shader;
    const std::string textured_eid = textured_dump.filename().string().substr(4);
    std::ifstream txt(lights_dir + "/lights.txt");
    for (std::string line; std::getline(txt, line);) {
      if (line.empty() || !std::isdigit(static_cast<unsigned char>(line[0]))) continue;
      std::istringstream words(line);
      std::string eid, pass, view_name, shader;
      words >> eid >> pass >> view_name >> shader;
      if (eid == textured_eid) textured_shader = shader;
      if (line.find(" [1, 1] |") != std::string::npos)
        before_sun.push_back({static_cast<uint32_t>(std::stoul(eid)), shader});
    }
    check(!before_sun.empty() && !textured_shader.empty(), "--direct: no unshadowed lamps or no textured lamp found");

    // One lamp's dispatch adding into `sums` (DirectLight's constants: c[11] the rays, c[12] what it adds, c[13] the
    // rays' weight).
    constexpr uint32_t kRays = 64, kRayDispatches = 4;
    const auto add = [&](ID3D12Resource* sums, ID3D12Resource* cb, uint32_t flags, uint32_t rays, float weight,
                         uint32_t frame) {
      dispatch(direct_pso, cb, sums, [&](uint32_t* c) {
        c[8] = shadow_stop == "bounce" ? 3u : 1u;
        c[9] = frame;
        memcpy(c + 10, &clearance, 4);
        c[11] = rays;
        c[12] = flags;
        memcpy(c + 13, &weight, 4);
      });
    };
    ID3D12Resource* lamps_sum = gpu.Uav(n * 64);
    ID3D12Resource* shadowed_sum = gpu.Uav(n * 64);
    // The same lamp shader draws several fixtures with different emission patterns.
    // A legacy single-pattern capture needs no per-draw manifest.
    std::map<uint32_t, std::string> sources;
    std::map<std::string, ID3D12Resource*> patterns;
    std::ifstream manifest(direct[0] + "_sources.txt");
    for (std::string line; std::getline(manifest, line);) {
      std::istringstream fields(line);
      uint32_t eid = 0;
      std::string file;
      if (!(fields >> eid >> std::ws) || !std::getline(fields, file) || file.empty()) {
        check(false, "malformed source texture manifest");
        continue;
      }
      sources[eid] = file;
      if (patterns.count(file) != 0) continue;
      const std::vector<uint8_t> raw = ReadFile(file);
      auto* texture =
          raw.size() == 4096 ? ff7rt::test::UploadTexture(gpu, DXGI_FORMAT_BC6H_UF16, 64, 64, {raw}) : nullptr;
      check(texture != nullptr, "missing or malformed BC6H source image");
      patterns[file] = texture;
    }
    ff7rt::screen::Pass pattern_pass;
    const bool ready = pattern_pass.Initialize(gpu.device, &error);
    check(ready, "lamp pattern capture pipeline: " + error);
    ff7rt::lamps::PatternSlots slots;
    std::map<uint32_t, uint32_t> pattern_keys;
    uint32_t textured = 0;
    for (const DrawnLight& l : before_sun) {
      const std::vector<uint8_t> bytes = ReadFile(lights_dir + "/uniforms_e" + std::to_string(l.eid) + ".bin");
      if (bytes.size() < sizeof(ff7rt::lamps::GameUniforms)) {
        check(false, "--direct: lamp " + std::to_string(l.eid) + " has no uniforms");
        continue;
      }
      ID3D12Resource* cb = gpu.Upload(bytes);
      const bool has_texture = l.shader == textured_shader;
      textured += has_texture ? 1 : 0;
      ID3D12Resource* image = source_tex;
      if (has_texture && !patterns.empty()) {
        const auto it = sources.find(l.eid);
        check(it != sources.end(), "missing source image for textured lamp " + std::to_string(l.eid));
        if (it != sources.end()) image = patterns.at(it->second);
        put(kDirectSlot + 5, image, DXGI_FORMAT_BC6H_UF16);
      }
      if (has_texture && ready && image) {
        ff7rt::lamps::GameUniforms uniforms;
        memcpy(&uniforms, bytes.data(), sizeof(uniforms));
        ff7rt::lamps::Lamp lamp{};
        const bool active = ff7rt::lamps::FromUniforms(uniforms, &lamp);
        const uint32_t key = active ? slots.Take(lamp, 1) : 0;
        check(!active || key != 0, "no slot for an active lamp");
        pattern_keys[l.eid] = key;
        if (key) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            D3D12_GPU_DESCRIPTOR_HANDLE descriptor = heap->GetGPUDescriptorHandleForHeapStart();
            descriptor.ptr += size_t{kDirectSlot + 5} * increment;
            list->SetDescriptorHeaps(1, &heap);
            ff7rt::capture::ListWork work{};
            ff7rt::compute::Transition(list, image, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            const auto address = manager.WriteLampPattern(list, &work, key);
            pattern_pass.RecordLampPattern(list, {}, descriptor, address, uniforms.direction, uniforms.tangent, key);
            ff7rt::compute::Transition(list, image, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            manager.ReturnToCommon(list, &work);
          });
        }
      }
      add(lamps_sum, cb, 1u | (has_texture ? 2u : 0u), 0, 0.0f, 0);
      cb->Release();
    }
    pattern_pass.Shutdown();
    if (!patterns.empty()) {
      put(kDirectSlot + 5, source_tex, DXGI_FORMAT_BC6H_UF16);
      for (const auto& it : patterns)
        if (it.second != nullptr) it.second->Release();
      std::printf("direct light: %zu lamp patterns across %u draws\n", patterns.size(), textured);
    }
    std::vector<std::vector<std::string>> shadowed_lamps = {{argv[8], argv[7]}};
    for (const std::vector<std::string>& pair : more_lamps)
      if (pair.size() == 2) shadowed_lamps.push_back(pair);
    uint32_t frame = 7000;
    for (const std::vector<std::string>& pair : shadowed_lamps) {
      const std::vector<uint8_t> bytes = ReadFile(pair[0]), att = ReadFile(pair[1]);
      ID3D12Resource* att_tex = ff7rt::test::PixelTexture(gpu, att, width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
      if (bytes.size() < sizeof(ff7rt::lamps::GameUniforms) || att_tex == nullptr) {
        check(false, "--direct: a shadowed lamp's uniforms or attenuation are missing");
        if (att_tex != nullptr) att_tex->Release();
        continue;
      }
      put(kAttenuationSlot, att_tex, DXGI_FORMAT_B8G8R8A8_UNORM);
      ID3D12Resource* cb = gpu.Upload(bytes);
      for (uint32_t k = 0; k < kRayDispatches; ++k, frame += kRays)
        add(shadowed_sum, cb, k == 0 ? 1u | 4u : 0u, kRays, 1.0f / kRayDispatches, frame);
      cb->Release();
      put(kAttenuationSlot, nullptr, DXGI_FORMAT_B8G8R8A8_UNORM);
      att_tex->Release();
    }
    // The sun, unshadowed (GameSunRadiance, for the numpy's check 3): its diffuse and specular.
    ID3D12Resource* sun_sum = gpu.Uav(n * 32);
    {
      const std::vector<uint8_t> bytes = ReadFile(lights_dir + "/uniforms_e" + std::to_string(sun_eid) + ".bin");
      check(bytes.size() >= sizeof(ff7rt::lamps::GameUniforms), "--direct: no uniforms for the sun");
      if (bytes.size() >= sizeof(ff7rt::lamps::GameUniforms)) {
        ID3D12Resource* cb = gpu.Upload(bytes);
        add(sun_sum, cb, 1u | 8u, 0, 0.0f, 0);
        cb->Release();
      }
    }
    const std::vector<float> lamps = gpu.ReadArray<float>(lamps_sum, n * 16);
    const std::vector<float> shadowed = gpu.ReadArray<float>(shadowed_sum, n * 16);
    const std::vector<float> sun = gpu.ReadArray<float>(sun_sum, n * 8);
    lamps_sum->Release();
    shadowed_sum->Release();
    sun_sum->Release();

    const auto save = [&](const std::string& path, const std::vector<float>& planes) {
      std::vector<float> rgb(planes.size() / 4 * 3);
      for (size_t i = 0; i < planes.size() / 4; ++i)
        for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = planes[i * 4 + c];
      std::ofstream(path, std::ios::binary)
          .write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size() * 4));
    };
    save(direct[0] + "_lamps.f32", lamps);
    save(direct[0] + "_shadowed.f32", shadowed);
    save(direct[0] + "_sun.f32", sun);

    // The game's light: the scene colour a range of draws added, over pre-exposure (rgb a pixel).
    float pre_exposure = 1.0f;
    memcpy(&pre_exposure, view_bytes.data() + FF7RT_VIEW_PRE_EXPOSURE, 4);
    const auto colour = [&](uint32_t eid, const char* when) {
      const std::vector<uint8_t> raw = ReadFile(targets / ("target_" + std::to_string(eid) + "_" + when + ".bin"));
      std::vector<double> rgb(n * 3, 0.0);
      const uint16_t* h = reinterpret_cast<const uint16_t*>(raw.data());
      if (raw.size() >= n * 8)
        for (size_t i = 0; i < n; ++i)
          for (int c = 0; c < 3; ++c) rgb[i * 3 + c] = HalfToFloat(h[i * 4 + c]) / pre_exposure;
      check(raw.size() >= n * 8, "--direct: no scene colour " + std::to_string(eid) + " " + when);
      return rgb;
    };
    const auto lum = [](const double* c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; };
    const auto plane_lum = [&](const std::vector<float>& planes, size_t plane, size_t i) {
      const float* c = planes.data() + (plane * n + i) * 4;
      return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
    };
    // numpy's percentiles (linear between the nearest ranks) at 10, 25, 50, 75 and 90.
    const auto percentiles = [](std::vector<double> v) {
      std::sort(v.begin(), v.end());
      std::vector<double> out;
      for (const double q : {10.0, 25.0, 50.0, 75.0, 90.0}) {
        const double at = q / 100.0 * double(v.size() - 1);
        const size_t lo = static_cast<size_t>(at), hi = std::min(lo + 1, v.size() - 1);
        out.push_back(v[lo] + (v[hi] - v[lo]) * (at - double(lo)));
      }
      return out;
    };
    // Per shading model (G-buffer B's alpha & 15), the game's light over ours where ours is above the 20th
    // percentile of its lit pixels: model 1 (default lit) within `median` at the median, `quartiles` at the 25th and
    // 75th; every other model with 50 pixels or more within 5% at the median.
    const auto by_model = [&](const char* what, const std::vector<double>& game, const std::vector<double>& ours,
                              double median, double quartiles) {
      std::vector<double> lit;
      for (size_t i = 0; i < n; ++i)
        if (ours[i] > 0) lit.push_back(ours[i]);
      if (lit.empty()) {
        check(false, std::string(what) + ": no pixel lit");
        return;
      }
      const size_t k = static_cast<size_t>(0.2 * double(lit.size() - 1));
      std::nth_element(lit.begin(), lit.begin() + static_cast<std::ptrdiff_t>(k), lit.end());
      const double floor = lit[k];
      std::vector<std::vector<double>> ratios(16);
      std::vector<double> game_sum(16, 0.0), ours_sum(16, 0.0);
      for (size_t i = 0; i < n; ++i) {
        if (!(ours[i] > floor)) continue;
        const uint32_t model = gbuffer_b_raw[i * 4 + 3] & 15u;
        ratios[model].push_back(game[i] / ours[i]);
        game_sum[model] += game[i];
        ours_sum[model] += ours[i];
      }
      for (uint32_t model = 0; model < 16; ++model) {
        if (ratios[model].size() < 50) continue;
        const std::vector<double> p = percentiles(ratios[model]);
        std::printf(
            "direct light, %s, model %u: %zu px, the game's over ours at 10/25/50/75/90%%: %.4f %.4f %.4f "
            "%.4f %.4f; over all %.4f\n",
            what, model, ratios[model].size(), p[0], p[1], p[2], p[3], p[4], game_sum[model] / ours_sum[model]);
        const std::string name = std::string(what) + ", model " + std::to_string(model);
        if (model == 1) {
          check(std::abs(p[2] - 1) <= median,
                name + ": the median pixel off by more than " + std::to_string(median * 100) + "%");
          check(std::abs(p[1] - 1) <= quartiles && std::abs(p[3] - 1) <= quartiles,
                name + ": the 25th or 75th percentile off by more than " + std::to_string(quartiles * 100) + "%");
        } else {
          check(std::abs(p[2] - 1) <= 0.05, name + ": the median pixel off by more than 5%");
        }
      }
    };

    // Check 1 on the HLSL: the lamps before the sun, unshadowed, against the scene colour they added.
    const std::vector<double> sun_before = colour(sun_eid, "before");
    const std::vector<double> first_before = colour(before_sun.empty() ? 0 : before_sun.front().eid, "before");
    std::vector<double> game_l(n), ours_l(n);
    for (size_t i = 0; i < n; ++i) {
      double d[3];
      for (int c = 0; c < 3; ++c) d[c] = sun_before[i * 3 + c] - first_before[i * 3 + c];
      game_l[i] = lum(d);
      ours_l[i] = plane_lum(lamps, 0, i) + plane_lum(lamps, 1, i);
    }
    std::printf(
        "direct light: %zu lamps before the sun (%u with the light texture), %zu shadowed after it, "
        "pre-exposure %.6g\n",
        before_sun.size(), textured, shadowed_lamps.size(), pre_exposure);
    by_model("the lamps before the sun", game_l, ours_l, 0.01, 0.03);

    // The shadowed lamps: the scene colour they added, against ours through the game's shadow (its transcription:
    // as check 1) and through our rays (check 4: per 64 px tile, the median tile within 5%).
    const std::vector<double> sun_after = colour(sun_eid, "after"), last_after = colour(last_eid, "after");
    std::vector<double> game_s(n), through_game(n), through_ours(n), unshadowed(n);
    for (size_t i = 0; i < n; ++i) {
      double d[3];
      for (int c = 0; c < 3; ++c) d[c] = last_after[i * 3 + c] - sun_after[i * 3 + c];
      game_s[i] = lum(d);
      through_game[i] = plane_lum(shadowed, 3, i);
      through_ours[i] = plane_lum(shadowed, 2, i);
      unshadowed[i] = plane_lum(shadowed, 0, i) + plane_lum(shadowed, 1, i);
    }
    by_model("the shadowed lamps through the game's shadow", game_s, through_game, 0.01, 0.03);
    constexpr uint32_t kTile = 64;
    const uint32_t tiles_x = (width + kTile - 1) / kTile, tiles_y = (height + kTile - 1) / kTile;
    std::vector<double> tile_game(size_t{tiles_x} * tiles_y, 0.0), tile_ours(tile_game), tile_free(tile_game),
        tile_their(tile_game);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
        tile_game[t] += game_s[i];
        tile_ours[t] += through_ours[i];
        tile_free[t] += unshadowed[i];
        tile_their[t] += through_game[i];
      }
    std::vector<double> lit_tiles;
    for (const double v : tile_free)
      if (v > 0) lit_tiles.push_back(v);
    if (!lit_tiles.empty()) {
      std::sort(lit_tiles.begin(), lit_tiles.end());
      const double floor = lit_tiles[lit_tiles.size() / 5];
      std::vector<double> ratio, shadow_gap;
      size_t past = 0;
      for (size_t t = 0; t < tile_free.size(); ++t) {
        if (!(tile_free[t] > floor)) continue;
        ratio.push_back(tile_ours[t] > 0 ? tile_game[t] / tile_ours[t] : 1e9);
        const double gap = std::abs(tile_game[t] - tile_ours[t]) / tile_free[t];
        shadow_gap.push_back(gap);
        past += gap > 0.05 ? 1 : 0;
      }
      const std::vector<double> p = percentiles(ratio), g = percentiles(shadow_gap);
      double game_all = 0, ours_all = 0, free_all = 0, their_all = 0;
      for (size_t t = 0; t < tile_free.size(); ++t) {
        game_all += tile_game[t];
        ours_all += tile_ours[t];
        free_all += tile_free[t];
        their_all += tile_their[t];
      }
      std::printf(
          "direct light, the shadowed lamps through our rays (%u a pixel), %zu tiles of %u px: the game's "
          "over ours at 10/25/50/75/90%%: %.4f %.4f %.4f %.4f %.4f; their difference over the unshadowed "
          "light at 50/75/90%%: %.4f %.4f %.4f, %zu tiles past 5%%; over all: the game %.4f, ours through "
          "the game's shadow %.4f, through our rays %.4f of the unshadowed\n",
          kRays * kRayDispatches, ratio.size(), kTile, p[0], p[1], p[2], p[3], p[4], g[2], g[3], g[4], past,
          game_all / free_all, their_all / free_all, ours_all / free_all);
      check(std::abs(p[2] - 1) <= 0.05, "direct light through our rays: the median tile off by more than 5%");
    } else {
      check(false, "direct light: the shadowed lamps light no tile");
    }

    // --- Build 67: ReSTIR DI (every kept lamp's direct light at a fixed cost, one shadow ray a pixel a frame) ---
    if (!shadows_only) {
      std::vector<ff7rt::lamps::Lamp> all_lamps;
      for (const DrawnLight& l : before_sun) {
        const std::vector<uint8_t> bytes = ReadFile(lights_dir + "/uniforms_e" + std::to_string(l.eid) + ".bin");
        if (bytes.size() >= sizeof(ff7rt::lamps::GameUniforms)) {
          ff7rt::lamps::GameUniforms u = {};
          memcpy(&u, bytes.data(), sizeof(u));
          ff7rt::lamps::Lamp lp = {};
          if (ff7rt::lamps::FromUniforms(u, &lp) && !lp.FromNowhere()) {
            lp.key = pattern_keys[l.eid];
            all_lamps.push_back(lp);
          }
        }
      }
      for (const std::vector<std::string>& pair : shadowed_lamps) {
        const std::vector<uint8_t> bytes = ReadFile(pair[0]);
        if (bytes.size() >= sizeof(ff7rt::lamps::GameUniforms)) {
          ff7rt::lamps::GameUniforms u = {};
          memcpy(&u, bytes.data(), sizeof(u));
          ff7rt::lamps::Lamp lp = {};
          if (ff7rt::lamps::FromUniforms(u, &lp) && !lp.FromNowhere()) all_lamps.push_back(lp);
        }
      }
      const auto lamp_to_uniforms = [](const ff7rt::lamps::Lamp& lp) {
        ff7rt::lamps::GameUniforms u = {};
        memcpy(u.position, lp.position, 12);
        u.inv_radius = lp.inv_radius;
        memcpy(u.color, lp.color, 12);
        memcpy(u.direction, lp.direction, 12);
        u.spot_angles[0] = lp.spot_cos;
        u.spot_angles[1] = lp.spot_scale;
        u.source_radius = lp.source_radius;
        u.distance_fade_mad[0] = lp.extra;  // for the rebuilt reference CB
        memcpy(&u.padding0, &lp.key, sizeof(lp.key));
        return u;
      };
      const auto build_ring = [&](const std::vector<ff7rt::lamps::Lamp>& ls, ff7rt::lamps::GridStats* st) {
        std::vector<uint8_t> bytes(ls.size() * sizeof(ff7rt::lamps::Lamp));
        if (!ls.empty()) memcpy(bytes.data(), ls.data(), bytes.size());
        ff7rt::lamps::BuildGrid(ls.data(), static_cast<uint32_t>(ls.size()), &bytes, st);
        return bytes;
      };

      ff7rt::lamps::GridStats ring_stats = {};
      const std::vector<uint8_t> ring_bytes = build_ring(all_lamps, &ring_stats);
      ID3D12Resource* ring_buf = gpu.Default(ring_bytes.data(), ring_bytes.size());
      std::vector<uint32_t> id_remap(all_lamps.size());
      for (uint32_t i = 0; i < id_remap.size(); ++i) id_remap[i] = i;
      ID3D12Resource* remap_buf = gpu.Default(id_remap.data(), id_remap.size() * 4);

      // Pack all 130 rebuilt lamp CBs into one 256-byte-aligned upload buffer for the reference and 1-ray baseline.
      std::vector<uint8_t> all_cbs(all_lamps.size() * 256, 0);
      for (size_t i = 0; i < all_lamps.size(); ++i) {
        const ff7rt::lamps::GameUniforms u = lamp_to_uniforms(all_lamps[i]);
        memcpy(all_cbs.data() + i * 256, &u, sizeof(u));
      }
      ID3D12Resource* all_cbs_buf = gpu.Upload(all_cbs);

      // Reference: every ring lamp through 64 soft rays to its source (DirectLight lamp by lamp).
      constexpr uint32_t kDiRefRays = 64;
      ID3D12Resource* di_ref_sum = gpu.Uav(n * 64);
      const auto bind_common = [&](ID3D12GraphicsCommandList* list, ID3D12PipelineState* form, ID3D12Resource* out_uav,
                                   ID3D12Resource* res_uav, ID3D12Resource* hist_uav, ID3D12Resource* fl_uav,
                                   ID3D12Resource* lamps_srv, ID3D12Resource* remap_srv) {
        list->SetDescriptorHeaps(1, &heap);
        list->SetComputeRootSignature(root);
        list->SetPipelineState(form);
        list->SetComputeRootDescriptorTable(0, heap->GetGPUDescriptorHandleForHeapStart());
        list->SetComputeRootShaderResourceView(1, manager.tlas()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(2, manager.records()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(3, manager.soup_uv()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(4, manager.masks()->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(5, out_uav->GetGPUVirtualAddress());
        list->SetComputeRootConstantBufferView(6, view->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(9, res_uav->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(10, lamps_srv->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(11, remap_srv->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(12, hist_uav->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(13, fl_uav->GetGPUVirtualAddress());
      };
      const auto uav_barrier = [](ID3D12GraphicsCommandList* list, ID3D12Resource* res) {
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        b.UAV.pResource = res;
        list->ResourceBarrier(1, &b);
      };

      manager.AlphaLimits(local_constants.alpha_limits);
      uint32_t base_c[ff7rt::screen::kConstants];
      ff7rt::screen::PackConstants(local_constants, base_c);
      base_c[4] = width;
      // Keep the original bounce experiment. The PT comparator must use
      // the actual stop distance and preserve the same authored fill.
      base_c[8] = shadow_stop == "bounce" ? 3u : shadow_stop == "pt" ? 5u : 1u;
      memcpy(base_c + 10, &clearance, 4);

      for (size_t start = 0; start < all_lamps.size(); start += 32) {
        const size_t end = std::min(start + 32, all_lamps.size());
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          bind_common(list, direct_pso, di_ref_sum, hits, hits, hits, ring_buf, remap_buf);
          const float weight = 1.0f;
          for (size_t i = start; i < end; ++i) {
            uint32_t c[ff7rt::screen::kConstants];
            memcpy(c, base_c, sizeof(c));
            c[9] = 9000u + static_cast<uint32_t>(i) * kDiRefRays;
            c[11] = kDiRefRays;
            c[12] = 1u | 32u | (player ? 64u : 0u);  // also accumulate unshadowed diffuse + specular into planes 0 & 1
            memcpy(c + 13, &weight, 4);
            list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
            list->SetComputeRootConstantBufferView(8, all_cbs_buf->GetGPUVirtualAddress() + i * 256);
            list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
            uav_barrier(list, di_ref_sum);
          }
        });
      }
      const std::vector<float> di_ref = gpu.ReadArray<float>(di_ref_sum, n * 16);
      di_ref_sum->Release();

      std::vector<double> ref_lum(n, 0.0);
      double total_error = 0, energy = 0;
      for (size_t i = 0; i < n; ++i) {
        ref_lum[i] = plane_lum(di_ref, 2, i);
        const double expected = ours_l[i] + unshadowed[i];
        total_error += std::abs(plane_lum(di_ref, 0, i) + plane_lum(di_ref, 1, i) - expected);
        energy += expected;
      }
      const double discrepancy = total_error / std::max(energy, 1e-9);
      std::printf("ReSTIR DI (%zu lamps, grid %ux%ux%u %.0f cm, most live %u): summed angular image error %.6f%%\n",
                  all_lamps.size(), ring_stats.dims[0], ring_stats.dims[1], ring_stats.dims[2], ring_stats.cell,
                  ring_stats.most_own, 100.0 * discrepancy);
      check(discrepancy < 0.0001, "captured image differs from direct texture lookup");

      std::vector<double> di_tile_ref(size_t{tiles_x} * tiles_y, 0.0);
      std::vector<uint32_t> tile_px(size_t{tiles_x} * tiles_y, 0);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
          di_tile_ref[t] += ref_lum[i];
          ++tile_px[t];
        }
      std::vector<double> di_lit_tiles;
      for (const double v : di_tile_ref)
        if (v > 0) di_lit_tiles.push_back(v);
      std::sort(di_lit_tiles.begin(), di_lit_tiles.end());
      const double di_tile_floor = di_lit_tiles.empty() ? 0.0 : di_lit_tiles[di_lit_tiles.size() / 5];
      std::vector<uint8_t> di_lit_px(n, 0);
      std::vector<double> noise_denom(n, 0.0);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
          if (di_tile_ref[t] > di_tile_floor && ref_lum[i] > 0) {
            di_lit_px[i] = 1;
            noise_denom[i] = std::max(ref_lum[i], 0.1 * di_tile_ref[t] / double(tile_px[t]));
          }
        }

      // Helper to compute Check 2 (noise) and Check 3 (correlation) from 32 frames of FrameLight.
      constexpr uint32_t kNoiseFrames = 32;
      const auto measure_noise = [&](const std::vector<std::vector<float>>& seq, double* p50, double* p90,
                                     double* p_mean, double* c_right, double* c_below, double* c_next) {
        std::vector<double> mean(n, 0.0), sd(n, 0.0);
        std::vector<double> rel;
        rel.reserve(n / 2);
        double rel_sum = 0.0;
        for (size_t i = 0; i < n; ++i) {
          if (!di_lit_px[i]) continue;
          double s1 = 0.0, s2 = 0.0;
          for (uint32_t f = 0; f < kNoiseFrames; ++f) {
            const double v = seq[f][i];
            s1 += v;
            s2 += v * v;
          }
          const double m = s1 / kNoiseFrames;
          const double var = std::max(0.0, (s2 - s1 * m) / (kNoiseFrames - 1));
          const double d = std::sqrt(var);
          mean[i] = m;
          sd[i] = d;
          const double r = d / noise_denom[i];
          rel.push_back(r);
          rel_sum += r;
        }
        const std::vector<double> np = rel.empty() ? std::vector<double>(5, 0.0) : percentiles(rel);
        *p50 = np[2];
        *p90 = np[4];
        *p_mean = rel.empty() ? 0.0 : rel_sum / double(rel.size());
        const auto corr = [&](int dx, int dy, int df) {
          double sa = 0, sb = 0, sab = 0, saa = 0, sbb = 0, cnt = 0;
          for (uint32_t f = 0; f + df < kNoiseFrames; ++f)
            for (uint32_t y = 0; y + dy < height; ++y)
              for (uint32_t x = 0; x + dx < width; ++x) {
                const size_t a_at = size_t{y} * width + x, b_at = size_t{y + dy} * width + x + dx;
                if (!di_lit_px[a_at] || !di_lit_px[b_at] || !(sd[a_at] > 1e-6) || !(sd[b_at] > 1e-6)) continue;
                const double a = (seq[f][a_at] - mean[a_at]) / sd[a_at];
                const double b = (seq[f + df][b_at] - mean[b_at]) / sd[b_at];
                sa += a;
                sb += b;
                sab += a * b;
                saa += a * a;
                sbb += b * b;
                ++cnt;
              }
          const double ca = saa - sa * sa / cnt, cb = sbb - sb * sb / cnt;
          return cnt > 1 && ca > 0 && cb > 0 ? (sab - sa * sb / cnt) / std::sqrt(ca * cb) : 0.0;
        };
        *c_right = corr(1, 0, 0);
        *c_below = corr(0, 1, 0);
        *c_next = corr(0, 0, 1);
      };

      // 1-ray-per-lamp baseline (32 frames) for Check 2.
      ID3D12Resource* fl_uav = gpu.Uav(n * 4);
      ID3D12Resource* di_out = gpu.Uav(n * 64);  // 4 planes when DirectLight runs; plane 0 for ReSTIR DI
      ID3D12Resource* di_res = gpu.Uav(n * 16);
      ID3D12Resource* di_hist = gpu.Uav(n * 16);
      std::vector<uint8_t> zero_bytes(n * 16, 0);
      ID3D12Resource* zero_uav_src = gpu.Upload(zero_bytes);
      const auto zero_buf = [&](ID3D12Resource* dst, size_t bytes) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) { list->CopyBufferRegion(dst, 0, zero_uav_src, 0, bytes); });
      };

      std::vector<std::vector<float>> base_seq(kNoiseFrames);
      for (uint32_t f = 0; f < kNoiseFrames; ++f) {
        zero_buf(fl_uav, n * 4);
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          bind_common(list, direct_pso, di_out, hits, hits, fl_uav, ring_buf, remap_buf);
          const float weight = 1.0f;
          for (size_t i = 0; i < all_lamps.size(); ++i) {
            uint32_t c[ff7rt::screen::kConstants];
            memcpy(c, base_c, sizeof(c));
            c[9] = 20000u + f;
            c[11] = 1u;
            c[12] = 16u | 32u | (player ? 64u : 0u);  // write luminance into FrameLight
            memcpy(c + 13, &weight, 4);
            list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
            list->SetComputeRootConstantBufferView(8, all_cbs_buf->GetGPUVirtualAddress() + i * 256);
            list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
            uav_barrier(list, fl_uav);
          }
        });
        base_seq[f] = gpu.ReadArray<float>(fl_uav, n);
      }
      double base_p50 = 0, base_p90 = 0, base_mean = 0, base_cr = 0, base_cb = 0, base_cn = 0;
      measure_noise(base_seq, &base_p50, &base_p90, &base_mean, &base_cr, &base_cb, &base_cn);
      std::printf(
          "ReSTIR DI baseline (1 ray/lamp, %u frames): noise 50/90%%/mean %.4f %.4f %.4f; corr right %.3f "
          "below %.3f next %.3f\n",
          kNoiseFrames, base_p50, base_p90, base_mean, base_cr, base_cb, base_cn);

      // Run a ReSTIR DI configuration: warmup frames, then 256 frames (last 32 read back for noise & correlation).
      constexpr uint32_t kDiAvgFrames = 256;
      const auto run_di = [&](const char* name, uint32_t di_flags, uint32_t candidates, float m_cap, float radius,
                              bool shuffle, uint32_t warmup, bool check_bounds) {
        zero_buf(di_hist, n * 16);
        zero_buf(di_out, n * 16);
        const uint32_t lamp_cnt = static_cast<uint32_t>(all_lamps.size());
        auto make_c = [&](uint32_t f, uint32_t flags_in) {
          uint32_t c[ff7rt::screen::kConstants];
          memcpy(c, base_c, sizeof(c));
          c[9] = f;
          c[15] = lamp_cnt;
          c[16] = flags_in;
          c[17] = candidates;
          memcpy(c + 18, &m_cap, 4);
          memcpy(c + 19, &radius, 4);
          return std::vector<uint32_t>(c, c + ff7rt::screen::kConstants);
        };

        std::vector<uint32_t> prev_to_orig(lamp_cnt);
        for (uint32_t i = 0; i < lamp_cnt; ++i) prev_to_orig[i] = i;
        std::vector<std::vector<float>> seq(kNoiseFrames);

        const auto run_range = [&](uint32_t f_begin, uint32_t f_end, bool record_seq, uint32_t seq_base) {
          if (!shuffle) {
            const uint32_t step = record_seq ? 1u : 16u;
            for (uint32_t f0 = f_begin; f0 < f_end; f0 += step) {
              const uint32_t f1 = std::min(f0 + step, f_end);
              gpu.Run([&](ID3D12GraphicsCommandList* list) {
                for (uint32_t f = f0; f < f1; ++f) {
                  const std::vector<uint32_t> c = make_c(f, di_flags);
                  bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, ring_buf, remap_buf);
                  list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c.data(), 0);
                  list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
                  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                  uav_barrier(list, di_res);
                  list->SetPipelineState(di_shade_pso);
                  list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                  uav_barrier(list, di_hist);
                  uav_barrier(list, di_out);
                  uav_barrier(list, fl_uav);
                }
              });
              if (record_seq) seq[f0 - seq_base] = gpu.ReadArray<float>(fl_uav, n);
            }
          } else {
            for (uint32_t f = f_begin; f < f_end; ++f) {
              // Deterministic Fisher-Yates shuffle of all_lamps each frame + LampRemap from last frame's order.
              std::vector<uint32_t> perm(lamp_cnt);
              for (uint32_t i = 0; i < lamp_cnt; ++i) perm[i] = i;
              uint32_t s = f * 0x9E3779B1u ^ 0x517CC1B7u;
              for (uint32_t i = lamp_cnt - 1; i > 0; --i) {
                s ^= s << 13;
                s ^= s >> 17;
                s ^= s << 5;
                std::swap(perm[i], perm[s % (i + 1)]);
              }
              std::vector<uint32_t> orig_to_cur(lamp_cnt);
              std::vector<ff7rt::lamps::Lamp> shuf(lamp_cnt);
              for (uint32_t i = 0; i < lamp_cnt; ++i) {
                orig_to_cur[perm[i]] = i;
                shuf[i] = all_lamps[perm[i]];
              }
              std::vector<uint32_t> remap(lamp_cnt);
              for (uint32_t old_i = 0; old_i < lamp_cnt; ++old_i) remap[old_i] = orig_to_cur[prev_to_orig[old_i]];
              prev_to_orig = perm;

              const std::vector<uint8_t> sb = build_ring(shuf, nullptr);
              ID3D12Resource* s_ring = gpu.Upload(sb);
              ID3D12Resource* s_remap = gpu.Upload(remap);
              const std::vector<uint32_t> c = make_c(f, di_flags | 4u);  // kDiRemap
              gpu.Run([&](ID3D12GraphicsCommandList* list) {
                bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, s_ring, s_remap);
                list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c.data(), 0);
                list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
                list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                uav_barrier(list, di_res);
                list->SetPipelineState(di_shade_pso);
                list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                uav_barrier(list, di_hist);
              });
              s_ring->Release();
              s_remap->Release();
              if (record_seq) seq[f - seq_base] = gpu.ReadArray<float>(fl_uav, n);
            }
          }
        };

        const uint32_t f_base = 30000u;
        if (warmup > 0) {
          run_range(f_base, f_base + warmup, false, 0);
          zero_buf(di_out, n * 16);
        }
        const uint32_t f_start = f_base + warmup;
        const uint32_t f_noise = f_start + kDiAvgFrames - kNoiseFrames;
        run_range(f_start, f_noise, false, 0);
        run_range(f_noise, f_start + kDiAvgFrames, true, f_noise);

        const std::vector<float> accum = gpu.ReadArray<float>(di_out, n * 4);
        std::vector<double> tile_di(size_t{tiles_x} * tiles_y, 0.0);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
            const float* p = accum.data() + i * 4;
            tile_di[t] += (0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) / double(kDiAvgFrames);
          }
        std::vector<double> ratios;
        double sum_di = 0.0, sum_ref = 0.0;
        for (size_t t = 0; t < di_tile_ref.size(); ++t) {
          sum_di += tile_di[t];
          sum_ref += di_tile_ref[t];
          if (di_tile_ref[t] > di_tile_floor) ratios.push_back(tile_di[t] / di_tile_ref[t]);
        }
        const std::vector<double> rp = ratios.empty() ? std::vector<double>(5, 0.0) : percentiles(ratios);
        const double overall = sum_ref > 0 ? sum_di / sum_ref : 0.0;
        double np50 = 0, np90 = 0, nmean = 0, cr = 0, cb = 0, cn = 0;
        measure_noise(seq, &np50, &np90, &nmean, &cr, &cb, &cn);
        std::printf(
            "ReSTIR DI [%s]: %u-frame tiles 10/25/50/75/90%% %.4f %.4f %.4f %.4f %.4f, view %.4f; "
            "noise 50/90%%/mean %.4f %.4f %.4f; corr right %.3f below %.3f next %.3f\n",
            name, kDiAvgFrames, rp[0], rp[1], rp[2], rp[3], rp[4], overall, np50, np90, nmean, cr, cb, cn);
        if (check_bounds) {
          const std::string tag = std::string("ReSTIR DI [") + name + "]";
          check(std::abs(rp[2] - 1.0) <= 0.02, tag + ": median tile off by more than 2%");
          check(std::abs(rp[0] - 1.0) <= 0.05 && std::abs(rp[4] - 1.0) <= 0.05,
                tag + ": 10th or 90th tile off by more than 5%");
          check(std::abs(overall - 1.0) <= 0.01, tag + ": view total off by more than 1%");
          check(np50 <= 0.10 && np90 <= 0.50, tag + ": noise exceeds 0.10 median or 0.50 at 90th");
          if (!shuffle)
            check(std::abs(cr) <= 0.1 && std::abs(cb) <= 0.1 && std::abs(cn) <= 0.1,
                  tag + ": noise correlation exceeds 0.1");
        }
      };

      if (di_sweep) {
        run_di("A: RIS 8", 0u, 8u, 0.0f, 16.0f, false, 0u, false);
        run_di("B: +temporal perm M20", 1u, 8u, 20.0f, 16.0f, false, 32u, false);
        run_di("B+vis: +visibility reuse", 1u | 8u, 8u, 20.0f, 16.0f, false, 32u, false);
        run_di("C1: +1 spatial r16", 1u | (1u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
        run_di("C2: +2 spatial r16", 1u | (2u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
        run_di("C1+vis: +1 spatial +vis", 1u | 8u | (1u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
        run_di("C2+vis: +2 spatial +vis", 1u | 8u | (2u << 8), 8u, 20.0f, 16.0f, false, 32u, false);
      } else if (!player) {
        // Default form (updated after sweep): form B (temporal permuted M20) + shuffled check.
        run_di("B: temporal perm M20", 1u, 8u, 20.0f, 16.0f, false, 32u, true);
        run_di("B: shuffled lamps", 1u, 8u, 20.0f, 16.0f, true, 32u, true);
      }

      // Stage 7 item 3: fused direct_light module (DirectLightPT + DirectLightFinish, 0 B alloca, PrevView motion).
      {
        std::string pt_err;
        check(ff7rt::direct_light::Initialize(gpu.device, width, height, &pt_err),
              "direct_light::Initialize failed: " + pt_err);
        if (ff7rt::direct_light::ready()) {
          const UINT inc = gpu.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
          const auto slot_handle = [&](UINT s) {
            return D3D12_GPU_DESCRIPTOR_HANDLE{heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t{s} * inc};
          };
          ID3D12Resource* fit_buf = gpu.Uav(ff7rt::scene_fit::BufferBytes(width, height));
          zero_buf(fit_buf, ff7rt::scene_fit::BufferBytes(width, height));

          ff7rt::direct_light::Inputs pt_in;
          pt_in.depth = slot_handle(0);
          pt_in.gbuffer_a = slot_handle(1);
          pt_in.gbuffer_b = slot_handle(2);
          pt_in.gbuffer_c = slot_handle(kDirectSlot + 0);
          pt_in.gbuffer_d = slot_handle(kDirectSlot + 1);
          pt_in.gbuffer_e = slot_handle(kDirectSlot + 2);
          pt_in.ao = slot_handle(kDirectSlot + 3);
          pt_in.thin_film = slot_handle(kDirectSlot + 4);
          pt_in.view = view->GetGPUVirtualAddress();
          pt_in.tlas = manager.tlas()->GetGPUVirtualAddress();
          pt_in.records = manager.records()->GetGPUVirtualAddress();
          pt_in.uv_soup = manager.soup_uv()->GetGPUVirtualAddress();
          pt_in.masks = manager.masks()->GetGPUVirtualAddress();
          manager.AlphaLimits(pt_in.alpha_limits);
          pt_in.fit = fit_buf->GetGPUVirtualAddress();
          pt_in.lamps = ring_buf->GetGPUVirtualAddress();
          pt_in.lamp_count = static_cast<uint32_t>(all_lamps.size());
          pt_in.width = width;
          pt_in.height = height;
          pt_in.lamp_clearance = clearance;
          pt_in.no_ssao = player;
          pt_in.no_glossy_ris = preset == "performance";
          pt_in.normal_bias = local_constants.normal_bias;
          pt_in.normal_scale = local_constants.normal_scale;
          pt_in.light_bias = local_constants.light_bias;
          pt_in.test_out = di_out->GetGPUVirtualAddress();

          // 1. Unbiasedness + noise over 256 frames (32 warmup).
          zero_buf(di_out, n * 16);
          for (uint32_t f0 = 0; f0 < 32; f0 += 16) {
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              list->SetDescriptorHeaps(1, &heap);
              for (uint32_t f = f0; f < f0 + 16; ++f) {
                pt_in.frame = 60000u + f;
                pt_in.fresh = (f == 0);
                pt_in.test_accumulate = false;
                ff7rt::direct_light::Record(list, pt_in);
              }
            });
          }
          zero_buf(di_out, n * 16);
          std::vector<std::vector<float>> pt_seq(kNoiseFrames);
          const uint32_t f_start = 60032u, f_noise = f_start + kDiAvgFrames - kNoiseFrames;
          for (uint32_t f0 = f_start; f0 < f_noise; f0 += 16) {
            const uint32_t f1 = std::min(f0 + 16, f_noise);
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              list->SetDescriptorHeaps(1, &heap);
              for (uint32_t f = f0; f < f1; ++f) {
                pt_in.frame = f;
                pt_in.fresh = false;
                pt_in.test_accumulate = true;
                ff7rt::direct_light::Record(list, pt_in);
              }
            });
          }
          for (uint32_t f = f_noise; f < f_start + kDiAvgFrames; ++f) {
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              list->SetDescriptorHeaps(1, &heap);
              pt_in.frame = f;
              pt_in.fresh = false;
              pt_in.test_accumulate = true;
              ff7rt::direct_light::Record(list, pt_in);
            });
            const std::vector<float> frame_raw = gpu.ReadArray<float>(di_out, n * 4);
            pt_seq[f - f_noise].resize(n);
            for (size_t i = 0; i < n; ++i) pt_seq[f - f_noise][i] = frame_raw[i * 4 + 3];
          }
          const std::vector<float> pt_accum = gpu.ReadArray<float>(di_out, n * 4);
          std::vector<double> tile_pt(size_t{tiles_x} * tiles_y, 0.0);
          for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
              const size_t i = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
              const float* p = pt_accum.data() + i * 4;
              tile_pt[t] += (0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) / double(kDiAvgFrames);
            }
          std::vector<double> ratios;
          double sum_pt = 0.0, sum_ref = 0.0;
          for (size_t t = 0; t < di_tile_ref.size(); ++t) {
            sum_pt += tile_pt[t];
            sum_ref += di_tile_ref[t];
            if (di_tile_ref[t] > di_tile_floor) ratios.push_back(tile_pt[t] / di_tile_ref[t]);
          }
          const std::vector<double> rp = ratios.empty() ? std::vector<double>(5, 0.0) : percentiles(ratios);
          const double overall = sum_ref > 0 ? sum_pt / sum_ref : 0.0;
          double np50 = 0, np90 = 0, nmean = 0, cr = 0, cb = 0, cn = 0;
          measure_noise(pt_seq, &np50, &np90, &nmean, &cr, &cb, &cn);
          std::printf(
              "DirectLightPT (fused Form B): %u-frame tiles 10/25/50/75/90%% %.4f %.4f %.4f %.4f %.4f, "
              "view %.4f; noise 50/90%%/mean %.4f %.4f %.4f; corr right %.3f below %.3f next %.3f\n",
              kDiAvgFrames, rp[0], rp[1], rp[2], rp[3], rp[4], overall, np50, np90, nmean, cr, cb, cn);
          check(std::abs(rp[2] - 1.0) <= 0.02, "DirectLightPT: median tile off by more than 2%");
          check(std::abs(rp[0] - 1.0) <= 0.05 && std::abs(rp[4] - 1.0) <= 0.05,
                "DirectLightPT: 10th or 90th tile off by more than 5%");
          check(std::abs(overall - 1.0) <= 0.01, "DirectLightPT: view total off by more than 1%");
          check(np50 <= 0.10 && np90 <= 0.50, "DirectLightPT: noise exceeds 0.10 median or 0.50 at 90th");
          check(std::abs(cr) <= 0.1 && std::abs(cb) <= 0.1 && std::abs(cn) <= 0.1,
                "DirectLightPT: noise correlation exceeds 0.1");

          if (player) {
            // On a settled view both presets can reuse exactly the same history. Each
            // of these samples is the first frame of a shot. Disoccluded glossy
            // surfaces take different direct-light paths in Performance and Quality.
            auto first = pt_in;
            first.cut = true;
            first.test_accumulate = false;
            const auto shoot = [&]() {
              gpu.Run([&](ID3D12GraphicsCommandList* list) {
                list->SetDescriptorHeaps(1, &heap);
                ff7rt::direct_light::Record(list, first);
              });
              return gpu.ReadArray<float>(di_out, n * 4);
            };
            double cut_sum = 0;
            size_t bad = 0, changed = 0;
            for (uint32_t f = 0; f < kNoiseFrames; ++f) {
              first.frame = 63000u + f;
              const auto values = shoot();
              for (size_t i = 0; i < n; ++i) {
                const float value = values[i * 4 + 3];
                pt_seq[f][i] = value;
                cut_sum += value;
                bad += !std::isfinite(value) || value < 0;
              }
            }
            first.no_glossy_ris = !first.no_glossy_ris;
            const auto other = shoot();
            for (size_t i = 0; i < n; ++i) changed += std::abs(other[i * 4 + 3] - pt_seq.back()[i]) > 1e-6f;
            measure_noise(pt_seq, &np50, &np90, &nmean, &cr, &cb, &cn);
            const double ratio = sum_ref > 0 ? cut_sum / (kNoiseFrames * sum_ref) : 0;
            std::printf(
                "DirectLightPT (%u cuts, %s): view %.4f; noise 50/90%%/mean %.4f %.4f %.4f; "
                "%zu changed with the other preset, %zu invalid\n",
                kNoiseFrames, preset.c_str(), ratio, np50, np90, nmean, changed, bad);
            check(bad == 0, "invalid first-frame light");
            // (Where every place has few lamps, each is asked by a ray of its own in either preset.)
            check((changed != 0) == (ring_stats.most_own > kFewLamps),
                  "the direct-light presets differ where no place has lamps to choose from, or nowhere at all");
            check(std::abs(ratio - 1) <= 0.02, "first-frame light off by over 2%");
            check(np50 <= 0.10 && np90 <= 0.50, "excessive first-frame noise");
          }

          // 2. Sun indoor occlusion + finite check (9367 is below decks: ceiling blocks overhead sun, 0 NaNs).
          {
            zero_buf(di_out, n * 16);
            ff7rt::direct_light::Inputs sun_in = pt_in;
            sun_in.has_sun = true;
            sun_in.sun_only = true;
            sun_in.fresh = true;
            sun_in.test_accumulate = false;
            sun_in.frame = 61000u;
            sun_in.sun_rows[8] = 10.0f;
            sun_in.sun_rows[9] = 10.0f;
            sun_in.sun_rows[10] = 10.0f;
            sun_in.sun_rows[12] = 0.0f;
            sun_in.sun_rows[13] = 0.0f;
            sun_in.sun_rows[14] = 1.0f;
            sun_in.sun_rows[24] = 0.00467f;
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              list->SetDescriptorHeaps(1, &heap);
              ff7rt::direct_light::Record(list, sun_in);
            });
            const std::vector<float> sun_raw = gpu.ReadArray<float>(di_out, n * 4);
            uint32_t sun_lit = 0, sun_bad = 0;
            for (size_t i = 0; i < n; ++i) {
              const float l = sun_raw[i * 4 + 3];
              if (!std::isfinite(l)) ++sun_bad;
              else if (l > 0.0f) ++sun_lit;
            }
            std::printf("DirectLightPT (sun indoor check): %u lit pixels, %u non-finite\n", sun_lit, sun_bad);
            check(sun_bad == 0, "DirectLightPT sun check produced non-finite output");
          }

          // Fit-transition sync (check_prev_fit) + EnsureSize/Tick deferred-release check under GBV:
          //   1->0 (prev=1, cur=0): AtLightingDraw ran the game's lights -> DirectLightPT skips (0 lit pixels).
          //   0->1 (prev=0, cur=1): AtLightingDraw skipped game lights -> DirectLightPT runs unshadowed (>0 lit).
          {
            std::vector<uint32_t> fit_words(ff7rt::scene_fit::BufferBytes(width, height) / 4, 0u);
            ID3D12Resource* full_fit = gpu.Uav(fit_words.size() * 4);
            const auto run_fit_case = [&](uint32_t cur, uint32_t prev) -> uint32_t {
              std::fill(fit_words.begin(), fit_words.end(), 0u);
              fit_words[0] = cur;
              fit_words[ff7rt::scene_fit::kPrevVerdictAt] = prev;
              ID3D12Resource* up = gpu.Upload(fit_words.data(), fit_words.size() * 4);
              zero_buf(di_out, n * 16);
              gpu.Run([&](ID3D12GraphicsCommandList* list) {
                list->CopyBufferRegion(full_fit, 0, up, 0, fit_words.size() * 4);
                D3D12_RESOURCE_BARRIER b = {};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition = {full_fit, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, D3D12_RESOURCE_STATE_COPY_DEST,
                                D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
                list->ResourceBarrier(1, &b);
                list->SetDescriptorHeaps(1, &heap);
                ff7rt::direct_light::Inputs fin = pt_in;
                fin.fit = full_fit->GetGPUVirtualAddress();
                fin.check_prev_fit = true;
                fin.test_accumulate = false;
                fin.fresh = true;
                fin.frame = 62000u + (cur * 2u + prev);
                ff7rt::direct_light::Record(list, fin);
              });
              up->Release();
              const std::vector<float> raw = gpu.ReadArray<float>(di_out, n * 4);
              uint32_t lit = 0;
              for (size_t i = 0; i < n; ++i)
                if (std::isfinite(raw[i * 4 + 3]) && raw[i * 4 + 3] > 0.0f) ++lit;
              return lit;
            };
            const uint32_t lit_1to0 = run_fit_case(0u, 1u);
            const uint32_t lit_0to1 = run_fit_case(1u, 0u);
            check(lit_1to0 == 0u, "DirectLightPT 1->0 Fit transition wrote direct light over game's lights");
            check(lit_0to1 > 0u, "DirectLightPT 0->1 Fit transition blacked out instead of unshadowed fallback");

            std::string resize_err;
            check(ff7rt::direct_light::EnsureSize(gpu.device, width + 64u, height + 64u, &resize_err),
                  "direct_light::EnsureSize failed: " + resize_err);
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              list->SetDescriptorHeaps(1, &heap);
              ff7rt::direct_light::Inputs rin = pt_in;
              rin.test_accumulate = false;
              rin.fresh = true;
              rin.frame = 62010u;
              ff7rt::direct_light::Record(list, rin);
            });
            for (int t = 0; t < 40; ++t) ff7rt::direct_light::Tick();
            full_fit->Release();
          }

          if (timing) {
            std::vector<ff7rt::lamps::Lamp> crowd;
            crowd.reserve(all_lamps.size() * 4);
            for (int copy = 0; copy < 4; ++copy)
              for (ff7rt::lamps::Lamp lp : all_lamps) {
                lp.inv_radius *= 0.5f;
                crowd.push_back(lp);
              }
            ff7rt::lamps::GridStats crowd_stats = {};
            const std::vector<uint8_t> crowd_bytes = build_ring(crowd, &crowd_stats);
            ID3D12Resource* crowd_buf = gpu.Default(crowd_bytes.data(), crowd_bytes.size());
            UINT64 freq = 0;
            gpu.queue()->GetTimestampFrequency(&freq);
            D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 4, 0};
            ID3D12QueryHeap* qh = nullptr;
            gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh));
            ID3D12Resource* qrb = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 32, D3D12_RESOURCE_FLAG_NONE);
            const auto time_pt = [&](ID3D12Resource* lbuf, uint32_t lcnt) {
              ff7rt::direct_light::Inputs tin = pt_in;
              tin.lamps = lbuf->GetGPUVirtualAddress();
              tin.lamp_count = lcnt;
              tin.test_accumulate = false;
              gpu.Run([&](ID3D12GraphicsCommandList* list) {
                list->SetDescriptorHeaps(1, &heap);
                for (uint32_t f = 0; f < 32; ++f) {
                  tin.frame = 70000u + f;
                  tin.fresh = (f == 0);
                  ff7rt::direct_light::Record(list, tin);
                }
              });
              std::vector<double> ts_ms;
              for (uint32_t r = 0; r < 16; ++r) {
                tin.frame = 70032u + r;
                tin.fresh = false;
                gpu.Run([&](ID3D12GraphicsCommandList* list) {
                  list->SetDescriptorHeaps(1, &heap);
                  list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0);
                  ff7rt::direct_light::Record(list, tin);
                  list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 1);
                  list->ResolveQueryData(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, qrb, 0);
                });
                UINT64 ts[2] = {};
                void* p = nullptr;
                qrb->Map(0, nullptr, &p);
                memcpy(ts, p, sizeof(ts));
                qrb->Unmap(0, nullptr);
                ts_ms.push_back(double(ts[1] - ts[0]) * 1000.0 / double(freq));
              }
              std::sort(ts_ms.begin(), ts_ms.end());
              return ts_ms[8];
            };
            const double pt130 = time_pt(ring_buf, static_cast<uint32_t>(all_lamps.size()));
            const double pt520 = time_pt(crowd_buf, static_cast<uint32_t>(crowd.size()));
            std::printf(
                "DirectLightPT timing (1920x1080, median of 16): %zu lamps %.3f ms; crowd %zu lamps %.3f ms "
                "(%.2fx)\n",
                all_lamps.size(), pt130, crowd.size(), pt520, pt130 > 0 ? pt520 / pt130 : 0.0);
            check(pt130 <= 1.0, "DirectLightPT timing: 132 lamps exceeds 1.0 ms");
            check(pt520 <= 1.0, "DirectLightPT timing: crowd exceeds 1.0 ms");
            qrb->Release();
            qh->Release();
            crowd_buf->Release();
          }

          fit_buf->Release();
          ff7rt::direct_light::Shutdown();
        }
      }

      // Check 4 (--timing): GPU time on 9367's 130 lamps (<= 1.0 ms) and the 520-lamp crowd (<= 1.2x).
      if (timing) {
        std::vector<ff7rt::lamps::Lamp> crowd;
        crowd.reserve(all_lamps.size() * 4);
        for (int copy = 0; copy < 4; ++copy) {
          for (ff7rt::lamps::Lamp lp : all_lamps) {
            lp.inv_radius *= 0.5f;  // twice as large
            crowd.push_back(lp);
          }
        }
        ff7rt::lamps::GridStats crowd_stats = {};
        const std::vector<uint8_t> crowd_bytes = build_ring(crowd, &crowd_stats);
        ID3D12Resource* crowd_buf = gpu.Default(crowd_bytes.data(), crowd_bytes.size());

        UINT64 freq = 0;
        gpu.queue()->GetTimestampFrequency(&freq);
        D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 8, 0};
        ID3D12QueryHeap* qh = nullptr;
        gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&qh));
        ID3D12Resource* qrb = gpu.Buffer(D3D12_HEAP_TYPE_READBACK, 64, D3D12_RESOURCE_FLAG_NONE);

        const auto time_di = [&](ID3D12Resource* lbuf, uint32_t lcnt, uint32_t dflags, double* init_ms,
                                 double* shade_ms) {
          zero_buf(di_hist, n * 16);
          uint32_t c[ff7rt::screen::kConstants];
          memcpy(c, base_c, sizeof(c));
          c[15] = lcnt;
          c[16] = dflags;
          c[17] = 8u;
          const float mc = 20.0f, rad = 16.0f;
          memcpy(c + 18, &mc, 4);
          memcpy(c + 19, &rad, 4);
          // Warmup 32 frames.
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            for (uint32_t f = 0; f < 32; ++f) {
              c[9] = 50000u + f;
              bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, lbuf, remap_buf);
              list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
              list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
              list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
              uav_barrier(list, di_res);
              list->SetPipelineState(di_shade_pso);
              list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
              uav_barrier(list, di_hist);
            }
          });
          std::vector<double> t_init, t_shade, t_tot;
          for (uint32_t r = 0; r < 16; ++r) {
            c[9] = 50032u + r;
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              bind_common(list, di_initial_pso, di_out, di_res, di_hist, fl_uav, lbuf, remap_buf);
              list->SetComputeRoot32BitConstants(7, ff7rt::screen::kConstants, c, 0);
              list->SetComputeRootConstantBufferView(8, light_cb->GetGPUVirtualAddress());
              list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0);
              list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
              uav_barrier(list, di_res);
              list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 1);
              list->SetPipelineState(di_shade_pso);
              list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
              list->EndQuery(qh, D3D12_QUERY_TYPE_TIMESTAMP, 2);
              list->ResolveQueryData(qh, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3, qrb, 0);
            });
            UINT64 ts[3] = {};
            void* p = nullptr;
            qrb->Map(0, nullptr, &p);
            memcpy(ts, p, sizeof(ts));
            qrb->Unmap(0, nullptr);
            t_init.push_back(double(ts[1] - ts[0]) * 1000.0 / double(freq));
            t_shade.push_back(double(ts[2] - ts[1]) * 1000.0 / double(freq));
            t_tot.push_back(double(ts[2] - ts[0]) * 1000.0 / double(freq));
          }
          std::sort(t_init.begin(), t_init.end());
          std::sort(t_shade.begin(), t_shade.end());
          std::sort(t_tot.begin(), t_tot.end());
          *init_ms = t_init[8];
          *shade_ms = t_shade[8];
          return t_tot[8];
        };
        const auto report_time = [&](const char* label, uint32_t t_flags) {
          double i130 = 0, s130 = 0, i520 = 0, s520 = 0;
          const double ms130 = time_di(ring_buf, static_cast<uint32_t>(all_lamps.size()), t_flags, &i130, &s130);
          const double ms520 = time_di(crowd_buf, static_cast<uint32_t>(crowd.size()), t_flags, &i520, &s520);
          std::printf(
              "ReSTIR DI timing [%s] (1920x1080, median of 16): %zu lamps %.3f ms (init %.3f + shade %.3f); "
              "crowd %zu lamps (most live %u) %.3f ms (init %.3f + shade %.3f, %.2fx)\n",
              label, all_lamps.size(), ms130, i130, s130, crowd.size(), crowd_stats.most_own, ms520, i520, s520,
              ms130 > 0 ? ms520 / ms130 : 0.0);
          return std::pair<double, double>{ms130, ms520};
        };
        if (di_sweep) {
          report_time("A: RIS 8", 0u);
          report_time("B: temporal", 1u);
          report_time("C1: +1 spatial", 1u | (1u << 8));
          report_time("C2: +2 spatial", 1u | (2u << 8));
        } else {
          const auto [ms130, ms520] = report_time("B: temporal", 1u);
          check(ms130 <= 1.0, "ReSTIR DI timing: 132 lamps exceeds 1.0 ms");
          check(ms520 <= 1.0, "ReSTIR DI timing: crowd exceeds 1.0 ms");
        }
        qrb->Release();
        qh->Release();
        crowd_buf->Release();
      }

      zero_uav_src->Release();
      di_hist->Release();
      di_res->Release();
      di_out->Release();
      fl_uav->Release();
      all_cbs_buf->Release();
      remap_buf->Release();
      ring_buf->Release();
    }

    for (ID3D12Resource* r : inputs)
      if (r != nullptr) r->Release();
    for (UINT slot = kDirectSlot; slot < kTable; ++slot) put(slot, nullptr, DXGI_FORMAT_R8G8B8A8_UNORM);
  }

  light_cb->Release();
  hits->Release();
  di_shade_pso->Release();
  di_initial_pso->Release();
  srgb_pso->Release();
  direct_pso->Release();
  heap->Release();
  root->Release();
  gbuffer_a->Release();
  gbuffer_b->Release();
  manager.Shutdown();
  const UINT64 errors = gpu.DebugErrors();
  std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
              gbv ? " (GPU-based validation on)" : "", check.wrong == 0 && errors == 0 ? "PASS" : "FAIL");
  return check.wrong == 0 && errors == 0 ? 0 : 1;
}
