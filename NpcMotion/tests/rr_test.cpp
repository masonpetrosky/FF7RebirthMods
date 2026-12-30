// Offline check of Ray Reconstruction's path (src/ray_reconstruction.cpp) on this PC, before it runs in the game.
// - A D3D12 device on the high-performance adapter with the debug layer: validation messages are printed, and an
//   error fails the test.
// - NGX initialised the way the game initialises it (NVIDIA's static library). First with only the game's DLSS folder
//   on its search path, as Unreal's DLSS plugin passes it: reports whether Ray Reconstruction is found that way. Then
//   with the game's Streamline folder too, which holds the game's nvngx_dlssd.dll, for the rest of the test.
// - The game's super resolution feature created with the game's flags in one parameter block, which then carries each
//   frame's inputs as the game's does: colour and output R11G11B10_FLOAT, motion vectors R16G16_FLOAT, depth
//   R32G8X24_TYPELESS (the game's formats), 1920x1080 -> 3840x2160, and a G-buffer of known values: a dielectric
//   left half, a tilted metal right half, unlit rows at the top.
// - Frames 1-4 show one guide each over the output (the development view); the output is read back and compared with
//   the guides computed here from the same quantised G-buffer (in frame 1 the add-on hears of the G-buffer's transition
//   only after the evaluation, as in the game's recording order). A frame without a base pass must fall back to the
//   game's call. Then frames of
//   plain Ray Reconstruction must give finite output close to the flat input colour.
// usage: rr_test.exe <the game's Win64 folder> <scratch folder for NGX's logs>
// SPDX-License-Identifier: MIT

#include <nvsdk_ngx_defs_dlssd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/adapter.hpp"
#include "common/gpu_markers.hpp"
#include "ray_reconstruction.hpp"
#include "rr_harness.hpp"

using namespace rrtest;

namespace {

constexpr UINT kUnlitRows = 64;
constexpr float kProjection[2] = {1.0f, 1.7778f};  // ViewToClip[0][0], [1][1]
int g_failures = 0;
std::vector<std::string> g_rr_lines;  // the add-on's log lines, for the checks on what it says

void OnRrLogKept(int level, const char* text) {
  g_rr_lines.push_back(text);
  OnRrLog(level, text);
}

// The process's use of the adapter's own memory (MB).
double VideoMemoryMb(ID3D12Device* device) {
  const ComPtr<IDXGIAdapter3> adapter = ff7r::AdapterOf(device);
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  if (adapter == nullptr || FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return -1;
  return double(info.CurrentUsage) / (1024.0 * 1024.0);
}

void Check(bool ok, const std::string& what) {
  printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++g_failures;
}

uint32_t Pack11_11_10Half() {
  return (14u << 6) | ((14u << 6) << 11) | ((14u << 5) << 22);
}  // 0.5, 0.5, 0.5

float SrgbToLinear(float c) {
  return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
float LinearToSrgb(float c) {
  return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}
uint32_t Byte(float v) {
  return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
}
uint32_t Ten(float v) {
  return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 1023.0f));
}

// The test G-buffer: unlit rows at the top, a dielectric left half facing the camera, a tilted metal right half.
struct Material {
  bool lit;
  float normal[3];
  uint32_t specular2;  // GBufferA's 2-bit alpha
  float metallic, roughness, base[3];
};
Material MaterialAt(UINT x, UINT y) {
  if (y < kUnlitRows) return {false, {0, 0, 1}, 0, 0, 0, {0, 0, 0}};
  if (x < kW / 2) return {true, {0.0f, 0.0f, -1.0f}, 1, 0.0f, 0.5f, {0.5f, 0.25f, 0.125f}};
  return {true, {0.3f, 0.0f, -0.9539f}, 0, 1.0f, 0.2f, {0.9f, 0.6f, 0.3f}};
}
uint32_t GBufferA(const Material& m) {
  return Ten(m.normal[0] * 0.5f + 0.5f) | Ten(m.normal[1] * 0.5f + 0.5f) << 10 | Ten(m.normal[2] * 0.5f + 0.5f) << 20 |
         m.specular2 << 30;
}
uint32_t GBufferB(const Material& m) {  // B8G8R8A8_UNORM: memory B, G, R, A = roughness, -, metallic, shading model
  return Byte(m.roughness) | 0u << 8 | Byte(m.metallic) << 16 | (m.lit ? 1u : 0u) << 24;
}
uint32_t GBufferC(const Material& m) {  // B8G8R8A8_UNORM_SRGB
  return Byte(LinearToSrgb(m.base[2])) | Byte(LinearToSrgb(m.base[1])) << 8 | Byte(LinearToSrgb(m.base[0])) << 16 |
         255u << 24;
}

// rr_guides.hlsl's EnvBRDFApprox2, in C++ (HLSL's float2x2(a, b, c, d) has rows (a, b) and (c, d); mul(M, v) = M v).
void EnvBRDFApprox2(const float f0[3], float alpha, float NoV, float out[3]) {
  NoV = std::fabs(NoV);
  const float X[4] = {1.0f, NoV, NoV * NoV, NoV * NoV * NoV};
  const float Y[4] = {1.0f, alpha, alpha * alpha, alpha * alpha * alpha};
  const float m1[2] = {0.99044f * X[0] + -1.28514f * X[1], 1.29678f * X[0] + -0.755907f * X[1]};
  const float m2[3] = {1.0f * X[0] + 2.92338f * X[1] + 59.4188f * X[3],
                       20.3225f * X[0] + -27.0302f * X[1] + 222.592f * X[3],
                       121.563f * X[0] + 626.13f * X[1] + 316.627f * X[3]};
  const float m3[2] = {0.0365463f * X[0] + 3.32707f * X[1], 9.0632f * X[0] + -9.04756f * X[1]};
  const float m4[3] = {1.0f * X[0] + 3.59685f * X[2] + -1.36772f * X[3],
                       9.04401f * X[0] + -16.3174f * X[2] + 9.22949f * X[3],
                       5.56589f * X[0] + 19.7886f * X[2] + -20.2123f * X[3]};
  float bias = (m1[0] * Y[0] + m1[1] * Y[1]) / (m2[0] * Y[0] + m2[1] * Y[1] + m2[2] * Y[3]);
  const float scale = (m3[0] * Y[0] + m3[1] * Y[1]) / (m4[0] * Y[0] + m4[1] * Y[1] + m4[2] * Y[3]);
  bias *= std::clamp(f0[1] * 50.0f, 0.0f, 1.0f);
  for (int i = 0; i < 3; ++i) out[i] = f0[i] * std::max(0.0f, scale) + std::max(0.0f, bias);
}

// What a guide view shows at render pixel (x, y), from the quantised G-buffer (as the shader decodes it).
void Expected(int guide, UINT x, UINT y, float out[3]) {
  const Material m = MaterialAt(x, y);
  if (!m.lit) {
    const float unlit[5][3] = {{0, 0, 0}, {0.5f, 0.5f, 0.5f}, {0, 0, 0}, {0.5f, 0.5f, 0.5f}, {0, 0, 0}};
    for (int i = 0; i < 3; ++i) out[i] = unlit[guide][i];
    return;
  }
  const uint32_t a = GBufferA(m), b = GBufferB(m), c = GBufferC(m);
  float n[3] = {float(a & 1023) / 1023.0f * 2 - 1, float((a >> 10) & 1023) / 1023.0f * 2 - 1,
                float((a >> 20) & 1023) / 1023.0f * 2 - 1};
  const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
  for (float& v : n) v /= len;
  const float s = float(a >> 30) / 3.0f;
  const float metallic = float((b >> 16) & 255) / 255.0f, roughness = float(b & 255) / 255.0f;
  const float base[3] = {SrgbToLinear(float((c >> 16) & 255) / 255.0f), SrgbToLinear(float((c >> 8) & 255) / 255.0f),
                         SrgbToLinear(float(c & 255) / 255.0f)};
  const float dielectric = std::clamp(s < 2.0f / 3.0f ? s * 0.06f : s * 0.36f - 0.20f, 0.0f, 0.16f);
  float f0[3];
  for (int i = 0; i < 3; ++i) f0[i] = dielectric + metallic * (base[i] - dielectric);
  const float ndc[2] = {(x + 0.5f) / kW * 2 - 1, 1 - (y + 0.5f) / kH * 2};
  float ray[3] = {ndc[0] / kProjection[0], ndc[1] / kProjection[1], 1.0f};
  const float rl = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1] + 1.0f);
  for (float& v : ray) v /= rl;
  const float NoV = -(n[0] * ray[0] + n[1] * ray[1] + n[2] * ray[2]);  // the identity world-to-view of this test
  switch (guide) {
    case 1:
      for (int i = 0; i < 3; ++i) out[i] = base[i] * (1 - metallic);
      break;
    case 2:
      EnvBRDFApprox2(f0, roughness * roughness, NoV, out);
      break;
    case 3:
      for (int i = 0; i < 3; ++i) out[i] = n[i] * 0.5f + 0.5f;
      break;
    default:
      for (int i = 0; i < 3; ++i) out[i] = roughness;
  }
}

// Submit the first list last. No amount of later work can authorize reuse of its slot.
bool DelayedCompletion(Gpu& g) {
  using namespace ff7r::gpu;
  Markers markers;
  ComPtr<ID3D12CommandAllocator> held;
  ComPtr<ID3D12GraphicsCommandList> first;
  if (FAILED(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&held))) ||
      FAILED(g.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, held.Get(), nullptr, IID_PPV_ARGS(&first))))
    return false;
  {
    MarkRecording record;
    if (!record.Begin(markers, first.Get())) return false;
  }
  if (FAILED(first->Close())) return false;
  for (uint32_t i = 1; i < Completion::kSlots; ++i) {
    MarkRecording record;
    if (!record.Begin(markers, g.list.Get())) return false;
  }
  g.Submit();
  markers.Poll();
  if (markers.progress.completed || markers.progress.Full()) return false;
  for (uint32_t i = 1; i < Completion::kSlots; ++i)
    if (markers.words[i] != i + 1) return false;
  // Keep the oldest list unsubmitted for several laps of the remaining slots.
  for (unsigned lap = 0; lap < 4; ++lap) {
    for (uint32_t i = 1; i < Completion::kSlots; ++i) {
      MarkRecording record;
      if (!record.Begin(markers, g.list.Get()) || (record.stamp.Value - 1) % Completion::kSlots != i) return false;
    }
    if (!markers.progress.Full()) return false;
    g.Submit();
    markers.Poll();
    if (markers.progress.Retired(1, 1) || !markers.progress.Retired(2, markers.progress.issued)) return false;
  }
  const auto last = markers.progress.issued;
  ID3D12CommandList* lists[] = {first.Get()};
  g.queue->ExecuteCommandLists(1, lists);
  g.Submit();
  markers.Poll();
  if (markers.progress.completed != last) return false;
  {
    MarkRecording wrapped;
    if (!wrapped.Begin(markers, g.list.Get())) return false;
  }
  markers.Poll();
  if (markers.progress.completed != last) return false;
  g.Submit();
  markers.Poll();
  return markers.progress.completed == last + 1 && !g.errors;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 3) {
    printf("usage: rr_test.exe <the game's Win64 folder> <scratch folder>\n");
    return 2;
  }
  const GameFolders folders(argv[1]);
  const fs::path scratch = argv[2];
  fs::create_directories(scratch);
  Check(fs::exists(folders.dlss / "nvngx_dlss.dll"), "the game's DLSS folder has nvngx_dlss.dll");
  Check(fs::exists(folders.streamline / "nvngx_dlssd.dll"), "the game's Streamline folder has nvngx_dlssd.dll");

  Gpu g;
  if (!g.Create()) {
    printf("no D3D12 device\n");
    return 2;
  }

  Check(DelayedCompletion(g), "out-of-order GPU completion and descriptor slot reuse");
  // NGX as the game initialises it.
  NVSDK_NGX_Result result = InitNgx(g, folders, 1, scratch);
  if (NVSDK_NGX_SUCCEED(result)) {
    printf("Ray Reconstruction with only the game's DLSS folder on NGX's search path: %s\n",
           RrAvailable() ? "AVAILABLE" : "not available (the game would need nvngx_dlssd.dll there)");
    NVSDK_NGX_D3D12_Shutdown1(g.device.Get());
  }
  // --dlss-folder-only: the rest with only the game's DLSS folder too, as the game's own NGX has it, so Ray
  // Reconstruction comes from wherever NGX finds it then (NGX's log names the DLL and the preset it picks).
  const bool dlss_folder_only = argc > 3 && std::wstring(argv[3]) == L"--dlss-folder-only";
  result = InitNgx(g, folders, dlss_folder_only ? 1 : 2, scratch);
  Check(NVSDK_NGX_SUCCEED(result), dlss_folder_only ? "NGX initialised with only the game's DLSS folder"
                                                    : "NGX initialised with the game's DLSS and Streamline folders");
  Check(RrAvailable(), "Ray Reconstruction available");
  if (g_failures != 0) return 1;

  // The game's DLSS inputs.
  ComPtr<ID3D12Resource> color = Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R11G11B10_FLOAT, D3D12_RESOURCE_FLAG_NONE,
                                         D3D12_RESOURCE_STATE_COPY_DEST, L"test colour");
  ComPtr<ID3D12Resource> output =
      Texture(g.device.Get(), kOutW, kOutH, DXGI_FORMAT_R11G11B10_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"test output");
  ComPtr<ID3D12Resource> motion = Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE,
                                          kRead, L"test motion vectors");  // committed memory starts zeroed
  D3D12_CLEAR_VALUE clear = {};
  clear.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  clear.DepthStencil = {0.5f, 0};
  ComPtr<ID3D12Resource> depth =
      Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
              D3D12_RESOURCE_STATE_DEPTH_WRITE, L"test depth", &clear);
  ComPtr<ID3D12DescriptorHeap> dsv_heap;
  const D3D12_DESCRIPTOR_HEAP_DESC dhd = {D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1};
  g.device->CreateDescriptorHeap(&dhd, IID_PPV_ARGS(&dsv_heap));
  D3D12_DEPTH_STENCIL_VIEW_DESC dsv = {};
  dsv.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
  g.device->CreateDepthStencilView(depth.Get(), &dsv, dsv_heap->GetCPUDescriptorHandleForHeapStart());
  g.list->ClearDepthStencilView(dsv_heap->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, 0.5f, 0, 0,
                                nullptr);
  Transition(g.list.Get(), depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kRead);
  g.Submit();
  Upload(g, color.Get(), std::vector<uint32_t>(size_t(kW) * kH, Pack11_11_10Half()), kRead);

  // The G-buffer, left as render targets like after the base pass.
  const DXGI_FORMAT* const formats = kGBufferFormats;
  ComPtr<ID3D12Resource> gbuffer[3];
  std::vector<uint32_t> texels[3];
  for (auto& t : texels) t.resize(size_t(kW) * kH);
  for (UINT y = 0; y < kH; ++y)
    for (UINT x = 0; x < kW; ++x) {
      const Material m = MaterialAt(x, y);
      texels[0][size_t(y) * kW + x] = GBufferA(m);
      texels[1][size_t(y) * kW + x] = GBufferB(m);
      texels[2][size_t(y) * kW + x] = GBufferC(m);
    }
  static const wchar_t* const kNames[3] = {L"test GBufferA", L"test GBufferB", L"test GBufferC"};
  for (int i = 0; i < 3; ++i) {
    gbuffer[i] = Texture(g.device.Get(), kW, kH, formats[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                         D3D12_RESOURCE_STATE_COPY_DEST, kNames[i]);
    Upload(g, gbuffer[i].Get(), texels[i], D3D12_RESOURCE_STATE_RENDER_TARGET);
  }

  // The game's super resolution feature, in the parameter block that then carries every evaluation's inputs.
  NVSDK_NGX_Handle* super_resolution = nullptr;
  NVSDK_NGX_Parameter* const params = GameFeature(g, &super_resolution);
  Check(params != nullptr, "the game's super resolution feature created");
  if (params == nullptr) return 1;
  npcmotion::rr::OnGameCreate();
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Color, color.Get());
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Output, output.Get());
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Depth, depth.Get());
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_MotionVectors, motion.Get());

  npcmotion::rr::Matrices matrices = {};
  for (int i = 0; i < 4; ++i) matrices.world_to_view[i * 5] = 1.0f;
  matrices.world_to_view[12] = -1238.2f;  // representative WorldToView camera translation (cm)
  matrices.world_to_view[13] = -463.0f;
  matrices.world_to_view[14] = 2259.6f;
  matrices.view_to_clip[0] = kProjection[0];
  matrices.view_to_clip[5] = kProjection[1];
  matrices.view_to_clip[11] = 1.0f;   // reverse-Z perspective, row vectors
  matrices.view_to_clip[14] = 10.0f;  // the near plane
  npcmotion::rr::SetLogger(OnRrLogKept);
  // --preset D|E|F requests that model. Auto asks for F, subject to the loaded library guard.
  for (int i = 3; i + 1 < argc; ++i)
    if (std::wstring(argv[i]) == L"--preset") {
      const wchar_t letter = argv[i + 1][0];
      npcmotion::rr::SetPreset(letter == L'D' ? 4u : letter == L'E' ? 5u : letter == L'F' ? 6u : 0u);
    }
  npcmotion::rr::SetWanted(true);

  // One frame as the game has it: the base pass's binding, the G-buffer's transition to shader resources (on the GPU
  // before DLSS), the jitter, the evaluation the DLSS hook hands over. With `late_event`, the add-on hears of that
  // transition only after the evaluation, as the game's recording order sometimes has it.
  bool readable = false;   // the G-buffer's state: shader resource or render target
  float jitter = 1.0f;     // the jitter's scale (0: none, for an input pattern fixed to the render's pixels)
  bool camera_now = true;  // the matrices read this frame (false: an earlier frame's, as in the game's black frames)
  enum class Finish { Submit, Discard, KeepOpen };
  auto frame = [&](int n, bool base_pass, bool late_event, int guide, Finish finish = Finish::Submit) {
    if (base_pass) {
      if (readable)
        for (auto& r : gbuffer) Transition(g.list.Get(), r.Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
      npcmotion::rr::OnGBuffer(gbuffer[0].Get(), gbuffer[1].Get(), gbuffer[2].Get(), formats[0], formats[1],
                               formats[2]);
      for (auto& r : gbuffer) {
        Transition(g.list.Get(), r.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
        if (!late_event) npcmotion::rr::OnBarrier(r.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
      }
      readable = true;
    }
    NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Jitter_Offset_X, jitter * 0.25f * float((n % 4) - 1.5f));
    NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Jitter_Offset_Y, jitter * 0.2f * float((n % 5) - 2));
    npcmotion::rr::SetGuideView(guide);
    const bool ran = npcmotion::rr::Evaluate(g.list.Get(), params, 1.0f, &matrices, camera_now, 14.25f);
    if (base_pass && late_event)
      for (auto& r : gbuffer) npcmotion::rr::OnBarrier(r.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
    if (finish == Finish::Discard) {
      // The list starts and ends with readable G-buffers. Discard it without
      // ever submitting its marker. Previous submitted work is already idle.
      if (FAILED(g.list->Close()) || FAILED(g.allocator->Reset()) ||
          FAILED(g.list->Reset(g.allocator.Get(), nullptr))) {
        throw std::runtime_error("could not discard RR recording");
      }
    } else if (finish == Finish::Submit) {
      g.Submit();
    }
    return ran;
  };

  static const char* const kGuides[5] = {"", "diffuse albedo", "specular albedo", "normals", "roughness"};
  const UINT probes[3][2] = {{200, 500}, {1500, 500}, {200, 20}};  // dielectric, metal, unlit (render pixels)
  static const char* const kProbeNames[3] = {"dielectric", "metal", "unlit"};
  for (int guide = 1; guide <= 4; ++guide) {
    const bool ran = frame(guide, true, guide == 1, guide);
    Check(ran, std::string("frame ") + std::to_string(guide) + ": Ray Reconstruction ran (" + kGuides[guide] +
                   " shown" + (guide == 1 ? ", the G-buffer's barrier event after the evaluation)" : ")"));
    const std::vector<uint32_t> out = ReadBack(g, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    for (int p = 0; p < 3; ++p) {
      float got[3], want[3];
      Unpack11_11_10(out[size_t(2 * probes[p][1] + 1) * kOutW + 2 * probes[p][0] + 1], got);
      Expected(guide, probes[p][0], probes[p][1], want);
      bool match = true;
      for (int i = 0; i < 3; ++i) match = match && std::fabs(got[i] - want[i]) <= 0.01f + 0.04f * std::fabs(want[i]);
      char line[200];
      snprintf(line, sizeof(line), "  %s %s: got (%.4f, %.4f, %.4f), expected (%.4f, %.4f, %.4f)", kGuides[guide],
               kProbeNames[p], got[0], got[1], got[2], want[0], want[1], want[2]);
      Check(match, line);
    }
  }
  Check(!frame(5, false, false, 0), "a frame without a base pass is left to the game's call");
  for (int n = 6; n <= 12; ++n) frame(n, true, false, 0);
  const std::vector<uint32_t> out = ReadBack(g, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  double sum = 0, lo = 1e9, hi = -1e9;
  size_t bad = 0;
  for (size_t i = 0; i < out.size(); i += 97) {
    float c[3];
    Unpack11_11_10(out[i], c);
    for (float v : c) {
      if (!std::isfinite(v)) ++bad;
      sum += v;
      lo = std::min(lo, double(v));
      hi = std::max(hi, double(v));
    }
  }
  const double mean = sum / (3.0 * double((out.size() + 96) / 97));
  char line[160];
  snprintf(line, sizeof(line),
           "plain Ray Reconstruction of a flat 0.5 input: mean %.4f, min %.4f, max %.4f, %zu not finite", mean, lo, hi,
           bad);
  Check(bad == 0 && mean > 0.4 && mean < 0.6 && lo > 0.2 && hi < 0.9, line);

  // The world's history kept through a camera cut (RayReconstructionKeepView; RayTracing/docs/plan.md, "The
  // world's light kept through the menu"): view A's input a fine checkerboard of light (cells of 2 x 2 pixels, 0.4 and
  // 0.6) under noise stronger than it (each pixel's grey random a frame, +-50%; no jitter, as the pattern is fixed to
  // the render's pixels): one frame cannot tell the pattern from the noise, a history of frames can. 40 frames of A, a
  // cut (two frames of the game's reset) to view B 5 m away with a darker plain input for 20 frames, a cut back to A.
  // The first frame after the run: the view kept, its history resumes (A's level, its pattern as resolved as before the
  // cut); with RayReconstructionKeepView=0 the history starts at the run (the same level, the pattern as two frames
  // resolve it), and so it does on a card with no room for the second feature, which is then not made.
  {
    std::vector<uint32_t> noisy(size_t(kW) * kH);
    uint32_t seed = 12345;
    const auto random = [&]() {
      seed = seed * 1664525u + 1013904223u;
      return float(seed >> 8) / 16777216.0f;
    };
    const auto cell = [](UINT x, UINT y) { return ((x >> 1) + (y >> 1)) & 1; };  // render pixels
    const auto input = [&](float mean, bool pattern) {  // grey, uniform in its value (1 +- 0.5)
      for (UINT y = 0; y < kH; ++y)
        for (UINT x = 0; x < kW; ++x) {
          const float base = pattern ? mean * (cell(x, y) != 0 ? 1.2f : 0.8f) : mean;
          const float v = base * (1.0f + (random() - 0.5f));
          const float rgb[3] = {v, v, v};
          noisy[size_t(y) * kW + x] = Pack11_11_10(rgb);
        }
      Upload(g, color.Get(), noisy.data(), 4, kRead, kRead);
    };
    // Over the dielectric half (output pixels at the middle of each cell, 2 x 2 of its 4 x 4): the output's mean, and
    // the pattern resolved: the bright cells' mean less the dark ones', over the mean (0.4 the pattern itself).
    struct Measure {
      double mean = 0, pattern = 0;
    };
    const auto measure = [&]() {
      const std::vector<uint32_t> o = ReadBack(g, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      double sum[2] = {0, 0};
      size_t count[2] = {0, 0};
      for (UINT y = 2 * kUnlitRows + 64; y < kOutH - 64; ++y)
        for (UINT x = 64; x < kOutW / 2 - 64; ++x) {
          if ((x & 3) == 0 || (x & 3) == 3 || (y & 3) == 0 || (y & 3) == 3) continue;
          float c[3];
          Unpack11_11_10(o[size_t(y) * kOutW + x], c);
          const int k = cell(x / 2, y / 2);
          sum[k] += c[0];
          ++count[k];
        }
      Measure m;
      const double dark = sum[0] / double(count[0]), bright = sum[1] / double(count[1]);
      m.mean = (dark + bright) / 2;
      m.pattern = (bright - dark) / m.mean;
      return m;
    };
    npcmotion::rr::Matrices view_a = matrices;
    view_a.world_time = 10;  // the world's clock, which stands in the menu
    npcmotion::rr::Matrices view_b = view_a;
    view_b.world_to_view[12] += 500.0f;
    int n = 100;
    jitter = 0;
    const double before_mb = VideoMemoryMb(g.device.Get());  // one feature
    double after_mb = -1;
    const auto run = [&](bool keep, Measure* before, Measure* after, Measure* again) {
      npcmotion::rr::SetKeepView(keep);
      const auto step = [&](const npcmotion::rr::Matrices& v, float level, bool pattern, bool reset) {
        matrices = v;
        input(level, pattern);
        NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, reset ? 1 : 0);
        frame(n++, true, false, 0);
      };
      // Each cut's first frame with the camera before it, as the game's (session 97: 29 m from the world's at the
      // pause menu's close, the menu's stage); after the close's run, 4 black frames with that camera still, not read
      // that frame (session 98: no character drawn), then the world's.
      const auto menu = [&]() {
        for (int i = 0; i < 20; ++i) step(i == 0 ? view_a : view_b, 0.2f, false, i < 2);
        if (keep && after_mb < 0) after_mb = VideoMemoryMb(g.device.Get());
        step(view_b, 0.0f, false, true);
        step(view_b, 0.0f, false, true);
        camera_now = false;
        for (int i = 0; i < 4; ++i) step(view_b, 0.0f, false, false);
        camera_now = true;
        step(view_a, 0.5f, true, false);
      };
      for (int i = 0; i < 40; ++i) step(view_a, 0.5f, true, i == 0);
      *before = measure();
      menu();
      *after = measure();
      for (int i = 0; i < 10; ++i) step(view_a, 0.5f, true, false);
      if (again != nullptr) {
        menu();  // a second menu: the world's history kept again
        *again = measure();
      }
    };
    Measure kept_before, kept, kept_again, reset_before, reset, talk, load;
    Measure one_before, one;
    const size_t lines_one = g_rr_lines.size();
    npcmotion::rr::SetCardMemory(8188);
    run(true, &one_before, &one, nullptr);
    const double one_mb = after_mb;
    after_mb = -1;
    npcmotion::rr::SetCardMemory(16000);
    const size_t lines_before = g_rr_lines.size();
    int told = 0;
    for (size_t i = lines_one; i < lines_before; ++i)
      told += g_rr_lines[i].find("no second feature") != std::string::npos ? 1 : 0;
    run(true, &kept_before, &kept, &kept_again);
    {
      // A conversation: another speaker's camera while the world's clock runs, then back to the very same camera. And
      // a load: 100 frames without a character, so no camera is read and the last one stays. Neither resumes.
      const auto step = [&](const npcmotion::rr::Matrices& v, float level, bool pattern, bool reset) {
        matrices = v;
        input(level, pattern);
        NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, reset ? 1 : 0);
        frame(n++, true, false, 0);
      };
      for (int i = 0; i < 40; ++i) step(view_a, 0.5f, true, false);
      auto other = view_b, later = view_a;
      other.world_time = 12;
      later.world_time = 13;
      for (int i = 0; i < 20; ++i) step(i == 0 ? view_a : other, 0.2f, false, i < 2);
      for (int i = 0; i < 2; ++i) step(other, 0.0f, false, true);
      step(later, 0.5f, true, false);
      talk = measure();
      for (int i = 0; i < 40; ++i) step(later, 0.5f, true, false);
      camera_now = false;
      for (int i = 0; i < 4; ++i) step(later, 0.0f, false, i < 2);
      for (int i = 0; i < 2; ++i) step(later, 0.0f, false, true);  // the load's own cut
      for (int i = 0; i < 100; ++i) step(later, 0.0f, false, false);
      step(later, 0.5f, true, false);
      load = measure();
      camera_now = true;
    }
    bool second = false;
    int resumed = 0, in_place = 0;
    for (size_t i = lines_before; i < g_rr_lines.size(); ++i) {
      second = second || g_rr_lines[i].find("a second feature") != std::string::npos;
      resumed += g_rr_lines[i].find("its history of") != std::string::npos ? 1 : 0;
      in_place += g_rr_lines[i].find("the cut is to the same view") != std::string::npos ? 1 : 0;
    }
    run(false, &reset_before, &reset, nullptr);
    npcmotion::rr::SetKeepView(true);
    NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, 0);
    jitter = 1.0f;
    char said[400];
    snprintf(said, sizeof(said),
             "a cut to another view and back (each cut's first frame with the camera before it), the pattern resolved "
             "(0.4 in the input) after 40 frames %.3f; the first frame after the cut back, the view kept: %.3f, its "
             "mean %.4f; after a second such menu %.3f, its mean %.4f; started anew (RayReconstructionKeepView=0; %.3f "
             "before the cut): %.3f, its mean %.4f",
             kept_before.pattern, kept.pattern, kept.mean, kept_again.pattern, kept_again.mean, reset_before.pattern,
             reset.pattern, reset.mean);
    Check(std::fabs(kept.mean - 0.5) <= 0.05 && std::fabs(kept_again.mean - 0.5) <= 0.05 &&
              std::fabs(reset.mean - 0.5) <= 0.05 && kept.pattern >= 0.9 * kept_before.pattern &&
              kept_again.pattern >= 0.9 * kept_before.pattern && reset.pattern <= 0.7 * reset_before.pattern,
          said);
    char single[320];
    snprintf(
        single, sizeof(single),
        "on a card of 8 GB one feature alone (told %d time, %.0f MB more in use): the pattern before the cut %.3f, "
        "in the first frame back %.3f, its mean %.4f",
        told, one_mb - before_mb, one_before.pattern, one.pattern, one.mean);
    Check(told == 1 && one_mb - before_mb < 20 && std::fabs(one.mean - 0.5) <= 0.05 &&
              one.pattern <= 0.7 * one_before.pattern,
          single);
    Check(ff7r::CardMemoryMb(ff7r::AdapterOf(g.device.Get()).Get()) >= 4000, "the card's memory as DXGI says it");
    char anew[240];
    snprintf(anew, sizeof(anew),
             "a history does not come back to a world that moved on: the first frame back with the camera of a "
             "conversation 3 s before %.3f, after a load without a camera %.3f",
             talk.pattern, load.pattern);
    Check(talk.pattern <= 0.7 * reset_before.pattern && load.pattern <= 0.7 * reset_before.pattern, anew);
    Check(second && resumed == 2 && in_place == 1, std::string("the add-on said so: a second feature made ") +
                                                       (second ? "yes" : "NO") + ", the kept history resumed " +
                                                       std::to_string(resumed) +
                                                       " times (2 menus), a reset with the camera "
                                                       "unmoved (the run's first frame) started anew " +
                                                       std::to_string(in_place) + " times (1)");
    printf("  the second feature's video memory: %.0f MB (the process's use %.0f MB with one, %.0f MB with both)\n",
           after_mb - before_mb, before_mb, after_mb);
  }
  // The game's other render sizes (docs/recon.md, "Dynamic resolution limits"): 2259x1271 frames at 58% where the game
  // made its super resolution for 2227x1253, 3840x2160 ones at 100% where it made it for 2560x1440, in textures of the
  // output's size. Four plain fields that meet in the middle of the frame, black around it: a feature that took
  // another part of the textures than the frame would put the meeting elsewhere, or show the black at the far edges.
  {
    ComPtr<ID3D12Resource> big[7];
    static const wchar_t* const kBig[7] = {L"large GBufferA", L"large GBufferB", L"large GBufferC",
                                           L"large colour",   L"large depth",    L"large motion vectors",
                                           L"large output"};
    const Material m = MaterialAt(200, 500);  // the dielectric
    const uint32_t texel[3] = {GBufferA(m), GBufferB(m), GBufferC(m)};
    std::vector<uint32_t> texels_big(size_t(kOutW) * kOutH);
    for (int i = 0; i < 3; ++i) {
      big[i] = Texture(g.device.Get(), kOutW, kOutH, formats[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_COPY_DEST, kBig[i]);
      std::fill(texels_big.begin(), texels_big.end(), texel[i]);
      Upload(g, big[i].Get(), texels_big, D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    big[3] =
        Texture(g.device.Get(), kOutW, kOutH, DXGI_FORMAT_R11G11B10_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead, kBig[3]);
    big[4] = Texture(g.device.Get(), kOutW, kOutH, DXGI_FORMAT_R32G8X24_TYPELESS,
                     D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, kBig[4], &clear);
    g.device->CreateDepthStencilView(big[4].Get(), &dsv, dsv_heap->GetCPUDescriptorHandleForHeapStart());
    g.list->ClearDepthStencilView(dsv_heap->GetCPUDescriptorHandleForHeapStart(), D3D12_CLEAR_FLAG_DEPTH, 0.5f, 0, 0,
                                  nullptr);
    Transition(g.list.Get(), big[4].Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, kRead);
    big[5] = Texture(g.device.Get(), kOutW, kOutH, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead, kBig[5]);
    big[6] = Texture(g.device.Get(), kOutW, kOutH, DXGI_FORMAT_R11G11B10_FLOAT,
                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kBig[6]);
    g.Submit();
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Color, big[3].Get());
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Output, big[6].Get());
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Depth, big[4].Get());
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_MotionVectors, big[5].Get());
    constexpr float kFields[2][2] = {{0.2f, 0.6f}, {0.8f, 0.4f}};
    // The game's evaluation for frames of this size, the feature made for `made_w` x `made_h` in `mode`.
    const auto size = [&](UINT made_w, UINT made_h, int mode, UINT w, UINT h) {
      NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_Width, made_w);
      NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_Height, made_h);
      NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_PerfQualityValue, mode);
      NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, w);
      NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, h);
      NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_MV_Scale_X, float(w));
      NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_MV_Scale_Y, float(h));
    };
    const auto picture = [&](UINT w, UINT h) {
      for (UINT y = 0; y < kOutH; ++y)
        for (UINT x = 0; x < kOutW; ++x) {
          const float v = x < w && y < h ? kFields[y * 2 >= h ? 1 : 0][x * 2 >= w ? 1 : 0] : 0.0f;
          const float rgb[3] = {v, v, v};
          texels_big[size_t(y) * kOutW + x] = Pack11_11_10(rgb);
        }
      Upload(g, big[3].Get(), texels_big.data(), 4, kRead, kRead);
    };
    int n = 0;
    bool bound = false;
    const auto step = [&]() {
      for (int i = 0; i < 3; ++i)
        if (bound) Transition(g.list.Get(), big[i].Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
      npcmotion::rr::OnGBuffer(big[0].Get(), big[1].Get(), big[2].Get(), formats[0], formats[1], formats[2]);
      for (int i = 0; i < 3; ++i) {
        Transition(g.list.Get(), big[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
        npcmotion::rr::OnBarrier(big[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
      }
      bound = true;
      NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Jitter_Offset_X, 0.25f * (float(n % 4) - 1.5f));
      NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Jitter_Offset_Y, 0.2f * float(n % 5 - 2));
      ++n;
      const bool ran = npcmotion::rr::Evaluate(g.list.Get(), params, 1.0f, &matrices, true, 14.25f);
      g.Submit();
      return ran;
    };
    const auto made = [&](size_t from) {
      int features = 0;
      for (size_t i = from; i < g_rr_lines.size(); ++i)
        features += g_rr_lines[i].find("feature for ") != std::string::npos ? 1 : 0;
      return features;
    };
    struct Case {
      const char* name;
      UINT made_w, made_h;
      int mode;
      UINT w, h;
      const char* asked;
    };
    const Case cases[] = {{"58%", 2227, 1253, NVSDK_NGX_PerfQuality_Value_Balanced, 2259, 1271,
                           "feature for 2259x1271 -> 3840x2160, quality mode 1"},
                          {"100%", 2560, 1440, NVSDK_NGX_PerfQuality_Value_MaxQuality, 3840, 2160,
                           "feature for 3840x2160 -> 3840x2160, quality mode 5"},
                          {"66%", 2560, 1440, NVSDK_NGX_PerfQuality_Value_MaxQuality, 2560, 1440,
                           "feature for 2560x1440 -> 3840x2160, quality mode 2"},
                          {"33%", 1280, 720, NVSDK_NGX_PerfQuality_Value_UltraPerformance, 1280, 720,
                           "feature for 1280x720 -> 3840x2160, quality mode 3"}};
    for (const Case& c : cases) {
      size(c.made_w, c.made_h, c.mode, c.w, c.h);
      npcmotion::rr::OnGameCreate();
      picture(c.w, c.h);
      const size_t lines_then = g_rr_lines.size();
      int before = 0;  // frames left to the game's DLSS until the size has stayed
      while (before < 60 && !step()) ++before;
      int ran = 0;
      for (int i = 0; i < 24; ++i) ran += step() ? 1 : 0;
      bool as_asked = false;
      for (size_t i = lines_then; i < g_rr_lines.size(); ++i)
        as_asked = as_asked || g_rr_lines[i].find(c.asked) != std::string::npos;
      const std::vector<uint32_t> shown = ReadBack(g, big[6].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const auto at = [&](UINT x, UINT y) {
        float rgb[3];
        Unpack11_11_10(shown[size_t(y) * kOutW + x], rgb);
        return rgb[1];
      };
      // Where the fields meet, along the middles of the upper and the left ones, and the picture's far corner.
      UINT across = 0, down = 0;
      while (across < kOutW && at(across, kOutH / 4) < (kFields[0][0] + kFields[0][1]) / 2) ++across;
      while (down < kOutH && at(kOutW / 4, down) < (kFields[0][0] + kFields[1][0]) / 2) ++down;
      const float corner = at(kOutW - 3, kOutH - 3);
      char text[320];
      snprintf(text, sizeof(text),
               "frames of %ux%u (%s, the game's DLSS made for %ux%u): %d left to that, then %d of 24 ran, the feature "
               "asked for them %s; the fields meet at %u, %u (1920, 1080), the far corner %.3f (0.4)",
               c.w, c.h, c.name, c.made_w, c.made_h, before, ran, as_asked ? "yes" : "NO", across, down, corner);
      Check(before == 19 && ran == 24 && as_asked && made(lines_then) == 1 && std::abs(int(across) - 1920) <= 4 &&
                std::abs(int(down) - 1080) <= 4 && std::fabs(corner - 0.4f) < 0.06f,
            text);
    }
    // A size that never stays, as the game's dynamic resolution has it: no feature for any but the one there is.
    const size_t lines_then = g_rr_lines.size();
    int ran = 0;
    for (int i = 0; i < 96; ++i) {
      const UINT w = i / 8 % 3 == 0 ? 1280 : i / 8 % 3 == 1 ? 1408 : 1536;
      size(1280, 720, NVSDK_NGX_PerfQuality_Value_UltraPerformance, w, w * 9 / 16);
      ran += step() ? 1 : 0;
    }
    Check(ran == 32 && made(lines_then) == 0, "a size that moves every 8 frames: " + std::to_string(ran) +
                                                  " of 96 frames ran, those of the feature's size (32), " +
                                                  std::to_string(made(lines_then)) + " features made (0)");
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Color, color.Get());
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Output, output.Get());
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Depth, depth.Get());
    NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_MotionVectors, motion.Get());
    size(kW, kH, NVSDK_NGX_PerfQuality_Value_MaxPerf, kW, kH);
    npcmotion::rr::OnGameCreate();
    int back = 0;
    while (back < 60 && !frame(back, true, false, 0)) ++back;
    Check(back == 19, "back at 1920x1080 after " + std::to_string(back) + " frames (19)");
  }
  // A malformed frame must go back to SR before writing guides or evaluating NGX. Check
  // the reason too, so a missing base pass cannot make these tests pass by accident.
  const auto rejected = [&](const char* reason, float exposure = 1.0f) {
    const bool ran = npcmotion::rr::Evaluate(g.list.Get(), params, exposure, &matrices, true);
    Check(!ran && npcmotion::rr::WhyNot().find(reason) != std::string::npos, std::string("rejects ") + reason);
  };
  const float nan = std::numeric_limits<float>::quiet_NaN();
  matrices.world_to_view[1] = nan;
  rejected("non-finite View");
  matrices.world_to_view[1] = 0.0f;
  matrices.view_to_clip[0] = 0.0f;
  rejected("invalid View basis or projection");
  matrices.view_to_clip[0] = kProjection[0];
  matrices.world_to_view[4] = 0.5f;
  rejected("invalid View basis or projection");
  matrices.world_to_view[4] = 0.0f;
  NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_PerfQualityValue, NVSDK_NGX_PerfQuality_Value_UltraQuality);
  rejected("unsupported Ray Reconstruction quality mode");
  NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_PerfQualityValue, NVSDK_NGX_PerfQuality_Value_MaxPerf);
  rejected("invalid scene exposure", nan);
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, 0xffffffffu);
  rejected("subrect is outside");
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Input_MV_SubrectBase_X, 0);
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, kOutW + 1);
  rejected("render extent exceeds");
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, kW + 1);
  rejected("outside a texture");
  NVSDK_NGX_Parameter_SetUI(params, NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, kW);
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_MV_Scale_Y, 0.0f);
  rejected("invalid motion scale");
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_MV_Scale_Y, float(kH));
  int original_flags = 0;
  params->Get(NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, &original_flags);
  NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                           original_flags | NVSDK_NGX_DLSS_Feature_Flags_MVJittered);
  rejected("expected HDR");
  NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags, original_flags);
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, 0.0f);
  Check(frame(19, true, false, 0), "a valid frame after invalid inputs runs again");
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_FrameTimeDeltaInMsec, 16.7f);
  printf("Ray Reconstruction status: %s\n", npcmotion::rr::Status().c_str());

  // A rejected input must leave no marker on a list the host may throw away.
  constexpr auto slots = ff7r::gpu::Completion::kSlots;
  for (uint32_t i = 0; i < slots; ++i)
    Check(!frame(int(i), false, false, 0, Finish::Discard) &&
              npcmotion::rr::WhyNot().find("no base pass") != std::string::npos,
          "reject a discarded frame without fresh guides");
  Check(frame(20, true, false, 0), "discarded input failures leave recording capacity available");

  // Keep the eighth recording open. The next evaluation on the same list
  // must fall back, then submitting that list frees exactly one set.
  for (uint32_t i = 1; i < slots; ++i)
    Check(frame(int(i), true, false, 0, Finish::Discard), "reserve a missing RR recording");
  Check(frame(18, true, false, 0, Finish::KeepOpen), "hold the final RR slot");
  Check(!frame(19, true, false, 0) && npcmotion::rr::WhyNot().find("GPU completion ring full") != std::string::npos,
        "full ring waits for delayed submission");
  Check(frame(20, true, false, 0), "one delayed completion restores RR without teardown");
  npcmotion::rr::Shutdown();
  npcmotion::rr::OnGameCreate();

  // No same-device timeout can prove that a list will never arrive. Exercise
  // the actual evaluator's teardown and restart twice with an exhausted ring.
  for (int cycle = 0; cycle < 2; ++cycle) {
    bool accepted = true;
    for (uint32_t i = 0; i < slots; ++i) accepted &= frame(int(i), true, false, 0, Finish::Discard);
    Check(accepted, "record every RR slot without submission");
    Check(!frame(20, true, false, 0) && npcmotion::rr::WhyNot().find("GPU completion ring full") != std::string::npos,
          "abandoned RR recordings block unsafe slot reuse");
    npcmotion::rr::Shutdown();
    Check(npcmotion::rr::WhyNot().find("no evaluation") != std::string::npos, "reset clears old RR failure state");
    npcmotion::rr::OnGameCreate();
    Check(frame(21, true, false, 0), "fresh RR evaluation after exhausted device state");
  }
  npcmotion::rr::Shutdown();
  NVSDK_NGX_D3D12_ReleaseFeature(super_resolution);
  NVSDK_NGX_D3D12_DestroyParameters(params);
  NVSDK_NGX_D3D12_Shutdown1(g.device.Get());
  g.Messages();
  if (g.debug_layer) Check(g.errors == 0, std::to_string(g.errors) + " D3D12 validation errors");
  printf("%s\n", g_failures == 0 ? "PASS" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
