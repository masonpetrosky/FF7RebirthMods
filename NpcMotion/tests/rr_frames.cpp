// Ray Reconstruction offline on a capture's frame (RayTracing/docs/plan.md, "Ray Reconstruction offline"):
// src/ray_reconstruction.cpp's evaluation driven as the game drives it, with the capture's depth, G-buffer and View
// and a colour a frame, so that what RR makes of a light can be judged without the game.
// - NGX initialised as the game initialises it (only the game's DLSS folder on its search path, so Ray Reconstruction
//   comes from where the game's comes from), the game's super resolution feature created with its flags, and each
//   frame's evaluation through npcmotion::rr::Evaluate as the DLSS hook hands it over: colour R11G11B10_FLOAT and zero
//   motion vectors RG16F at 1920x1080 (the camera still), depth R32G8X24, output 3840x2160, the View's matrices,
//   pre-exposure and jitter (TemporalJitterPixels from TemporalAAJitter: one frame's, held, as the colour is one
//   frame's geometry), the G-buffer bound anew each frame (the base pass).
// - The colour: each frame's from a folder (FF7RebirthRayTracing's probes_test --rr-frames: color_NNN.bin, the
//   upscaler's input R16G16B16A16_FLOAT with our light through the game's composite; hit_NNN.bin, our reflections'
//   specular hit distance R32_FLOAT, given as the add-on gives it), cycled when --frames asks for more; or one colour
//   for every frame (--color: the capture's own upscaler input, the check of the plumbing).
// - The output written at the frames --save names (raw R11G11B10_FLOAT, 3840x2160: <out>_fNNN.r11); with --twice the
//   whole run again from a reset, its last output against the first run's (Ray Reconstruction deterministic). With
//   --reset-every K, RR's history reset every K frames: its output with a short history, the stand-in for motion (the
//   camera here is still; FF7RebirthRayTracing session 89, Cloud's sword sparkling as he runs).
// usage: rr_frames.exe <the game's Win64 folder> <scratch folder> --view <View cbuffer> --depth <D32S8 texels>
//          --gbuffer <A> <B> <C> (--frames-dir <folder> | --color <R16G16B16A16 texels>) [--frames N]
//          [--no-hit-distance] [--save 1,8,32] [--out <prefix>] [--twice] [--reset-every K]
//          [--dlssd <folder>] [--preset auto|D|E|F]
// - The library: the game's own nvngx_dlssd.dll (its Streamline folder), as NGX finds it in the game (its log line
//   "running from"); --dlssd <folder>: the nvngx_dlssd.dll in that folder instead (another version, e.g. the one the
//   game ships). The model: NPC Motion's choice (Auto: by the card), or --preset's.
// Exit code 0 when every evaluation ran (and, with --twice, the runs agree) without validation errors.
// SPDX-License-Identifier: MIT

#include <nvsdk_ngx_defs_dlssd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "ray_reconstruction.hpp"
#include "rr_harness.hpp"
#include "rr_preset.hpp"

using namespace rrtest;

namespace {

int g_failures = 0;

void Check(bool ok, const std::string& what) {
  printf("%s %s\n", ok ? "  ok  " : "  FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::vector<uint8_t> ReadFile(const fs::path& path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

// The View members the DLSS hook reads in game (src/addon.cpp, kViewVariables and kViewMatrices; offsets as every
// game shader declares them).
constexpr size_t kTranslatedWorldToView = 320, kViewToClipNoAA = 640, kPreViewTranslation = 1248,
                 kTemporalAAJitter = 2464, kPreExposure = 2628;

struct View {
  npcmotion::rr::Matrices matrices = {};
  float jitter[2] = {};  // TemporalJitterPixels
  float pre_exposure = 1;
};

bool ReadView(const fs::path& path, View* view) {
  const std::vector<uint8_t> bytes = ReadFile(path);
  if (bytes.size() < kPreExposure + 4) return false;
  const auto at = [&](size_t offset) {
    float v;
    memcpy(&v, bytes.data() + offset, 4);
    return v;
  };
  // WorldToView = Translation(PreViewTranslation) * TranslatedWorldToView (row vectors), as the add-on builds it.
  float tw2v[16], pre[3];
  for (int i = 0; i < 16; ++i) tw2v[i] = at(kTranslatedWorldToView + 4 * i);
  for (int i = 0; i < 3; ++i) pre[i] = at(kPreViewTranslation + 4 * i);
  memcpy(view->matrices.world_to_view, tw2v, sizeof(tw2v));
  for (int c = 0; c < 3; ++c)
    view->matrices.world_to_view[12 + c] =
        tw2v[12 + c] + pre[0] * tw2v[0 + c] + pre[1] * tw2v[4 + c] + pre[2] * tw2v[8 + c];
  view->matrices.world_to_view[15] = 1.0f;
  for (int i = 0; i < 16; ++i) view->matrices.view_to_clip[i] = at(kViewToClipNoAA + 4 * i);
  // Unreal: TemporalAAJitter.xy = (2 x, -2 y) / the view's size for TemporalJitterPixels (x, y).
  view->jitter[0] = at(kTemporalAAJitter) * float(kW) / 2;
  view->jitter[1] = -at(kTemporalAAJitter + 4) * float(kH) / 2;
  view->pre_exposure = at(kPreExposure);
  return true;
}

// R16G16B16A16_FLOAT texels as R11G11B10_FLOAT.
std::vector<uint32_t> PackColor(const std::vector<uint8_t>& half4) {
  std::vector<uint32_t> packed(half4.size() / 8);
  for (size_t i = 0; i < packed.size(); ++i) {
    float rgb[3];
    for (int c = 0; c < 3; ++c) {
      uint16_t h;
      memcpy(&h, half4.data() + i * 8 + c * 2, 2);
      rgb[c] = HalfToFloat(h);
    }
    packed[i] = Pack11_11_10(rgb);
  }
  return packed;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 3) {
    printf(
        "usage: rr_frames.exe <the game's Win64 folder> <scratch folder> --view <file> --depth <file> --gbuffer <A> "
        "<B> <C> (--frames-dir <folder> | --color <file>) [--frames N] [--no-hit-distance] [--save 1,8,32] "
        "[--out <prefix>] [--twice] [--reset-every K] [--dlssd <folder>] [--preset auto|D|E|F]\n");
    return 2;
  }
  GameFolders folders(argv[1]);
  const fs::path scratch = argv[2];
  fs::create_directories(scratch);
  fs::path view_path, depth_path, gbuffer_paths[3], frames_dir, color_path, out = scratch / "rr";
  int frames = 0, reset_every = 0;
  bool hit_distance = true, twice = false;
  std::set<int> save;
  for (int i = 3; i < argc; ++i) {
    const std::wstring a = argv[i];
    const bool more = i + 1 < argc;
    if (a == L"--view" && more) view_path = argv[++i];
    else if (a == L"--depth" && more) depth_path = argv[++i];
    else if (a == L"--gbuffer" && i + 3 < argc)
      for (fs::path& p : gbuffer_paths) p = argv[++i];
    else if (a == L"--frames-dir" && more) frames_dir = argv[++i];
    else if (a == L"--color" && more) color_path = argv[++i];
    else if (a == L"--frames" && more) frames = _wtoi(argv[++i]);
    else if (a == L"--no-hit-distance") hit_distance = false;
    else if (a == L"--twice") twice = true;
    else if (a == L"--reset-every" && more) reset_every = _wtoi(argv[++i]);
    else if (a == L"--out" && more) out = argv[++i];
    else if (a == L"--dlssd" && more) folders.streamline = fs::weakly_canonical(argv[++i]);
    else if (a == L"--preset" && more) {
      const std::wstring text = argv[++i];
      const auto letter = text.size() == 1 && text[0] <= 0x7f ? std::string(1, static_cast<char>(text[0])) : "";
      npcmotion::rr::SetPreset(npcmotion::rr::PresetFromText(letter));
    } else if (a == L"--save" && more) {
      std::wstring list = argv[++i];
      for (size_t s = 0; s < list.size();) {
        const size_t e = std::min(list.find(L',', s), list.size());
        save.insert(_wtoi(list.substr(s, e - s).c_str()));
        s = e + 1;
      }
    } else {
      printf("unknown argument %ls\n", a.c_str());
      return 2;
    }
  }

  // The inputs.
  View view;
  if (!ReadView(view_path, &view)) {
    printf("no View cbuffer at %ls\n", view_path.c_str());
    return 2;
  }
  const std::vector<uint8_t> depth_texels = ReadFile(depth_path);
  std::vector<uint8_t> gbuffer_texels[3];
  for (int i = 0; i < 3; ++i) gbuffer_texels[i] = ReadFile(gbuffer_paths[i]);
  const size_t pixels = size_t(kW) * kH;
  bool inputs = depth_texels.size() == pixels * 8;
  for (const auto& t : gbuffer_texels) inputs = inputs && t.size() == pixels * 4;
  std::vector<fs::path> colors, hits;
  if (!frames_dir.empty())
    for (int n = 0;; ++n) {
      char name[32];
      snprintf(name, sizeof(name), "color_%03d.bin", n);
      if (!fs::exists(frames_dir / name)) break;
      colors.push_back(frames_dir / name);
      snprintf(name, sizeof(name), "hit_%03d.bin", n);
      hits.push_back(frames_dir / name);
    }
  else if (!color_path.empty()) colors.push_back(color_path);
  if (!inputs || colors.empty()) {
    printf("missing inputs: the depth (%zu bytes), the G-buffer or the colour (%zu frames)\n", depth_texels.size(),
           colors.size());
    return 2;
  }
  if (frames <= 0) frames = int(colors.size());
  if (save.empty()) save.insert(frames);
  const bool hit_files = hit_distance && !frames_dir.empty();
  printf("%d evaluations of %zu colour frame(s)%s; pre-exposure %g, jitter (%.4f, %.4f) px\n", frames, colors.size(),
         hit_files      ? " with our hit distance"
         : hit_distance ? ""
                        : " without a hit distance",
         view.pre_exposure, view.jitter[0], view.jitter[1]);

  Gpu g;
  if (!g.Create()) {
    printf("no D3D12 device\n");
    return 2;
  }
  // NGX with the game's DLSS and Streamline folders: in the game Ray Reconstruction runs from the Streamline
  // folder's file, also where the driver has a newer one of its own (2026-12-12: 310.3.0 there against the driver's
  // 310.9.0). With the DLSS folder alone NGX took the driver's, a library the game does not run (rr_offline.sh's
  // judgements before 2026-12-12 were through it).
  if (!fs::exists(folders.streamline / "nvngx_dlssd.dll"))
    printf("no nvngx_dlssd.dll in %ls: NGX finds Ray Reconstruction where it can\n", folders.streamline.c_str());
  NVSDK_NGX_Result result = InitNgx(g, folders, 2, scratch);
  Check(NVSDK_NGX_SUCCEED(result) && RrAvailable(), "NGX initialised, Ray Reconstruction available");
  if (g_failures != 0) return 1;

  ComPtr<ID3D12Resource> color =
      Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R11G11B10_FLOAT, D3D12_RESOURCE_FLAG_NONE, kRead, L"colour");
  ComPtr<ID3D12Resource> output =
      Texture(g.device.Get(), kOutW, kOutH, DXGI_FORMAT_R11G11B10_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, L"output");
  ComPtr<ID3D12Resource> motion = Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE,
                                          kRead, L"motion vectors");  // committed memory starts zeroed
  ComPtr<ID3D12Resource> hit = Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE,
                                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, L"specular hit distance");
  ComPtr<ID3D12Resource> depth =
      Texture(g.device.Get(), kW, kH, DXGI_FORMAT_R32G8X24_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
              D3D12_RESOURCE_STATE_COPY_DEST, L"depth");
  {
    std::vector<float> plane(pixels);  // the depth plane: each texel's first 4 bytes
    for (size_t i = 0; i < pixels; ++i) memcpy(&plane[i], depth_texels.data() + i * 8, 4);
    Upload(g, depth.Get(), plane.data(), 4, D3D12_RESOURCE_STATE_COPY_DEST, kRead, 0);
  }
  ComPtr<ID3D12Resource> gbuffer[3];
  static const wchar_t* const kNames[3] = {L"GBufferA", L"GBufferB", L"GBufferC"};
  for (int i = 0; i < 3; ++i) {
    gbuffer[i] = Texture(g.device.Get(), kW, kH, kGBufferFormats[i], D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                         D3D12_RESOURCE_STATE_COPY_DEST, kNames[i]);
    Upload(g, gbuffer[i].Get(), gbuffer_texels[i].data(), 4, D3D12_RESOURCE_STATE_COPY_DEST, kRead);
  }

  NVSDK_NGX_Handle* super_resolution = nullptr;
  NVSDK_NGX_Parameter* const params = GameFeature(g, &super_resolution);
  Check(params != nullptr, "the game's super resolution feature created");
  if (params == nullptr) return 1;
  npcmotion::rr::OnGameCreate();
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Color, color.Get());
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Output, output.Get());
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_Depth, depth.Get());
  NVSDK_NGX_Parameter_SetD3d12Resource(params, NVSDK_NGX_Parameter_MotionVectors, motion.Get());
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Jitter_Offset_X, view.jitter[0]);
  NVSDK_NGX_Parameter_SetF(params, NVSDK_NGX_Parameter_Jitter_Offset_Y, view.jitter[1]);
  npcmotion::rr::SetLogger(OnRrLog);
  npcmotion::rr::SetWanted(true);
  npcmotion::rr::SetTestHitDistance(true, hit_files ? hit.Get() : nullptr);

  std::vector<uint32_t> first_last;
  int evaluated = 0;
  for (int run = 0; run < (twice ? 2 : 1); ++run) {
    NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, 1);  // each run from a reset
    size_t loaded = SIZE_MAX;
    for (int n = 1; n <= frames; ++n) {
      const size_t k = size_t(n - 1) % colors.size();
      if (k != loaded) {  // one colour for every frame is uploaded once
        const std::vector<uint8_t> half4 = ReadFile(colors[k]);
        if (half4.size() != pixels * 8) {
          printf("%ls: %zu bytes, not 1920x1080 R16G16B16A16\n", colors[k].c_str(), half4.size());
          return 2;
        }
        const std::vector<uint32_t> packed = PackColor(half4);
        Upload(g, color.Get(), packed.data(), 4, kRead, kRead);
        if (hit_files) {
          const std::vector<uint8_t> h = ReadFile(hits[k]);
          if (h.size() != pixels * 4) {
            printf("%ls: %zu bytes, not 1920x1080 R32_FLOAT\n", hits[k].c_str(), h.size());
            return 2;
          }
          Upload(g, hit.Get(), h.data(), 4, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        loaded = k;
      }
      if (reset_every > 0 && n > 1 && (n - 1) % reset_every == 0)
        NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, 1);
      npcmotion::rr::OnGBuffer(gbuffer[0].Get(), gbuffer[1].Get(), gbuffer[2].Get(), kGBufferFormats[0],
                               kGBufferFormats[1], kGBufferFormats[2]);
      const bool ran = npcmotion::rr::Evaluate(g.list.Get(), params, view.pre_exposure, &view.matrices);
      g.Submit();
      NVSDK_NGX_Parameter_SetI(params, NVSDK_NGX_Parameter_Reset, 0);
      if (!ran) {
        Check(false, "evaluation " + std::to_string(n) + " ran (" + npcmotion::rr::Status() + ")");
        break;
      }
      ++evaluated;
      if (run == 0 && save.count(n) != 0) {
        const std::vector<uint32_t> texels = ReadBack(g, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        char suffix[32];
        snprintf(suffix, sizeof(suffix), "_f%03d.r11", n);
        fs::path file = out;
        file += suffix;
        std::ofstream f(file, std::ios::binary);
        f.write(reinterpret_cast<const char*>(texels.data()), std::streamsize(texels.size() * 4));
        size_t bad = 0;
        double sum = 0;
        for (size_t i = 0; i < texels.size(); i += 61) {
          float c[3];
          Unpack11_11_10(texels[i], c);
          for (float v : c) {
            if (!std::isfinite(v)) ++bad;
            sum += v;
          }
        }
        printf("frame %d: output written to %ls (mean %.4g a channel, %zu not finite in the sample)\n", n, file.c_str(),
               sum / (3.0 * double((texels.size() + 60) / 61)), bad);
      }
    }
    const std::vector<uint32_t> last = ReadBack(g, output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    if (run == 0) {
      first_last = last;
    } else {
      size_t differ = 0;
      for (size_t i = 0; i < last.size(); ++i) differ += last[i] != first_last[i];
      Check(differ == 0,
            "the second run's last output the first's bit for bit (" + std::to_string(differ) + " texels differ)");
    }
  }
  Check(evaluated == frames * (twice ? 2 : 1), std::to_string(evaluated) + " evaluations ran");
  printf("Ray Reconstruction status: %s\n", npcmotion::rr::Status().c_str());

  npcmotion::rr::SetTestHitDistance(false, nullptr);
  npcmotion::rr::Shutdown();
  NVSDK_NGX_D3D12_ReleaseFeature(super_resolution);
  NVSDK_NGX_D3D12_DestroyParameters(params);
  NVSDK_NGX_D3D12_Shutdown1(g.device.Get());
  g.Messages();
  if (g.debug_layer) Check(g.errors == 0, std::to_string(g.errors) + " D3D12 validation errors");
  printf("%s\n", g_failures == 0 ? "PASS" : "FAIL");
  return g_failures == 0 ? 0 : 1;
}
