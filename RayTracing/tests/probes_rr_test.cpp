// Split module of probes_test.cpp: reflections, --rr-frames, --sword-test, --emissive-test, --rr-profile.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "composite_patch.hpp"
#include "compute.hpp"
#include "kReflectAlong.h"
#include "kReflectTrace.h"
#include "kReflectTrace2.h"
#include "kSectionFinalize.h"
#include "probes_test.hpp"
#include "reflections.hpp"
#include "textures.hpp"
#include "view_layout.h"

namespace ff7rt::probes_test {

// Build 37's learning of what glows, offline (probes_test.hpp).
bool LearnEmissive(ff7rt::test::Gpu& gpu, ff7rt::test::GiScene& scene, ff7rt::test::Checks& check,
                   const ff7rt::gi::LightInputs& in, uint32_t width, uint32_t height, const std::string& bin,
                   ID3D12QueryHeap* queries, ID3D12Resource* stamps, UINT64 ticks, std::vector<double>* ms) {
  const size_t pixels = size_t{width} * height;
  const std::vector<uint8_t> em_raw = ff7rt::test::ReadFile(bin);
  if (em_raw.size() < pixels * 8) return false;
  // Upload R16G16B16A16_FLOAT 2D texture in RENDER_TARGET state (exact game state at AtAoReader).
  D3D12_RESOURCE_DESC td = {};
  td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  td.Width = width;
  td.Height = height;
  td.DepthOrArraySize = 1;
  td.MipLevels = 1;
  td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  td.SampleDesc.Count = 1;
  td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  D3D12_HEAP_PROPERTIES hp = {};
  hp.Type = D3D12_HEAP_TYPE_DEFAULT;
  ID3D12Resource* sc_tex = nullptr;
  check(SUCCEEDED(gpu.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST,
                                                      nullptr, IID_PPV_ARGS(&sc_tex))),
        "create SceneColor test texture");
  const uint32_t row_pitch =
      (width * 8 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
  std::vector<uint8_t> pitched(size_t{row_pitch} * height, 0);
  for (uint32_t y = 0; y < height; ++y)
    memcpy(pitched.data() + size_t{y} * row_pitch, em_raw.data() + size_t{y} * width * 8, size_t{width} * 8);
  ID3D12Resource* sc_up = gpu.Upload(pitched);
  gpu.Run([&](ID3D12GraphicsCommandList* list) {
    D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
    src.pResource = sc_up;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, row_pitch};
    dst.pResource = sc_tex;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    ff7rt::compute::Transition(list, sc_tex, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);
  });
  sc_up->Release();
  ff7rt::screen::Pass screen_pass;
  std::string pass_err;
  check(screen_pass.Initialize(gpu.device, &pass_err), "screen_pass.Initialize: " + pass_err);
  // Make Finalize PSO to flush emissive sums into section averages.
  ID3D12RootSignature* fin_root = ff7rt::compute::MakeRootSignature(
      gpu.device,
      {ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 9, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE),
       ff7rt::compute::RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2, 0, D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE),
       ff7rt::compute::RootConstants(0, 99, 6)},
      "emissive finalize", &pass_err);
  ID3D12PipelineState* fin_pso =
      fin_root ? ff7rt::compute::MakePipeline(gpu.device, fin_root, kSectionFinalize, sizeof(kSectionFinalize),
                                              "emissive finalize", &pass_err)
               : nullptr;
  check(fin_pso != nullptr, "finalize pso: " + pass_err);
  ff7rt::screen::Inputs si;
  si.depth = scene.Slot(0);
  si.view = in.view;
  si.tlas = in.tlas;
  si.records = in.records;
  si.uv_soup = in.uv_soup;
  si.masks = in.masks;
  memcpy(si.alpha_limits, in.alpha_limits, sizeof(si.alpha_limits));
  si.albedo_records = in.albedo_records;
  si.sections = in.section_albedo;
  si.section_slots = in.section_slots;
  si.fit = in.fit;
  for (uint32_t f = 0; f < 16; ++f) {
    gpu.Run([&](ID3D12GraphicsCommandList* list) {
      list->SetDescriptorHeaps(1, &scene.heap);
      if (queries != nullptr) list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
      const bool ok = screen_pass.RecordEmissive(list, si, sc_tex, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                 1.0f / scene.pre_exposure, ff7rt::survey::SectionEmissiveCell(f));
      check(ok, "RecordEmissive returned false");
      if (queries != nullptr) list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
      list->SetComputeRootSignature(fin_root);
      list->SetPipelineState(fin_pso);
      list->SetComputeRootShaderResourceView(0, in.records);  // unused by Finalize
      list->SetComputeRootUnorderedAccessView(1, in.section_albedo);
      const uint32_t fc[6] = {0, 0, 0, ff7rt::survey::kNoSampleCell, in.section_slots, 0};
      list->SetComputeRoot32BitConstants(2, 6, fc, 0);
      list->Dispatch((in.section_slots + 63) / 64, 1, 1);
      ff7rt::compute::UavBarrier(list);
      if (queries != nullptr) list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
    });
    if (queries != nullptr) {
      const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 2);
      ms->push_back(static_cast<double>(t[1] - t[0]) * 1000.0 / ticks);
    }
  }
  fin_pso->Release();
  fin_root->Release();
  screen_pass.Shutdown();
  sc_tex->Release();
  return true;
}

bool RunProbesRrChecks(Context& ctx, int* exit_code) {
  const bool lamp_checks = !ctx.lamps_dir.empty();
  (void)lamp_checks;
  const char* const argv5 = ctx.argv5;
  const char* const argv6 = ctx.argv6;
  const char* const argv7 = ctx.argv7;
  (void)argv5;
  (void)argv6;
  (void)argv7;
  auto& scene = ctx.scene;
  auto& sample = scene.sample;
  auto& gpu = ctx.gpu;
  auto& check = ctx.check;
  auto& in = ctx.in;
  auto& game_in = ctx.game_in;
  auto& every = ctx.every;
  auto& game_schedule = ctx.game_schedule;
  const uint32_t width = ctx.width, height = ctx.height;
  const size_t pixels = ctx.pixels;
  const uint32_t ref_w = ctx.ref_w, ref_h = ctx.ref_h;
  const uint32_t pu = ctx.pu, su = ctx.su;
  const float* const camera = ctx.camera;
  const float* const pre = ctx.pre;
  const float* const translated_camera = ctx.translated_camera;
  const float pre_exposure = ctx.pre_exposure;
  auto& frame = ctx.frame;
  auto& lamp_address = ctx.lamp_address;
  auto& lamp_count = ctx.lamp_count;
  auto& ref_lamp_address = ctx.ref_lamp_address;
  auto& ref_lamp_count = ctx.ref_lamp_count;
  auto& gbuffer_c_address = ctx.gbuffer_c_address;
  ID3D12Resource* const out = ctx.out;
  ID3D12Resource* const zeros = ctx.zeros;
  ID3D12Resource* const screen_out = ctx.screen_out;
  ID3D12Resource* const ao_out = ctx.ao_out;
  ID3D12PipelineState* const paths_pso = ctx.paths_pso;
  ID3D12PipelineState* const paths_one_pso = ctx.paths_one_pso;
  ID3D12RootSignature* const test_root = ctx.test_root;
  auto& error = ctx.error;
  const bool gbv = ctx.gbv;
  const auto& images = ctx.images;
  const auto& lamps_dir = ctx.lamps_dir;
  const uint32_t lamp_copies = ctx.lamp_copies;
  const bool gather = ctx.gather;
  const int gather_hits = ctx.gather_hits;
  const uint32_t floor_frames = ctx.floor_frames;
  const uint32_t floor_reach = ctx.floor_reach;
  const uint32_t floor_character_rays = ctx.floor_character_rays;
  const uint32_t floor_details = ctx.floor_details;
  const uint32_t floor_first_dynamic = ctx.floor_first_dynamic;
  const uint32_t contact_frames = ctx.contact_frames;
  const uint32_t pixel_frames = ctx.pixel_frames;
  const uint32_t pixel_hits = ctx.pixel_hits;
  const bool bounce_cache = ctx.bounce_cache;
  const bool pixel_lag = ctx.pixel_lag;
  const uint32_t pixel_tag = ctx.pixel_tag;
  const uint32_t character_flares = ctx.character_flares;
  const auto& flares_only = ctx.flares_only;
  const uint32_t character_rays = ctx.character_rays;
  const uint32_t character_reach = ctx.character_reach;
  const auto& reflections = ctx.reflections;
  const auto& rr_frames = ctx.rr_frames;
  const uint32_t rr_frame_count = ctx.rr_frame_count;
  const auto& rr_upscaler = ctx.rr_upscaler;
  const auto& emissive_bin = ctx.emissive_bin;
  const uint32_t rr_reflect_reach = ctx.rr_reflect_reach;
  const uint32_t rr_reflect_rays = ctx.rr_reflect_rays;
  const uint32_t rr_glossy_form = ctx.rr_glossy_form;
  const auto& rr_fake_motion = ctx.rr_fake_motion;
  const auto& sword_test = ctx.sword_test;
  const auto& emissive_test = ctx.emissive_test;
  const bool rr_profile = ctx.rr_profile;
  const auto& fits = ctx.fits;
  const auto& gbuffer_c = ctx.gbuffer_c;
  const auto& ssr_capture = ctx.ssr_capture;
  const auto& view = ctx.view;
  const auto& facing = ctx.facing;
  const auto& ref = ctx.ref;
  const auto& ref_one = ctx.ref_one;
  const auto& light = ctx.light;
  const auto& one_light = ctx.one_light;
  const auto& day_lamps = ctx.day_lamps;
  const auto& load_lamps = ctx.load_lamps;
  const auto& update = ctx.update;
  const auto& sample_light = ctx.sample_light;
  const auto& probe_census = ctx.probe_census;
  const auto& run_reference = ctx.run_reference;
  const auto& gather_raw = ctx.gather_raw;
  const auto& gather_light = ctx.gather_light;
  const auto& tiles_of = ctx.tiles_of;
  const auto& independence = ctx.independence;
  const auto& fitting_report = ctx.fitting_report;
  const auto& against_gather = ctx.against_gather;
  const auto& as_composite = ctx.as_composite;
  const auto& ao_converged = ctx.ao_converged;
  const auto& pso = ctx.pso;
  const auto& bind_test = ctx.bind_test;
  const auto& finish = ctx.finish;
  (void)scene;
  (void)sample;
  (void)gpu;
  (void)check;
  (void)in;
  (void)game_in;
  (void)every;
  (void)game_schedule;
  (void)width;
  (void)height;
  (void)pixels;
  (void)ref_w;
  (void)ref_h;
  (void)pu;
  (void)su;
  (void)camera;
  (void)pre;
  (void)translated_camera;
  (void)pre_exposure;
  (void)frame;
  (void)lamp_address;
  (void)lamp_count;
  (void)ref_lamp_address;
  (void)ref_lamp_count;
  (void)gbuffer_c_address;
  (void)out;
  (void)zeros;
  (void)screen_out;
  (void)ao_out;
  (void)paths_pso;
  (void)paths_one_pso;
  (void)test_root;
  (void)error;
  (void)gbv;
  (void)images;
  (void)lamps_dir;
  (void)lamp_copies;
  (void)gather;
  (void)gather_hits;
  (void)floor_frames;
  (void)floor_reach;
  (void)floor_character_rays;
  (void)floor_details;
  (void)floor_first_dynamic;
  (void)contact_frames;
  (void)pixel_frames;
  (void)pixel_hits;
  (void)bounce_cache;
  (void)pixel_lag;
  (void)pixel_tag;
  (void)character_flares;
  (void)flares_only;
  (void)character_rays;
  (void)character_reach;
  (void)reflections;
  (void)rr_frames;
  (void)rr_frame_count;
  (void)rr_upscaler;
  (void)emissive_bin;
  (void)rr_reflect_reach;
  (void)rr_reflect_rays;
  (void)rr_glossy_form;
  (void)rr_fake_motion;
  (void)sword_test;
  (void)emissive_test;
  (void)rr_profile;
  (void)fits;
  (void)gbuffer_c;
  (void)ssr_capture;
  (void)view;
  (void)facing;
  (void)ref;
  (void)ref_one;
  (void)light;
  (void)one_light;
  (void)day_lamps;
  (void)load_lamps;
  (void)update;
  (void)sample_light;
  (void)probe_census;
  (void)run_reference;
  (void)gather_raw;
  (void)gather_light;
  (void)tiles_of;
  (void)independence;
  (void)fitting_report;
  (void)against_gather;
  (void)as_composite;
  (void)ao_converged;
  (void)pso;
  (void)bind_test;
  (void)finish;
  if (!reflections.empty()) {
    const std::vector<float> factor = GameFactor(ctx);
    const auto make = [&](const void* code, size_t size, const char* name) {
      ID3D12PipelineState* state =
          ff7rt::compute::MakePipeline(gpu.device, ff7rt::probes::RootSignature(), code, size, name, &error);
      if (state == nullptr) std::printf("%s: %s\n", name, error.c_str());
      return state;
    };
    ID3D12PipelineState* trace1 = make(kReflectTrace, sizeof(kReflectTrace), "our reflections, one hit");
    ID3D12PipelineState* trace2 = make(kReflectTrace2, sizeof(kReflectTrace2), "our reflections, two hits");
    ID3D12PipelineState* along = make(kReflectAlong, sizeof(kReflectAlong), "the cascades along the reflection");
    // A frame of a way of ours into screen_out (Out: float4 a pixel added), `settings` its samples_pitch.
    using Frame = std::function<void(ID3D12GraphicsCommandList*, ff7rt::gi::LightInputs&)>;
    const auto single = [&](ID3D12PipelineState* state, uint32_t settings) -> Frame {
      return [&, state, settings](ID3D12GraphicsCommandList* list, ff7rt::gi::LightInputs& li) {
        li.samples_pitch = settings;
        ff7rt::probes::RecordWithProbes(list, li, state, screen_out->GetGPUVirtualAddress(), 0, (width + 7) / 8,
                                        (height + 7) / 8);
        ff7rt::compute::UavBarrier(list);
      };
    };
    // Each pixel's own rays at a rate by roughness, as the game runs them (src/reflections.hpp), the tests' form: R w
    // and w added into screen_out.
    const auto at_rate = [&](const ff7rt::reflections::Settings& settings) -> Frame {
      return [&, settings](ID3D12GraphicsCommandList* list, ff7rt::gi::LightInputs& li) {
        ff7rt::reflections::RecordRays(list, li, settings);
        ff7rt::reflections::RecordResolveTests(list, li, settings, screen_out->GetGPUVirtualAddress());
      };
    };
    // `frames` frames (each its own random numbers) summed into screen_out, or (each) each frame read back alone, once
    // its list has run (until 2026-11-25 the read was recorded with the frame, so it took the frame before: the budget
    // run's noise was 31 frames and the 256 frames' sum before them).
    const auto run_frames = [&](const Frame& frame, uint32_t frames, uint32_t first,
                                std::vector<std::vector<float>>* each) {
      const uint32_t batch = each != nullptr ? 1 : 8;
      for (uint32_t f = 0; f < frames; f += batch) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          if (f == 0 || each != nullptr) {
            list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
            ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          }
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          for (uint32_t g = f; g < std::min(f + batch, frames); ++g) {
            ff7rt::gi::LightInputs li = in;
            li.frame = first + g;
            li.out_pitch = width;
            if (bounce_cache) ff7rt::probes::RecordBounceCache(list, li);
            frame(list, li);
          }
          ff7rt::probes::RecordEnd(list);
        });
        if (each != nullptr) each->push_back(gpu.ReadArray<float>(screen_out, pixels * 4));
      }
      return each != nullptr ? std::vector<float>() : gpu.ReadArray<float>(screen_out, pixels * 4);
    };
    // R at a pixel from a sum (rgb w L, w w), as the composite would show it at the reference's pixel r.
    const auto shown = [&](const float* sum, size_t r, int c) {
      return sum[3] > 0 && !factor.empty() ? in.pre_exposure * sum[c] / sum[3] * factor[r * 4 + c] : 0.0f;
    };
    const auto ref_pixel = [&](uint32_t i, uint32_t j) {
      return size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
    };
    const auto write_ours = [&](const std::string& name, const std::vector<float>& sum) {
      if (sum.empty() || factor.empty()) return;
      std::vector<float> rgb(size_t{ref_w} * ref_h * 3, 0.0f);
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          const size_t r = size_t{j} * ref_w + i, p = ref_pixel(i, j);
          for (int c = 0; c < 3; ++c) rgb[r * 3 + c] = shown(sum.data() + p * 4, r, c);
        }
      std::ofstream f(reflections + "_" + name + ".bin", std::ios::binary);
      f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size() * 4));
      check(static_cast<bool>(f), "the reflections' file not written: " + name);
      std::printf("  our reflections (%s) written to %s_%s.bin\n", name.c_str(), reflections.c_str(), name.c_str());
    };
    // The noise: each frame's R at the reference's pixels, each pixel's deviation over the frames over the larger of
    // its mean and a tenth of its 64 px tile's mean (stage 5's floored measure), on the pixels the tests' scene holds,
    // below roughness 0.4 and all. Each pixel's deviation (as the composite shows it, unfloored) also written to
    // <prefix>_<name>_sd.bin (float32 a reference pixel) for tools/sword_reference.py.
    const auto noise = [&](const char* name, const char* what, const std::vector<std::vector<float>>& frames) {
      if (frames.empty() || factor.empty()) return;
      constexpr uint32_t kTileRef = 64 / kStep;
      const uint32_t tiles_x = (ref_w + kTileRef - 1) / kTileRef, tiles_y = (ref_h + kTileRef - 1) / kTileRef;
      const double n = static_cast<double>(frames.size());
      std::vector<double> mean(size_t{ref_w} * ref_h, 0.0), sq(mean.size(), 0.0), tile(size_t{tiles_x} * tiles_y, 0.0);
      std::vector<uint32_t> tile_n(tile.size(), 0);
      for (const std::vector<float>& v : frames)
        for (uint32_t j = 0; j < ref_h; ++j)
          for (uint32_t i = 0; i < ref_w; ++i) {
            const size_t r = size_t{j} * ref_w + i;
            const float* s = v.data() + ref_pixel(i, j) * 4;
            const double l = Luminance(shown(s, r, 0), shown(s, r, 1), shown(s, r, 2));
            mean[r] += l / n;
            sq[r] += l * l / n;
          }
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          if (!fits[ref_pixel(i, j)]) continue;
          tile[size_t{j / kTileRef} * tiles_x + i / kTileRef] += mean[size_t{j} * ref_w + i];
          ++tile_n[size_t{j / kTileRef} * tiles_x + i / kTileRef];
        }
      std::vector<float> sd(mean.size());
      for (size_t r = 0; r < sd.size(); ++r)
        sd[r] = static_cast<float>(std::sqrt(std::max(0.0, sq[r] - mean[r] * mean[r])));
      std::ofstream(reflections + "_" + name + "_sd.bin", std::ios::binary)
          .write(reinterpret_cast<const char*>(sd.data()), static_cast<std::streamsize>(sd.size() * 4));
      std::vector<double> all, smooth, people;
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          const size_t r = size_t{j} * ref_w + i, t = size_t{j / kTileRef} * tiles_x + i / kTileRef;
          const double tile_mean = tile[t] / std::max(1u, tile_n[t]);
          if (!fits[ref_pixel(i, j)] || !(tile_mean > 0)) continue;
          const double d = std::sqrt(std::max(0.0, sq[r] - mean[r] * mean[r])) / std::max(mean[r], 0.1 * tile_mean);
          all.push_back(d);
          if (factor[r * 4 + 3] < 0.4f) smooth.push_back(d);
          // The characters and props (the faces' pass: green 2 where the camera's ray meets one), reported apart.
          if (!facing.empty() && facing[ref_pixel(i, j) * 3 + 1] > 1.5f) people.push_back(d);
        }
      std::printf(
          "  %s: its noise, each pixel's deviation over %zu frames over the larger of its mean and a tenth of "
          "its tile's: below roughness 0.4 %.3f at the median, %.3f at the 90th percentile; all %.3f, %.3f; "
          "the characters and props (%zu pixels) %.3f, %.3f\n",
          what, frames.size(), Percentile(smooth, 0.5), Percentile(smooth, 0.9), Percentile(all, 0.5),
          Percentile(all, 0.9), people.size(), Percentile(people, 0.5), Percentile(people, 0.9));
    };
    // The cost: a frame's GPU time (the median of 5 means of 16 frames, the first 16 a warm-up).
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 32, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(32 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    const auto cost = [&](const Frame& frame) {
      std::vector<double> means;
      for (int round = 0; round < 6; ++round) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          for (uint32_t f = 0; f < 16; ++f) {
            ff7rt::gi::LightInputs li = in;
            li.frame = 15000 + round * 16 + f;
            li.out_pitch = width;
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2);
            frame(list, li);
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2 + 1);
          }
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 32, stamps, 0);
        });
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 32);
        double ms = 0;
        for (uint32_t f = 0; f < 16; ++f) ms += static_cast<double>(t[f * 2 + 1] - t[f * 2]) * 1000.0 / ticks / 16;
        if (round > 0) means.push_back(ms);
      }
      return Percentile(means, 0.5);
    };
    const auto cutoff = [](float c) {
      uint32_t bits = 0;
      memcpy(&bits, &c, 4);
      return bits;
    };
    if (trace1 != nullptr && trace2 != nullptr && along != nullptr) {
      write_ours("h1", run_frames(single(trace1, 0), 256, 13000, nullptr));
      write_ours("h2", run_frames(single(trace2, 0), 256, 13000, nullptr));
      write_ours("along", run_frames(single(along, 0), 1, 0, nullptr));
      std::vector<std::vector<float>> frames;
      run_frames(single(trace2, 0), 32, 14000, &frames);
      noise("trace2", "one ray a pixel a frame, two hits", frames);
      if (!gbv) {
        size_t below[2] = {}, surface_pixels = 0;
        for (uint32_t r = 0; r < ref_w * ref_h && !factor.empty(); ++r) {
          if (!(factor[r * 4 + 3] > 0) && factor[r * 4] == 0) continue;
          ++surface_pixels;
          below[0] += factor[r * 4 + 3] < 0.6f;
          below[1] += factor[r * 4 + 3] < 0.4f;
        }
        std::printf(
            "  our reflections' ray pass a frame at %u x %u (the median of 5 means of 16 frames): one hit %.3f "
            "ms every pixel, %.3f below roughness 0.6, %.3f below 0.4; two hits %.3f, %.3f, %.3f (of the "
            "surface pixels %.1f%% below 0.6, %.1f%% below 0.4)\n",
            width, height, cost(single(trace1, 0)), cost(single(trace1, cutoff(0.6f))),
            cost(single(trace1, cutoff(0.4f))), cost(single(trace2, 0)), cost(single(trace2, cutoff(0.6f))),
            cost(single(trace2, cutoff(0.4f))), 100.0 * below[0] / std::max<size_t>(1, surface_pixels),
            100.0 * below[1] / std::max<size_t>(1, surface_pixels));
      }
    }
    // B and C, the module's passes (src/reflections.hpp; the rates and the history's length its Settings), each from a
    // cleared buffer: 256 frames summed, then the noise of the 32 after, then the cost. "Reflections at budget" chose
    // rate_h (the Settings' defaults) among six (docs/plan.md); every pixel every frame, its bound, stays beside it.
    std::string reflect_error;
    const bool reflect_made = ff7rt::reflections::Initialize(gpu.device, width, height, &reflect_error);
    check(reflect_made, "our reflections' passes not made: " + reflect_error);
    if (reflect_made) {
      ID3D12Resource* reflect_buffer = ff7rt::reflections::Buffer();
      const size_t reflect_bytes = static_cast<size_t>(reflect_buffer->GetDesc().Width);
      ID3D12Resource* reflect_zeros = gpu.Upload(std::vector<uint8_t>(reflect_bytes, 0));
      const auto clear_reflections = [&]() {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(reflect_buffer, 0, reflect_zeros, 0, reflect_bytes);
        });
      };
      struct Variant {
        const char* name;
        ff7rt::reflections::Settings settings;
        const char* what;
      };
      // The game's settings (the defaults: characters and props in the first hit, the sky left to the composite, the
      // filter), and as the references see the scene (the environment alone, our sky in R) for the accuracy runs.
      const ff7rt::reflections::Settings game_settings;
      ff7rt::reflections::Settings as_reference = game_settings;
      as_reference.characters = false;
      as_reference.sky_to_composite = false;
      ff7rt::reflections::Settings every_frame = as_reference;
      every_frame.smooth_rate = every_frame.rough_rate = every_frame.rougher_rate = 0;
      every_frame.smooth_frames = every_frame.rough_frames = 32;
      every_frame.filter_target = 0;
      ff7rt::reflections::Settings unfiltered = as_reference;
      unfiltered.filter_target = 0;
      ff7rt::reflections::Settings rr_one_hit = ff7rt::reflections::RrForm(as_reference);
      rr_one_hit.smooth_one_hit = rr_one_hit.rough_one_hit = rr_one_hit.rougher_one_hit = true;
      // The game's form on the characters' and props' pixels (session 64's, the installed ini's RrCharacterRays=3,
      // RrCharacterReach=3): 3 rays on their metal and smooth parts, each to 100 cm, the cascades' far field past it.
      ff7rt::reflections::Settings rr_char_far = rr_one_hit;
      rr_char_far.character_rays = 3;
      rr_char_far.character_reach = 3;
      rr_char_far.glossy_form = 1;  // build 55's: the reach on their glossy and metal parts too
      // Build 56's ("Ray Reconstruction offline": the far field's cosine-wide light made the sword's glossy metal
      // matte): the glossy and metal parts' 3 rays all the way, the matte parts' to 100 cm; and every part's all the
      // way.
      ff7rt::reflections::Settings rr_char_glossy = rr_char_far;
      rr_char_glossy.glossy_form = 0;  // build 57's: offline, without motion vectors, build 56's (all the way)
      ff7rt::reflections::Settings rr_char_traced = rr_char_glossy;
      rr_char_traced.character_reach = 0;
      const Variant variants[] = {
          {"rate_all", every_frame, "every pixel every frame, two hits, 32 frames kept, no filter"},
          {"rate_h", unfiltered,
           "the game's rates: smooth every other frame; rough and rougher one in eight; two hits; 48 and 96 kept; no "
           "filter"},
          {"rate_hf", as_reference, "the same with the filter (its target 8 rays)"},
          {"rr_form", ff7rt::reflections::RrForm(as_reference),
           "the RR form: every pixel one ray every frame, no history, no filter"},
          {"rr_form1", rr_one_hit, "the RR form with one traced hit"},
          {"rr_char_far", rr_char_far,
           "the RR form with one traced hit, on the characters and props 3 rays to 100 cm, the cascades past it"},
          {"rr_char_glossy", rr_char_glossy,
           "the RR form with one traced hit, on the characters' and props' glossy parts 3 rays all the way, the rest "
           "to 100 cm"},
          {"rr_char_traced", rr_char_traced,
           "the RR form with one traced hit, on the characters and props every ray all the way"},
      };
      std::vector<float> unfiltered_last;  // rate_h's frame after its 256: the filter's bias at rest is measured on it
      std::vector<float> converged;  // every pixel every frame over 256 frames: what the motion check measures against
      ff7rt::probes::SetBounceCache(bounce_cache, true);
      for (const Variant& variant : variants) {
        clear_reflections();
        const Frame variant_frame = at_rate(variant.settings);
        // The bounce cache warm before the RR form's runs (no history of their own to disturb).
        const bool warm = bounce_cache && variant.settings.hit_distance;
        if (warm) run_frames(variant_frame, 64, 13000 - 64, nullptr);
        std::vector<float> sums = run_frames(variant_frame, 256, 13000, nullptr);
        write_ours(variant.name, sums);
        // The frame after the 256 alone: the histories of the variants without and with the filter are the same (the
        // filter never feeds back), so their outputs differ by the filter alone.
        std::vector<std::vector<float>> after;
        run_frames(variant_frame, 1, 13256, &after);
        if (std::string(variant.name) == "rate_h") unfiltered_last = after[0];
        if (std::string(variant.name) == "rate_hf" && !unfiltered_last.empty() && !factor.empty()) {
          // "Reflections in motion", check 2: the filter's bias at rest, per 64 px tile the mean shown R with the
          // filter over without minus 1 on the frame after the 256, by class.
          constexpr uint32_t kTileRef = 64 / kStep;
          const uint32_t tiles_x = (ref_w + kTileRef - 1) / kTileRef, tiles_y = (ref_h + kTileRef - 1) / kTileRef;
          std::vector<double> with[3], without[3];
          for (int c = 0; c < 3; ++c) with[c].assign(size_t{tiles_x} * tiles_y, 0.0), without[c] = with[c];
          for (uint32_t j = 0; j < ref_h; ++j)
            for (uint32_t i = 0; i < ref_w; ++i) {
              const size_t r = size_t{j} * ref_w + i, t = size_t{j / kTileRef} * tiles_x + i / kTileRef;
              if (!fits[ref_pixel(i, j)]) continue;
              const float roughness = factor[r * 4 + 3];
              const int c = roughness < 0.4f ? 0 : roughness < 0.6f ? 1 : 2;
              const float* a = after[0].data() + ref_pixel(i, j) * 4;
              const float* b = unfiltered_last.data() + ref_pixel(i, j) * 4;
              with[c][t] += Luminance(shown(a, r, 0), shown(a, r, 1), shown(a, r, 2));
              without[c][t] += Luminance(shown(b, r, 0), shown(b, r, 1), shown(b, r, 2));
            }
          std::printf(
              "  the filter's bias at rest (the frame after 256), each 64 px tile's mean with it over without "
              "minus 1 at the 10th, 50th, 90th percentiles:");
          const char* names[3] = {"below 0.4", "0.4-0.6", "above 0.6"};
          for (int c = 0; c < 3; ++c) {
            std::vector<double> v;
            for (size_t t = 0; t < with[c].size(); ++t)
              if (without[c][t] > 0) v.push_back(with[c][t] / without[c][t] - 1);
            std::printf(" %s %+.3f %+.3f %+.3f (%zu tiles);", names[c], Percentile(v, 0.1), Percentile(v, 0.5),
                        Percentile(v, 0.9), v.size());
          }
          std::printf("\n");
        }
        if (converged.empty()) converged = std::move(sums);
        std::vector<std::vector<float>> frames;
        if (warm) run_frames(variant_frame, 64, 14000 - 64, nullptr);
        run_frames(variant_frame, 32, 14000, &frames);
        noise(variant.name, variant.what, frames);
        independence(variant.what, frames);
        if (!gbv) std::printf("  %s: %.3f ms a frame (the rays and the sums)\n", variant.what, cost(variant_frame));
      }
      // "Reflections in motion", A: what motion leaves a pixel. From a cleared history (the first frame every pixel
      // traces), K frames at the game's rates; each pixel's R then against the converged R (every pixel every frame
      // over 256 frames), as the composite would show them (R x the specular factor, pre-exposed), its luminance's
      // difference over the larger of the converged one and a tenth of its 64 px tile's mean, at the reference's pixels
      // the tests' scene holds, by class; and its grain alone: the same K frames again with other random numbers (frame
      // numbers 10,000 on: the rates' turns alike), the two runs' difference over root 2 (the filter's blur, the same
      // in both, drops out). K = 1 is a moving character's every frame (its history never kept), K = 4 a running
      // camera's history on glossy wood.
      const auto motion_error = [&](uint32_t k, const std::vector<float>& sums, const std::vector<float>& again) {
        if (sums.empty() || converged.empty() || factor.empty()) return;
        constexpr uint32_t kTileRef = 64 / kStep;
        const uint32_t tiles_x = (ref_w + kTileRef - 1) / kTileRef, tiles_y = (ref_h + kTileRef - 1) / kTileRef;
        std::vector<double> tile(size_t{tiles_x} * tiles_y, 0.0);
        std::vector<uint32_t> tile_n(tile.size(), 0);
        const auto lum = [&](const std::vector<float>& v, uint32_t i, uint32_t j) {
          const size_t r = size_t{j} * ref_w + i;
          const float* s = v.data() + ref_pixel(i, j) * 4;
          return Luminance(shown(s, r, 0), shown(s, r, 1), shown(s, r, 2));
        };
        for (uint32_t j = 0; j < ref_h; ++j)
          for (uint32_t i = 0; i < ref_w; ++i) {
            if (!fits[ref_pixel(i, j)]) continue;
            tile[size_t{j / kTileRef} * tiles_x + i / kTileRef] += lum(converged, i, j);
            ++tile_n[size_t{j / kTileRef} * tiles_x + i / kTileRef];
          }
        std::vector<double> classes[4], grain[4];  // below 0.4, 0.4-0.6, above 0.6, all
        for (uint32_t j = 0; j < ref_h; ++j)
          for (uint32_t i = 0; i < ref_w; ++i) {
            const size_t r = size_t{j} * ref_w + i, t = size_t{j / kTileRef} * tiles_x + i / kTileRef;
            const double tile_mean = tile[t] / std::max(1u, tile_n[t]), want = lum(converged, i, j);
            if (!fits[ref_pixel(i, j)] || !(tile_mean > 0)) continue;
            const double floor = std::max(want, 0.1 * tile_mean), a = lum(sums, i, j);
            const double e = std::fabs(a - want) / floor, g = std::fabs(a - lum(again, i, j)) / std::sqrt(2.0) / floor;
            const float roughness = factor[r * 4 + 3];
            const int c = roughness < 0.4f ? 0 : roughness < 0.6f ? 1 : 2;
            classes[c].push_back(e);
            classes[3].push_back(e);
            grain[c].push_back(g);
            grain[3].push_back(g);
          }
        std::printf(
            "  in motion, %u frame%s from a cleared history, each pixel's error against the converged R | its "
            "grain, at the median and 90th percentile: below 0.4 %.3f %.3f | %.3f %.3f, 0.4-0.6 %.3f %.3f | "
            "%.3f %.3f, above 0.6 %.3f %.3f | %.3f %.3f, all %.3f %.3f | %.3f %.3f\n",
            k, k == 1 ? "" : "s", Percentile(classes[0], 0.5), Percentile(classes[0], 0.9), Percentile(grain[0], 0.5),
            Percentile(grain[0], 0.9), Percentile(classes[1], 0.5), Percentile(classes[1], 0.9),
            Percentile(grain[1], 0.5), Percentile(grain[1], 0.9), Percentile(classes[2], 0.5),
            Percentile(classes[2], 0.9), Percentile(grain[2], 0.5), Percentile(grain[2], 0.9),
            Percentile(classes[3], 0.5), Percentile(classes[3], 0.9), Percentile(grain[3], 0.5),
            Percentile(grain[3], 0.9));
      };
      for (const uint32_t target : {0u, 8u, 16u}) {
        ff7rt::reflections::Settings motion = as_reference;
        motion.filter_target = target;
        std::printf("  the filter's target %u rays%s:\n", target, target == 0 ? " (no filter)" : "");
        for (const uint32_t k : {1u, 2u, 4u, 8u}) {
          const Frame motion_frame = at_rate(motion);
          std::vector<std::vector<float>> last[2];
          for (int run = 0; run < 2; ++run) {
            const uint32_t first = 17000 + run * 10000;
            clear_reflections();
            if (k > 1) run_frames(motion_frame, k - 1, first, nullptr);
            run_frames(motion_frame, 1, first + k - 1, &last[run]);
          }
          motion_error(k, last[0][0], last[1][0]);
        }
      }
      // The sums alone: what the passes cost but the history's move, the list and the rays.
      const Frame sums_alone = [&](ID3D12GraphicsCommandList* list, ff7rt::gi::LightInputs& li) {
        ff7rt::reflections::RecordResolveTests(list, li, game_settings, screen_out->GetGPUVirtualAddress());
      };
      if (!gbv)
        std::printf("  the sums alone (no history moved, no list, no rays): %.3f ms a frame\n", cost(sums_alone));

      // "Reflections, the game form", check 2: the game form (RecordResolve: the game's SSR as captured copied into the
      // output, ours over it, copied back into an R16G16B16A16 texture in the state the composite reads it in) against
      // the tests' form on the same frame, 31 frames from a cleared buffer before it in each: R within half rounding
      // wherever the tests' form has weight, our marker there, and every pixel without it the game's SSR bit for bit.
      check(ssr_capture.size() >= pixels * 8, "no SSR texture in the composite's dump: the game form's check");
      if (ssr_capture.size() >= pixels * 8) {
        D3D12_HEAP_PROPERTIES heap = {};
        heap.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC td = {};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = width;
        td.Height = height;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        ID3D12Resource* texture = nullptr;
        check(SUCCEEDED(gpu.device->CreateCommittedResource(
                  &heap, D3D12_HEAP_FLAG_NONE, &td, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&texture))),
              "the game form's texture not made");
        const uint32_t row_pitch = (width * 8 + 255) & ~255u;
        std::vector<uint8_t> rows(size_t{row_pitch} * height, 0);
        for (uint32_t y = 0; y < height; ++y)
          memcpy(rows.data() + size_t{y} * row_pitch, ssr_capture.data() + size_t{y} * width * 8, size_t{width} * 8);
        ID3D12Resource* staging = gpu.Upload(rows);
        ID3D12Resource* read_rows = gpu.Uav(rows.size());
        const auto footprint = [&](ID3D12Resource* buffer) {
          D3D12_TEXTURE_COPY_LOCATION l = {};
          l.pResource = buffer;
          l.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
          l.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, row_pitch};
          return l;
        };
        D3D12_TEXTURE_COPY_LOCATION subresource = {};
        subresource.pResource = texture;
        subresource.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        if (texture != nullptr)
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            const D3D12_TEXTURE_COPY_LOCATION from = footprint(staging);
            list->CopyTextureRegion(&subresource, 0, 0, 0, &from, nullptr);
            ff7rt::compute::Transition(list, texture, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
          });
        const Frame tests_frame = at_rate(game_settings);
        clear_reflections();
        run_frames(tests_frame, 31, 16000, nullptr);
        std::vector<std::vector<float>> last;
        run_frames(tests_frame, 1, 16031, &last);  // its Out alone
        clear_reflections();
        run_frames(tests_frame, 31, 16000, nullptr);
        std::string why = "no texture";
        bool resolved = false;
        if (texture != nullptr)
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            ff7rt::gi::LightInputs li = in;
            li.frame = 16031;
            ff7rt::reflections::RecordRays(list, li, game_settings);
            resolved = ff7rt::reflections::RecordResolve(list, li, game_settings, texture,
                                                         D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, &why);
            ff7rt::probes::RecordEnd(list);
            ff7rt::compute::Transition(list, texture, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
            const D3D12_TEXTURE_COPY_LOCATION to = footprint(read_rows);
            list->CopyTextureRegion(&to, 0, 0, 0, &subresource, nullptr);
          });
        check(resolved, "the game form not recorded: " + why);
        const std::vector<uint16_t> game = gpu.ReadArray<uint16_t>(read_rows, rows.size() / 2);
        // The motion vectors' path ("Reflections in motion", C), for the debug layer and GPU-based validation only: a
        // frame with G-buffer A's descriptor bound as the motion vectors (its values taken as motion: nothing is
        // measured).
        if (texture != nullptr)
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::compute::Transition(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                       D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            ff7rt::gi::LightInputs li = in;
            li.frame = 16032;
            li.velocity = scene.Slot(1);
            ff7rt::reflections::Settings moving = game_settings;
            moving.velocity = true;
            std::string unused;
            ff7rt::reflections::RecordRays(list, li, moving);
            ff7rt::reflections::RecordResolve(list, li, moving, texture, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                                              &unused);
            ff7rt::probes::RecordEnd(list);
            ff7rt::compute::Transition(list, texture, D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE,
                                       D3D12_RESOURCE_STATE_COPY_SOURCE);
          });
        const auto half = [](uint16_t h) {
          const uint32_t sign = (h & 0x8000u) << 16, e = (h >> 10) & 0x1Fu, m = h & 0x3FFu;
          uint32_t bits = 0;
          if (e == 0) {
            float f = static_cast<float>(m) / 1024.0f / 16384.0f;  // subnormal: m x 2^-24
            memcpy(&bits, &f, 4);
            bits |= sign;
          } else {
            bits = sign | ((e == 31 ? 255u : e + 112u) << 23) | (m << 13);
          }
          float f = 0;
          memcpy(&f, &bits, 4);
          return f;
        };
        size_t ours = 0, weighted = 0, unmarked = 0, kept = 0, changed = 0, far_off = 0, capture_marked = 0;
        double worst = 0;
        for (uint32_t y = 0; y < height && resolved && !last.empty(); ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t p = size_t{y} * width + x;
            const uint16_t* g = game.data() + (size_t{y} * row_pitch) / 2 + size_t{x} * 4;
            const uint16_t* c = reinterpret_cast<const uint16_t*>(ssr_capture.data()) + p * 4;
            capture_marked += half(c[3]) > 1.5f;
            const bool marked = half(g[3]) > 1.5f && half(g[3]) <= 3.0f;  // 2 + the sky's share
            ours += marked;
            const float* t = last[0].data() + p * 4;
            if (t[3] > 0) {
              ++weighted;
              if (!marked) {
                ++unmarked;
                continue;
              }
              for (int k = 0; k < 3; ++k) {
                const double want = static_cast<double>(t[k]) / t[3] * in.pre_exposure, got = half(g[k]);
                const double off = std::fabs(got - want) / std::max(std::fabs(want), 1e-3);
                worst = std::max(worst, off);
                if (off > 1.0 / 1024 && ++far_off <= 4)  // a half's rounding is at most 1 / 2048 of the value
                  std::printf(
                      "    at %u,%u channel %d: the tests' form %.6g (R w %.6g, w %.6g, pre-exposure %.6g), "
                      "the game form %.6g (alpha %.3f)\n",
                      x, y, k, want, t[k], t[3], in.pre_exposure, got, half(g[3]));
              }
            } else if (!marked) {
              const bool same = memcmp(g, c, 8) == 0;
              kept += same;
              changed += !same;
            }
          }
        std::printf(
            "  the game form (32nd frame, into the game's SSR as captured): our marker on %zu texels, the "
            "tests' form has weight on %zu (of them unmarked %zu; R beyond half rounding on %zu channels, the "
            "largest relative difference %.5f); without our marker %zu kept the game's SSR bit for bit, %zu "
            "changed; the capture's own alpha above 1.5 on %zu\n",
            ours, weighted, unmarked, far_off, worst, kept, changed, capture_marked);
        check(resolved && weighted > pixels / 2 && unmarked == 0 && far_off == 0 && changed == 0 && capture_marked == 0,
              "the game form's output is not the tests' R with our marker over the game's SSR");
        // Its cost: a frame of the game form (the rays, the copies and the sums), against the tests' form's above.
        if (!gbv && texture != nullptr) {
          const Frame game_frame = [&](ID3D12GraphicsCommandList* list, ff7rt::gi::LightInputs& li) {
            std::string unused;
            ff7rt::reflections::RecordRays(list, li, game_settings);
            ff7rt::reflections::RecordResolve(list, li, game_settings, texture,
                                              D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE, &unused);
          };
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::compute::Transition(list, texture, D3D12_RESOURCE_STATE_COPY_SOURCE,
                                       D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE);
          });
          // At rest: 256 frames first, so every history holds its full count of rays and the filter has nothing to do;
          // then in motion's worst, a frame with no history (the first, or after a cut: every surface pixel traces and
          // every one is filtered).
          clear_reflections();
          run_frames(at_rate(game_settings), 256, 18000, nullptr);
          std::printf(
              "  the game form at rest: %.3f ms a frame (the rays, the game's SSR copied in and out, the sums, "
              "the filter idle)\n",
              cost(game_frame));
          ff7rt::reflections::Settings fresh = game_settings;
          fresh.fresh = true;
          std::printf("  a frame without history (every pixel traces, every pixel filtered): %.3f ms\n",
                      cost(at_rate(fresh)));
        }
        for (ID3D12Resource* r : {texture, staging, read_rows})
          if (r != nullptr) r->Release();
      }
      reflect_zeros->Release();
      ff7rt::reflections::Shutdown();
    }
    stamps->Release();
    queries->Release();
    for (ID3D12PipelineState* p : {trace1, trace2, along})
      if (p != nullptr) p->Release();
  }
  // Build 37's emissive learning (src/addon_passes.cpp, AtAoReader): the pre-lamp SceneColor `bin` (R16G16B16A16_FLOAT,
  // as the game's at its first light draw) through screen::Pass::RecordEmissive and the sections' finalize, 16 frames
  // (the 4 x 4 grid's every cell), into the scene's section table, which our reflections' hits read; with `queries`,
  // each RecordEmissive's time into `ms`. False when the SceneColor is too small.
  const auto learn_emissive = [&](const std::string& bin, ID3D12QueryHeap* queries, ID3D12Resource* stamps,
                                  UINT64 ticks, std::vector<double>* ms) {
    return LearnEmissive(gpu, scene, check, in, width, height, bin, queries, stamps, ticks, ms);
  };
  if (!rr_frames.empty()) {
    std::string reflect_error;
    if (!ff7rt::reflections::Initialize(gpu.device, width, height, &reflect_error)) {
      std::printf("our reflections: %s\n", reflect_error.c_str());
      {
        *exit_code = 2;
        return true;
      }
    }
    if (!emissive_bin.empty() && !learn_emissive(emissive_bin, nullptr, nullptr, 1, nullptr)) {
      std::printf("the emissive learning: %s is no 1920x1080 R16G16B16A16 SceneColor\n", emissive_bin.c_str());
      {
        *exit_code = 2;
        return true;
      }
    }
    ff7rt::test::DispatchHarness& composite = scene.composite;
    const uint32_t b_id = composite.TextureAt(0, 14);   // EnvironmentIrradianceBTexture, t14
    const uint32_t ssr_id = composite.TextureAt(0, 9);  // ScreenSpaceReflectionsTexture, t9
    ID3D12Resource* const ssr = composite.InputResource(ssr_id);
    size_t b_uav = sample.uav_count();  // SampleGI's B, which our pixel light writes through its descriptor
    for (size_t u = 0; u < sample.uav_count(); ++u)
      if (sample.UavParam(u) == pu && sample.UavSlot(u) == su) b_uav = u;
    const std::vector<uint8_t> code = composite.shader();
    std::vector<uint8_t> clone, game_out;
    std::string why;
    const bool patched =
        ff7rt::composite::Patch(scene.dxc, code.data(), code.size(), ff7rt::composite::Mode::kOurs, &clone, &why, true);
    const bool ran = patched && composite.Run(code, &game_out, &error);
    const std::vector<uint8_t> upscaler = rr_upscaler.empty() ? game_out : ff7rt::test::ReadFile(rr_upscaler);
    if (b_id == 0 || ssr == nullptr || b_uav == sample.uav_count() || !ran || game_out.size() != pixels * 8 ||
        upscaler.size() != pixels * 8) {
      std::printf(
          "RR frames: B %u, SSR %u, SampleGI's B %s, the clone %s (%s), the composite %s, the upscaler's input "
          "%zu bytes\n",
          b_id, ssr_id, b_uav == sample.uav_count() ? "missing" : "found", patched ? "made" : "refused", why.c_str(),
          ran ? "ran" : error.c_str(), upscaler.size());
      {
        *exit_code = 2;
        return true;
      }
    }
    std::filesystem::create_directories(rr_frames);
    {
      std::vector<uint8_t> people(pixels, 0);
      for (size_t p = 0; p < pixels && !facing.empty(); ++p) people[p] = facing[p * 3 + 1] > 1.5f ? 1 : 0;
      std::ofstream(rr_frames + "/characters.bin", std::ios::binary)
          .write(reinterpret_cast<const char*>(people.data()), static_cast<std::streamsize>(people.size()));
    }
    // The installed settings (the add-on's defaults; docs/state.md): one traced hit with the bounce cache, the
    // characters' 3 rays to 100 cm with two hits and the props as the environment, the floor, and DetailBits(true)
    // (src/addon_passes.cpp): both passes' contact, the characters' far field's 12 lookups, 2 detail rays, 0.95.
    constexpr uint32_t kDetails = (3u << 26) | (3u << 22) | (2u << 2) | (242u << 8);
    ff7rt::reflections::Settings reflect = ff7rt::reflections::RrForm(ff7rt::reflections::Settings{});
    reflect.smooth_one_hit = reflect.rough_one_hit = reflect.rougher_one_hit = true;
    reflect.character_rays = rr_reflect_rays;
    reflect.character_reach = rr_reflect_reach;
    reflect.glossy_form = rr_glossy_form;
    reflect.held = ctx.pt_frames;                       // as the add-on resolves path tracing's samples (AtComposite)
    reflect.held_test = (ctx.pt_test_bits >> 12) & 7u;  // --pt-test-bits 4096, 8192, 16384: the hold's tests
    ff7rt::reflections::LightSums light;                // the hold's light over the frames kept
    constexpr uint32_t kWarm = 64;
    std::vector<ID3D12Resource*> fake_velocity;  // one a schedule's entry
    for (const auto& [px, frames] : rr_fake_motion) {
      // The game's encoding (reflections.hlsl, Velocity): (texel - 32768 / 65535) x 4.00018 clip-space units; to the
      // right is +x in clip space, the last frame's position less the motion, so the surface came from the left.
      const double clip = 2.0 * px / width;
      const uint16_t x = static_cast<uint16_t>(std::lround((32768.0 / 65535.0 + clip / 4.00018310546875) * 65535.0));
      const uint16_t y = 32768;
      std::vector<uint8_t> texels(pixels * 4);
      for (size_t p = 0; p < pixels; ++p) {
        memcpy(texels.data() + p * 4, &x, 2);
        memcpy(texels.data() + p * 4 + 2, &y, 2);
      }
      fake_velocity.push_back(ff7rt::test::PixelTexture(gpu, texels, width, height, DXGI_FORMAT_R16G16_UNORM));
      reflect.velocity = true;
    }
    // The schedule's entry for frame f (the warming's and past its end: the last).
    const auto motion_at = [&](uint32_t f) {
      size_t at = rr_fake_motion.size() - 1;
      if (f >= kWarm)
        for (size_t e = 0, n = f - kWarm; e < rr_fake_motion.size(); n -= rr_fake_motion[e++].second)
          if (n < rr_fake_motion[e].second) {
            at = e;
            break;
          }
      return at;
    };
    ID3D12Resource* emissive_uav = nullptr;
    if (ctx.pt_frames && !emissive_bin.empty()) {
      const std::vector<uint8_t> em_raw = ff7rt::test::ReadFile(emissive_bin);
      if (em_raw.size() >= pixels * 8) {
        D3D12_RESOURCE_DESC td = {};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = width;
        td.Height = height;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        D3D12_HEAP_PROPERTIES hp = {};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        if (SUCCEEDED(gpu.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &td,
                                                          D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                          IID_PPV_ARGS(&emissive_uav)))) {
          const uint32_t row_pitch =
              (width * 8 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
          std::vector<uint8_t> pitched(size_t{row_pitch} * height, 0);
          for (uint32_t y = 0; y < height; ++y)
            memcpy(pitched.data() + size_t{y} * row_pitch, em_raw.data() + size_t{y} * width * 8, size_t{width} * 8);
          ID3D12Resource* up = gpu.Upload(pitched);
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            D3D12_TEXTURE_COPY_LOCATION src = {}, dst = {};
            src.pResource = up;
            src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            src.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, row_pitch};
            dst.pResource = emissive_uav;
            dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            ff7rt::compute::Transition(list, emissive_uav, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          });
          up->Release();
          scene.SetEmissiveUav(emissive_uav);
        }
      }
    }
    ff7rt::probes::SetBounceCache(true, true);
    std::vector<float> watch_peak, watch_last;  // --bounce-watch: each slot's brightest light since the cut, its last
    const auto learned = [&]() {
      if (!ctx.rr_glow_learning || ctx.glow_learning == nullptr) return;
      const auto& st = ctx.glow_learning->lights.seen_stats();
      const std::vector<float>& scale = ctx.glow_learning->lights.given_scale();
      size_t low = 0, floor = 0;
      float least = 1;
      for (float s : scale) {
        low += s < 0.1f;
        floor += s <= 1.0f / 255;
        least = std::min(least, s);
      }
      std::printf(
          "glow learning: %llu records, %u lights counted; %zu factors, %zu under 0.1, %zu at the floor, "
          "least %.4g\n",
          static_cast<unsigned long long>(st.records), st.lights, scale.size(), low, floor, least);
    };
    double change = 0;  // the clone's output less the game's, luminance a pixel, summed over the frames written
    for (uint32_t f = 0; f < kWarm + rr_frame_count; ++f) {
      const uint32_t view_frame = (30000 + f) & 0xFFFFu;
      ff7rt::gi::LightInputs pixel_in = game_in;
      pixel_in.frame = view_frame;
      // A cut on demand (--rr-cut-at n) counts its frames from the written frame n, as the add-on's since_cut does.
      const uint32_t since_cut = ctx.rr_cut_at != 0xFFFFFFFFu && f >= kWarm + ctx.rr_cut_at
                                     ? std::min<uint32_t>(f - kWarm - ctx.rr_cut_at, 255u)
                                     : ctx.pt_since_cut;
      std::vector<uint8_t> ignored;
      if (!sample.Run(sample.shader(), &ignored, &error, [&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            if (ctx.rr_glow_learning && ctx.glow_learning != nullptr) ctx.glow_learning->Before(list);
            ff7rt::probes::RecordBounceCache(list, pixel_in,
                                             f == 0 || (ctx.rr_cut_cache && f >= kWarm && f - kWarm == ctx.rr_cut_at));
            if (ctx.pt_frames) {
              const bool recorded = ff7rt::probes::RecordPathIndirect(
                  list, pixel_in, 1, ff7rt::reflections::Buffer()->GetGPUVirtualAddress(), !ctx.rr_no_floor, true,
                  !emissive_bin.empty(), 0, true, 2, ctx.pt_test_bits, since_cut);
              if (recorded && ctx.rr_glow_learning && ctx.glow_learning != nullptr)
                ctx.glow_learning->After(list, pixel_in.frame);
            } else {
              ff7rt::probes::RecordPixelLight(list, pixel_in, 1, 1, 0, 3, 3, true, kDetails, nullptr, nullptr, 2, true);
            }
            ff7rt::probes::RecordFloor(list, pixel_in, f == 0);
            ff7rt::probes::RecordEnd(list);
          })) {
        std::printf("SampleGI and our pixel light: %s\n", error.c_str());
        if (emissive_uav != nullptr) emissive_uav->Release();
        for (ID3D12Resource* v : fake_velocity) v->Release();
        ff7rt::reflections::Shutdown();
        *exit_code = 1;
        return true;
      }
      ff7rt::gi::LightInputs li = in;
      li.frame = view_frame;
      li.b = {};  // the reflections' passes write no B
      if (!fake_velocity.empty()) {
        scene.SetVelocity(fake_velocity[motion_at(f)]);
        li.velocity = scene.Slot(3);
      }
      reflect.fresh = f == 0 || (f >= kWarm && f - kWarm == ctx.rr_cut_at);
      bool resolved = false;
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        ff7rt::probes::RecordBegin(list);
        list->SetDescriptorHeaps(1, &scene.heap);
        if (!ctx.pt_frames) ff7rt::reflections::RecordRays(list, li, reflect);
        resolved = ff7rt::reflections::RecordResolve(list, li, reflect, ssr,
                                                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, &why);
        if (ctx.pt_frames && emissive_uav != nullptr) {
          ff7rt::gi::LightInputs ein_b = li;
          ein_b.depth = scene.Slot(0);
          ein_b.gbuffer_a = scene.Slot(1);
          ein_b.gbuffer_b = scene.Slot(2);
          ein_b.b = scene.Slot(4);
          ff7rt::probes::RecordBounceEmissive(list, ein_b);
        }
        ff7rt::probes::RecordEnd(list);
      });
      if (!resolved) {
        std::printf("our reflections' resolve: %s\n", why.c_str());
        if (emissive_uav != nullptr) emissive_uav->Release();
        for (ID3D12Resource* v : fake_velocity) v->Release();
        ff7rt::reflections::Shutdown();
        *exit_code = 1;
        return true;
      }
      if (ctx.rr_glow_learning && ctx.glow_learning != nullptr) ctx.glow_learning->Learn();
      if (f + 1 == kWarm || f + 1 == kWarm + rr_frame_count) learned();
      if (f < kWarm) continue;
      if (ctx.bounce_watch && ff7rt::probes::StateBuffer() != nullptr) {
        // The live cells' light (keys, then light as half4: rgb and its samples), as probes_pixel_test's reads.
        const uint64_t slots = ff7rt::probes::kBounceSlots;
        const uint64_t keys_at = uint64_t{ff7rt::probes::kProbes} * ff7rt::probes::kStateBytes;
        const uint64_t light_at = keys_at + slots * (4 + 4 + 16);
        ID3D12Resource* copy = gpu.Uav(slots * (4 + 8));
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(copy, 0, ff7rt::probes::StateBuffer(), keys_at, slots * 4);
          list->CopyBufferRegion(copy, slots * 4, ff7rt::probes::StateBuffer(), light_at, slots * 8);
        });
        const std::vector<uint32_t> words = gpu.ReadArray<uint32_t>(copy, slots * 3);
        copy->Release();
        if (watch_peak.empty()) watch_peak.assign(slots, 0.0f), watch_last.assign(slots, 0.0f);
        if (ctx.rr_cut_at != 0xFFFFFFFFu && f - kWarm == ctx.rr_cut_at)
          std::fill(watch_peak.begin(), watch_peak.end(), 0.0f);
        std::vector<float> lum;
        float most = 0;
        uint32_t most_slot = 0;
        for (uint64_t s = 0; s < slots; ++s) {
          const uint32_t x = words[slots + s * 2], y = words[slots + s * 2 + 1];
          if (words[s] == 0 || !(ff7rt::test::HalfToFloat(static_cast<uint16_t>(y >> 16)) > 0)) continue;
          const float l = 0.2126f * ff7rt::test::HalfToFloat(static_cast<uint16_t>(x & 0xFFFFu)) +
                          0.7152f * ff7rt::test::HalfToFloat(static_cast<uint16_t>(x >> 16)) +
                          0.0722f * ff7rt::test::HalfToFloat(static_cast<uint16_t>(y & 0xFFFFu));
          lum.push_back(l);
          watch_peak[s] = std::max(watch_peak[s], l);
          watch_last[s] = (y >> 16) >= 0x4C00u ? l : -1.0f;  // (16 samples or more: half 16.0 is 0x4C00)
          if (l > most) {
            most = l;
            most_slot = static_cast<uint32_t>(s);
          }
        }
        if (!lum.empty()) {
          std::vector<float> sorted = lum;
          std::sort(sorted.begin(), sorted.end());
          const float median = sorted[sorted.size() / 2], high = sorted[sorted.size() * 999 / 1000];
          const auto past = [&](float k) {
            return std::count_if(lum.begin(), lum.end(), [&](float l) { return l > k * median; });
          };
          std::printf(
              "watch %u: %zu cells, median %.4g, 99.9th %.4g, most %.4g (slot %u), past 100x %zd, past "
              "1000x %zd\n",
              f - kWarm, lum.size(), median, high, most, most_slot, past(100.0f), past(1000.0f));
        }
        if (f + 1 == kWarm + rr_frame_count) {  // the settled cells (16 samples or more) once far past their light
          size_t settled = 0, x10 = 0, x100 = 0;
          float worst = 0;
          for (uint64_t s = 0; s < slots; ++s) {
            if (!(watch_last[s] > 0)) continue;
            ++settled;
            const float r = watch_peak[s] / watch_last[s];
            x10 += r > 10;
            x100 += r > 100;
            worst = std::max(worst, r);
          }
          std::printf("watch peaks: %zu cells settled, once past 10x their light %zu, past 100x %zu, most %.4g x\n",
                      settled, x10, x100, worst);
        }
      }
      ff7rt::reflections::MotionCounts motion;
      if (ff7rt::reflections::ReadMotion(&motion, true)) {
        light.Add(motion);
        if (!fake_velocity.empty())
          std::printf("RR frame %u: %s\n", f - kWarm, ff7rt::reflections::DescribeMotion(motion).c_str());
      }
      std::vector<uint8_t> ours;
      const std::vector<uint8_t> b_texels = sample.UavTexels(b_uav);
      if (ctx.rr_dump_b) {
        char b_name[32];
        snprintf(b_name, sizeof(b_name), "/b_%03u.bin", f - kWarm);
        std::ofstream(rr_frames + b_name, std::ios::binary)
            .write(reinterpret_cast<const char*>(b_texels.data()), static_cast<std::streamsize>(b_texels.size()));
      }
      if (!composite.SetTexture(b_id, b_texels, &error) || !composite.Run(clone, &ours, &error)) {
        std::printf("the composite's clone: %s\n", error.c_str());
        if (emissive_uav != nullptr) emissive_uav->Release();
        for (ID3D12Resource* v : fake_velocity) v->Release();
        ff7rt::reflections::Shutdown();
        *exit_code = 1;
        return true;
      }
      std::vector<uint8_t> color(pixels * 8);
      for (size_t t = 0; t < pixels; ++t) {
        float delta[3];
        for (int c = 0; c < 4; ++c) {
          const auto at = [&](const std::vector<uint8_t>& v) {
            uint16_t h;
            memcpy(&h, v.data() + t * 8 + c * 2, 2);
            return ff7rt::test::HalfToFloat(h);
          };
          float v = at(upscaler);
          if (c < 3) {
            delta[c] = at(ours) - at(game_out);
            v = std::max(0.0f, v + delta[c]);
          }
          const uint16_t h = ff7rt::test::FloatToHalf(v);
          memcpy(color.data() + t * 8 + c * 2, &h, 2);
        }
        change += Luminance(delta[0], delta[1], delta[2]);
      }
      uint64_t stamp = 0;
      ID3D12Resource* const hit = ff7rt::reflections::HitDistance(&stamp);
      const std::vector<uint8_t> hits =
          hit != nullptr ? ff7rt::test::ReadTexture(gpu, hit, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, 4)
                         : std::vector<uint8_t>(pixels * 4, 0);
      char name[32];
      snprintf(name, sizeof(name), "/color_%03u.bin", f - kWarm);
      std::ofstream(rr_frames + name, std::ios::binary)
          .write(reinterpret_cast<const char*>(color.data()), static_cast<std::streamsize>(color.size()));
      snprintf(name, sizeof(name), "/hit_%03u.bin", f - kWarm);
      std::ofstream(rr_frames + name, std::ios::binary)
          .write(reinterpret_cast<const char*>(hits.data()), static_cast<std::streamsize>(hits.size()));
    }
    std::printf(
        "RR frames (%s): %u written to %s (after %u warming; %s; the clone's output less the game's "
        "composite's %.4g a pixel's luminance, pre-exposed)\n",
        ctx.pt_frames ? "PathTraced" : "Hybrid", rr_frame_count, rr_frames.c_str(), kWarm,
        emissive_bin.empty() ? "no emissive learning" : "the emissive sections learned",
        change / std::max<double>(1.0, static_cast<double>(pixels) * rr_frame_count));
    {
      // The resolve's GPU time (timestamps, the median of 8 means of 16 back to back after a first round): with path
      // tracing, with the hold on the characters' glossy parts and without it, in turn within each round (the GPU's
      // clock state moves either by more than the hold costs from one run to the next), on the last frame's samples
      // and motion. (A frame's own time in the loop above is no measure: the GPU idles while its files are written.)
      ID3D12QueryHeap* queries = nullptr;
      const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 64, 0};
      gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
      ID3D12Resource* stamps = gpu.Uav(64 * sizeof(uint64_t));
      UINT64 ticks = 1;
      gpu.queue()->GetTimestampFrequency(&ticks);
      ff7rt::gi::LightInputs li = in;
      li.b = {};
      if (!fake_velocity.empty()) li.velocity = scene.Slot(3);
      reflect.fresh = false;
      const bool held = reflect.held;
      std::vector<double> means[2];  // [0] as set, [1] without the hold
      for (uint32_t round = 0; round < 9; ++round) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          for (uint32_t f = 0; f < 32; ++f) {
            li.frame = (30000 + kWarm + rr_frame_count + round * 32 + f) & 0xFFFFu;
            reflect.held = held && f < 16;
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2);
            ff7rt::reflections::RecordResolve(list, li, reflect, ssr, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                              &why);
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2 + 1);
          }
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 64, stamps, 0);
        });
        reflect.held = held;
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 64);
        for (uint32_t half = 0; half < 2 && round > 0; ++half) {
          double ms = 0;
          for (uint32_t f = half * 16; f < half * 16 + 16; ++f)
            ms += static_cast<double>(t[f * 2 + 1] - t[f * 2]) * 1000.0 / static_cast<double>(ticks) / 16;
          means[half].push_back(ms);
        }
      }
      if (held) std::printf("RR frames: %s\n", light.Describe().c_str());
      std::printf("RR frames: our reflections' resolve %.3f ms", Percentile(means[0], 0.5));
      if (held) std::printf(", %.3f ms without the hold on the glossy parts", Percentile(means[1], 0.5));
      std::printf(" (timestamps, the median of 8 means of 16)\n");
      stamps->Release();
      queries->Release();
    }
    if (emissive_uav != nullptr) emissive_uav->Release();
    for (ID3D12Resource* v : fake_velocity) v->Release();
    ff7rt::reflections::Shutdown();
    *exit_code = check.wrong == 0 ? 0 : 1;
    return true;
  }
  if (!sword_test.empty()) {
    // Session 64: RR reflections on characters & metallic sword (noise over 32 frames, spikes, accuracy vs baseline,
    // cost).
    std::string reflect_error;
    if (ff7rt::reflections::Initialize(gpu.device, width, height, &reflect_error)) {
      const std::vector<uint8_t> gb_b = ff7rt::test::ReadFile(argv6);
      ID3D12Resource* reflect_buffer = ff7rt::reflections::Buffer();
      const size_t reflect_bytes = static_cast<size_t>(reflect_buffer->GetDesc().Width);
      ID3D12Resource* reflect_zeros = gpu.Upload(std::vector<uint8_t>(reflect_bytes, 0));
      ID3D12QueryHeap* queries = nullptr;
      const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 32, 0};
      gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
      ID3D12Resource* stamps = gpu.Uav(32 * sizeof(uint64_t));
      UINT64 ticks = 1;
      gpu.queue()->GetTimestampFrequency(&ticks);
      struct Case {
        const char* name;
        bool chars;
        bool sky_out;
        uint32_t char_rays;
        uint32_t char_reach;
        bool one_hit = false;        // build 53's form: one traced hit (with --bounce-cache, the cache at it)
        bool glossy_traced = false;  // build 56's: the glossy and metal parts all the way (else the reach on them too)
      };
      const Case cases[] = {
          {"b33_base", true, true, 0, 0},
          {"b33_nosky", true, false, 0, 0},
          {"b33_nochar", false, false, 0, 0},
          {"c4_r0", true, true, 4, 0},
          {"c4_r100", true, true, 4, 3},
          {"c4_r200", true, true, 4, 4},
          {"c4_r400", true, true, 4, 5},
          {"c1_r100", true, true, 1, 3},
          {"c1_r200", true, true, 1, 4},
          // Today's form (session 87: "Cloud's sword seems a little matte"): one hit, 3 rays on the characters' metal
          // and smooth parts, to 100 cm with the cascades past it (the installed ini) or all the way.
          {"h1_c3_r100", true, true, 3, 3, true},
          {"h1_c3_r0", true, true, 3, 0, true},
          {"h1_c1_r0", true, true, 1, 0, true},
          // Build 56's ("Ray Reconstruction offline"): the glossy and metal parts all the way, the rest to 100 cm.
          {"h1_c3_g100", true, true, 3, 3, true, true},
      };
      std::vector<double> base_mean;
      for (const Case& c : cases) {
        ff7rt::reflections::Settings s;
        s = ff7rt::reflections::RrForm(s);
        s.characters = c.chars;
        s.sky_to_composite = c.sky_out;
        s.character_rays = c.char_rays;
        s.character_reach = c.char_reach;
        s.glossy_form = c.glossy_traced ? 2 : 1;
        if (c.one_hit) s.smooth_one_hit = s.rough_one_hit = s.rougher_one_hit = true;
        ff7rt::probes::SetBounceCache(c.one_hit && bounce_cache, true);
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(reflect_buffer, 0, reflect_zeros, 0, reflect_bytes);
        });
        if (c.one_hit && bounce_cache) {  // the cache warm, as the game's runs keep it
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            for (uint32_t f = 0; f < 64; ++f) {
              ff7rt::gi::LightInputs li = in;
              li.frame = 20000 - 64 + f;
              li.out_pitch = width;
              ff7rt::probes::RecordBounceCache(list, li);
              ff7rt::reflections::RecordRays(list, li, s);
            }
            ff7rt::probes::RecordEnd(list);
          });
        }
        constexpr uint32_t kN = 32;
        std::vector<double> sum(pixels, 0.0), sq(pixels, 0.0), mx(pixels, 0.0);
        std::vector<float> f0_rgb(pixels * 3, 0.0f), mean_rgb(pixels * 3, 0.0f);
        size_t sw_zeros = 0, sw_total = 0, sw_gt10 = 0, sw_gt50 = 0;
        for (uint32_t f = 0; f < kN; ++f) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
            ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            ff7rt::gi::LightInputs li = in;
            li.frame = 20000 + f;
            li.out_pitch = width;
            ff7rt::reflections::RecordRays(list, li, s);
            ff7rt::reflections::RecordResolveTests(list, li, s, screen_out->GetGPUVirtualAddress());
            ff7rt::probes::RecordEnd(list);
          });
          const std::vector<float> v = gpu.ReadArray<float>(screen_out, pixels * 4);
          for (size_t p = 0; p < pixels; ++p) {
            const float* t = v.data() + p * 4;
            const float r = t[3] > 0 ? t[0] / t[3] : 0.0f;
            const float g = t[3] > 0 ? t[1] / t[3] : 0.0f;
            const float b = t[3] > 0 ? t[2] / t[3] : 0.0f;
            const double y = Luminance(r, g, b);
            sum[p] += y / kN;
            sq[p] += y * y / kN;
            if (y > mx[p]) mx[p] = y;
            mean_rgb[p * 3 + 0] += r / kN;
            mean_rgb[p * 3 + 1] += g / kN;
            mean_rgb[p * 3 + 2] += b / kN;
            if (f == 0) {
              f0_rgb[p * 3 + 0] = r;
              f0_rgb[p * 3 + 1] = g;
              f0_rgb[p * 3 + 2] = b;
            }
            const bool is_char = !facing.empty() && facing[p * 3 + 1] > 1.5f;
            const float met = p * 4 + 2 < gb_b.size() ? gb_b[p * 4 + 2] / 255.0f : 0.0f;
            if (is_char && met > 0.5f) {
              ++sw_total;
              if (y <= 1e-6) ++sw_zeros;
              if (y > 10.0) ++sw_gt10;
              if (y > 50.0) ++sw_gt50;
            }
          }
        }
        if (base_mean.empty()) base_mean = sum;
        std::vector<double> sw_std, sw_mean, sw_max, ch_std, env_std, sw_ratio;
        double sw_sum_got = 0, sw_sum_base = 0;
        for (size_t p = 0; p < pixels; ++p) {
          if (!fits[p]) continue;
          const bool is_char = !facing.empty() && facing[p * 3 + 1] > 1.5f;
          const float met = p * 4 + 2 < gb_b.size() ? gb_b[p * 4 + 2] / 255.0f : 0.0f;
          const float rough = p * 4 < gb_b.size() ? gb_b[p * 4] / 255.0f : 1.0f;
          const double sword_sd = std::sqrt(std::max(0.0, sq[p] - sum[p] * sum[p]));
          const double rel = sword_sd / std::max(sum[p], 0.05);
          if (is_char && met > 0.5f) {
            sw_std.push_back(rel);
            sw_mean.push_back(sum[p]);
            sw_max.push_back(mx[p]);
            sw_sum_got += sum[p];
            sw_sum_base += base_mean[p];
            if (base_mean[p] > 0.05) sw_ratio.push_back(sum[p] / base_mean[p]);
          } else if (is_char) {
            ch_std.push_back(rel);
          } else if (rough < 0.4f) {
            env_std.push_back(rel);
          }
        }
        // Cost (median of 3 runs of 16 frames)
        std::vector<double> ms;
        for (int round = 0; round < 4; ++round) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            for (uint32_t f = 0; f < 16; ++f) {
              ff7rt::gi::LightInputs li = in;
              li.frame = 22000 + round * 16 + f;
              li.out_pitch = width;
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2);
              ff7rt::reflections::RecordRays(list, li, s);
              ff7rt::reflections::RecordResolveTests(list, li, s, screen_out->GetGPUVirtualAddress());
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2 + 1);
            }
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 32, stamps, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 32);
          double m = 0;
          for (uint32_t f = 0; f < 16; ++f) m += static_cast<double>(t[f * 2 + 1] - t[f * 2]) * 1000.0 / ticks / 16;
          if (round > 0) ms.push_back(m);
        }
        std::printf(
            "SWORD %-10s | sw_noise med=%.3f p90=%.3f | sw_mean med=%.3f sum=%.3fx | sw_max p95=%.2f max=%.1f | "
            "zeros=%.1f%% >10=%zu >50=%zu | ch_noise=%.3f env=%.3f | %.3f ms\n",
            c.name, Percentile(sw_std, 0.5), Percentile(sw_std, 0.9), Percentile(sw_mean, 0.5),
            sw_sum_got / std::max(sw_sum_base, 1e-9), Percentile(sw_max, 0.95), Percentile(sw_max, 1.0),
            100.0 * sw_zeros / std::max<size_t>(1, sw_total), sw_gt10, sw_gt50, Percentile(ch_std, 0.5),
            Percentile(env_std, 0.5), Percentile(ms, 0.5));
        if (std::string(c.name) == "b33_base" || std::string(c.name) == "c4_r100" || std::string(c.name) == "c4_r200" ||
            std::string(c.name) == "c4_r0") {
          WritePfm(sword_test + "_" + c.name + "_f0.pfm", width, height, f0_rgb);
          WritePfm(sword_test + "_" + c.name + "_mean.pfm", width, height, mean_rgb);
        }
      }
      stamps->Release();
      queries->Release();
      reflect_zeros->Release();
      ff7rt::reflections::Shutdown();
    }
    return 0;
  }
  if (!emissive_test.empty() && !emissive_bin.empty()) {
    // Build 37: verify pre-lamp SceneColor emissive learning (screen::Pass::RecordEmissive + Finalize) and sweep
    // roughness-aware emissive caps in RR reflections (noise, brightness, Cloud's sword, GPU cost).
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 32, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(32 * sizeof(uint64_t));
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    // Run 16 frames covering 100% of the 4x4 grid, and time each RecordEmissive pass.
    std::vector<double> em_ms;
    check(learn_emissive(emissive_bin, queries, stamps, ticks, &em_ms), "the emissive learning");
    // Read back SectionAlbedo and inspect learned emissive sections.
    const std::vector<uint8_t> sec_bytes =
        gpu.Read(scene.kalm.manager.section_albedo(), size_t{in.section_slots} * ff7rt::survey::kSectionBytes);
    struct EmSec {
      uint32_t slot;
      float r, g, b, w, lum;
    };
    std::vector<EmSec> glowing;
    uint32_t sampled_sections = 0;
    for (uint32_t s = 0; s < in.section_slots; ++s) {
      float em[4] = {};
      memcpy(em, sec_bytes.data() + size_t{s} * ff7rt::survey::kSectionBytes + 32, 16);
      if (em[3] > 0.0f) {
        ++sampled_sections;
        const float l = static_cast<float>(Luminance(em[0], em[1], em[2]));
        if (l > 1.0f) glowing.push_back({s, em[0], em[1], em[2], em[3], l});
      }
    }
    std::sort(glowing.begin(), glowing.end(), [](const EmSec& a, const EmSec& b) { return a.lum > b.lum; });
    std::printf("EMISSIVE_LEARN: RecordEmissive med=%.3f ms (1080p) | sections sampled=%u glowing(>1 nit)=%zu\n",
                Percentile(em_ms, 0.5), sampled_sections, glowing.size());
    for (size_t i = 0; i < std::min<size_t>(glowing.size(), 15); ++i) {
      const EmSec& e = glowing[i];
      std::printf("  slot=%4u weight=%6.0f | lum=%7.1f | rgb=(%.1f, %.1f, %.1f)\n", e.slot, e.w, e.lum, e.r, e.g, e.b);
    }
    // Sweep emissive cap values in RR reflections (default Build 36 settings: rough_one_hit=1, char_rays=4,
    // char_reach=3).
    std::string reflect_error;
    if (ff7rt::reflections::Initialize(gpu.device, width, height, &reflect_error)) {
      const std::vector<uint8_t> gb_b = ff7rt::test::ReadFile(argv6);
      ID3D12Resource* reflect_buffer = ff7rt::reflections::Buffer();
      const size_t reflect_bytes = static_cast<size_t>(reflect_buffer->GetDesc().Width);
      ID3D12Resource* reflect_zeros = gpu.Upload(std::vector<uint8_t>(reflect_bytes, 0));
      struct EmCase {
        const char* name;
        bool emissive;
        uint32_t k;
      };
      const EmCase cases[] = {
          {"no_em", false, 0},  {"em_k4", true, 4},   {"em_k8", true, 8},
          {"em_k16", true, 16}, {"em_k32", true, 32}, {"em_raw", true, 255},
      };
      double base_sm_sum = 0, base_rg_sum = 0, base_sw_sum = 0;
      for (const EmCase& c : cases) {
        ff7rt::reflections::Settings s;
        s = ff7rt::reflections::RrForm(s);
        s.characters = true;
        s.sky_to_composite = true;
        s.rough_one_hit = s.rougher_one_hit = true;
        s.character_rays = 4;
        s.character_reach = 3;
        s.glossy_form = 1;  // build 55's form, as session 70 measured it
        s.emissive = c.emissive;
        s.emissive_k = c.k;
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(reflect_buffer, 0, reflect_zeros, 0, reflect_bytes);
        });
        constexpr uint32_t kN = 32;
        std::vector<double> sum(pixels, 0.0), sq(pixels, 0.0), mx(pixels, 0.0);
        std::vector<float> f0_rgb(pixels * 3, 0.0f), mean_rgb(pixels * 3, 0.0f);
        size_t sm_gt50 = 0, rg_gt50 = 0, sw_gt50 = 0;
        for (uint32_t f = 0; f < kN; ++f) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
            ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            ff7rt::gi::LightInputs li = in;
            li.frame = 20000 + f;
            li.out_pitch = width;
            ff7rt::reflections::RecordRays(list, li, s);
            ff7rt::reflections::RecordResolveTests(list, li, s, screen_out->GetGPUVirtualAddress());
            ff7rt::probes::RecordEnd(list);
          });
          const std::vector<float> v = gpu.ReadArray<float>(screen_out, pixels * 4);
          for (size_t p = 0; p < pixels; ++p) {
            const float* t = v.data() + p * 4;
            const float r = t[3] > 0 ? t[0] / t[3] : 0.0f;
            const float g = t[3] > 0 ? t[1] / t[3] : 0.0f;
            const float b = t[3] > 0 ? t[2] / t[3] : 0.0f;
            const double y = Luminance(r, g, b);
            sum[p] += y / kN;
            sq[p] += y * y / kN;
            if (y > mx[p]) mx[p] = y;
            mean_rgb[p * 3 + 0] += r / kN;
            mean_rgb[p * 3 + 1] += g / kN;
            mean_rgb[p * 3 + 2] += b / kN;
            if (f == 0) {
              f0_rgb[p * 3 + 0] = r;
              f0_rgb[p * 3 + 1] = g;
              f0_rgb[p * 3 + 2] = b;
            }
            if (fits[p] && y > 50.0) {
              const bool is_char = !facing.empty() && facing[p * 3 + 1] > 1.5f;
              const float met = p * 4 + 2 < gb_b.size() ? gb_b[p * 4 + 2] / 255.0f : 0.0f;
              const float rough = p * 4 < gb_b.size() ? gb_b[p * 4] / 255.0f : 1.0f;
              if (is_char && met > 0.5f) ++sw_gt50;
              else if (!is_char && rough < 0.4f) ++sm_gt50;
              else if (!is_char && rough >= 0.4f) ++rg_gt50;
            }
          }
        }
        std::vector<double> sm_std, rg_std, sw_std;
        double sm_sum = 0, rg_sum = 0, sw_sum = 0;
        for (size_t p = 0; p < pixels; ++p) {
          if (!fits[p]) continue;
          const bool is_char = !facing.empty() && facing[p * 3 + 1] > 1.5f;
          const float met = p * 4 + 2 < gb_b.size() ? gb_b[p * 4 + 2] / 255.0f : 0.0f;
          const float rough = p * 4 < gb_b.size() ? gb_b[p * 4] / 255.0f : 1.0f;
          const double em_sd = std::sqrt(std::max(0.0, sq[p] - sum[p] * sum[p]));
          const double rel = em_sd / std::max(sum[p], 0.05);
          if (is_char && met > 0.5f) {
            sw_std.push_back(rel);
            sw_sum += sum[p];
          } else if (!is_char && rough < 0.4f) {
            sm_std.push_back(rel);
            sm_sum += sum[p];
          } else if (!is_char && rough >= 0.4f) {
            rg_std.push_back(rel);
            rg_sum += sum[p];
          }
        }
        if (base_sm_sum == 0) {
          base_sm_sum = std::max(sm_sum, 1e-9);
          base_rg_sum = std::max(rg_sum, 1e-9);
          base_sw_sum = std::max(sw_sum, 1e-9);
        }
        std::vector<double> ms;
        for (int round = 0; round < 4; ++round) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            for (uint32_t f = 0; f < 16; ++f) {
              ff7rt::gi::LightInputs li = in;
              li.frame = 22000 + round * 16 + f;
              li.out_pitch = width;
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2);
              ff7rt::reflections::RecordRays(list, li, s);
              ff7rt::reflections::RecordResolveTests(list, li, s, screen_out->GetGPUVirtualAddress());
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2 + 1);
            }
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 32, stamps, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 32);
          double m = 0;
          for (uint32_t f = 0; f < 16; ++f) m += static_cast<double>(t[f * 2 + 1] - t[f * 2]) * 1000.0 / ticks / 16;
          if (round > 0) ms.push_back(m);
        }
        std::printf(
            "EM_REFL %-7s | sm=%.2fx noise=%.3f/%.3f >50=%6zu | rg=%.2fx noise=%.3f/%.3f >50=%6zu | "
            "sw=%.2fx noise=%.3f/%.3f >50=%5zu | %.3f ms\n",
            c.name, sm_sum / base_sm_sum, Percentile(sm_std, 0.5), Percentile(sm_std, 0.9), sm_gt50,
            rg_sum / base_rg_sum, Percentile(rg_std, 0.5), Percentile(rg_std, 0.9), rg_gt50, sw_sum / base_sw_sum,
            Percentile(sw_std, 0.5), Percentile(sw_std, 0.9), sw_gt50, Percentile(ms, 0.5));
        if (std::string(c.name) == "no_em" || std::string(c.name) == "em_k8" || std::string(c.name) == "em_k32" ||
            std::string(c.name) == "em_raw") {
          WritePfm(emissive_test + "_" + c.name + "_f0.pfm", width, height, f0_rgb);
          WritePfm(emissive_test + "_" + c.name + "_mean.pfm", width, height, mean_rgb);
        }
      }
      reflect_zeros->Release();
      ff7rt::reflections::Shutdown();
    }
    stamps->Release();
    queries->Release();
    return 0;
  }
  if (rr_profile) {
    // Interleaved GPU profiling of RR-form PixelLight & Reflections across exact game settings and ablations.
    const std::vector<uint8_t> gb_b = ff7rt::test::ReadFile(argv6);
    size_t n_valid = 0, n_char = 0, n_r04 = 0, n_r06 = 0, n_r08 = 0, n_r10 = 0;
    for (size_t p = 0; p < pixels; ++p) {
      if (!fits[p]) continue;
      ++n_valid;
      if (!facing.empty() && facing[p * 3 + 1] > 1.5f) ++n_char;
      const float r = p * 4 < gb_b.size() ? gb_b[p * 4] / 255.0f : 1.0f;
      if (r < 0.4f) ++n_r04;
      else if (r < 0.6f) ++n_r06;
      else if (r < 0.8f) ++n_r08;
      else ++n_r10;
    }
    std::printf("SCENE %ux%u | valid=%zu chars=%.2f%% | rough <0.4=%.1f%% 0.4-0.6=%.1f%% 0.6-0.8=%.1f%% >=0.8=%.1f%%\n",
                width, height, n_valid, 100.0 * n_char / std::max<size_t>(1, n_valid),
                100.0 * n_r04 / std::max<size_t>(1, n_valid), 100.0 * n_r06 / std::max<size_t>(1, n_valid),
                100.0 * n_r08 / std::max<size_t>(1, n_valid), 100.0 * n_r10 / std::max<size_t>(1, n_valid));
    // Warm up floor buffer once so floor cells exist.
    {
      std::vector<uint8_t> prof_out;
      ff7rt::gi::LightInputs gi = game_in;
      gi.frame = 50000;
      sample.Run(sample.shader(), &prof_out, &error, [&](ID3D12GraphicsCommandList* list) {
        ff7rt::probes::RecordBegin(list);
        ff7rt::probes::RecordPixelLight(list, gi, 1, 2, 0, 4, 3, true, 1u | (242u << 8));
        ff7rt::probes::RecordFloor(list, gi, true);
        ff7rt::probes::RecordEnd(list);
      });
    }
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 64, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(64 * sizeof(uint64_t));
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);

    // 1. PixelLight ablations (exact game PSO via sample.Run, interleaved across 6 rounds, round 0 warm-up). The first
    // case is the game's own (src/addon.cpp's defaults and DetailBits: two hits, the characters' 3 rays within 100 cm
    // with the far field's 12 lookups and 24 open tests, the contact on both, no detail pixels, the floor); the
    // environment's pass (PixelLight), the characters' (PixelLightExtra) and the floor's update timed apart.
    struct PlCase {
      const char* name;
      uint32_t hits, char_rays, reach;
      bool floor;
      // bit0 detail, bits2-5 detail rays, bits8-15 normal_cos*255, bits16-21 diag_skip (1 no sun, 2 no lamps, 8 no
      // cascades), bits22-25 far lookups/4, bit26 the environment's contact, bit27 the characters', bits28-31 open
      // tests/4 (0: twice the lookups)
      uint32_t details;
      bool cache = false;            // the bounce cache, its update timed apart
      uint32_t extra_hits = 0;       // the characters' pass's hits (0: `hits`; the add-on's RrCharacterHits)
      bool characters_only = false;  // the characters alone in their pass, the props the environment's (build 54)
    };
    const uint32_t kGame = (3u << 26) | (3u << 22) | (2u << 2) | (242u << 8);
    const PlCase pl_cases[] = {
        {"pl_game", 2, 3, 3, true, kGame},
        {"pl_game_cache", 2, 3, 3, true, kGame, true},
        {"pl_game_cache_1h", 1, 3, 3, true, kGame, true},
        {"pl_game_cache_1h_c2", 1, 3, 3, true, kGame, true, 2},
        // The characters' pass in parts (build 53's form; "The characters' pass", docs/plan.md): its 24 tests to 12,
        // its 12 far lookups to 4 (24 tests still), its 3 traced closed directions to 1, their hits' lamps off, the
        // contact off, the far field off (the plain branch: 3 rays to the reach); and build 54's, the characters alone
        // in it.
        {"pl_c_t12", 1, 3, 3, true, kGame | (3u << 28), true, 2},
        {"pl_c_f4_t24", 1, 3, 3, true, (kGame & ~(15u << 22)) | (1u << 22) | (6u << 28), true, 2},
        {"pl_c_f4_t8", 1, 3, 3, true, (kGame & ~(15u << 22)) | (1u << 22), true, 2},
        {"pl_c_r1", 1, 1, 3, true, kGame, true, 2},
        {"pl_c_nolamps", 1, 3, 3, true, kGame | (2u << 16), true, 2},
        {"pl_c_contact0", 1, 3, 3, true, kGame & ~(1u << 27), true, 2},
        {"pl_c_nofar", 1, 3, 3, true, kGame | (8u << 16), true, 2},
        {"pl_c_chars", 1, 3, 3, true, kGame, true, 2, true},  // the characters alone in their pass
        {"pl_game_nosun", 2, 3, 3, true, kGame | (1u << 16)},
        {"pl_game_nolamps", 2, 3, 3, true, kGame | (2u << 16)},
        {"pl_game_nocasc", 2, 3, 3, true, kGame | (8u << 16)},
        {"pl_game_rays", 2, 3, 3, true, kGame | (11u << 16)},
        {"pl_game_1h", 1, 3, 3, true, kGame},
        {"pl_game_1h_rays", 1, 3, 3, true, kGame | (11u << 16)},
        {"pl_env_contact0", 2, 3, 3, true, kGame & ~(1u << 26)},
        {"pl_chr_contact0", 2, 3, 3, true, kGame & ~(1u << 27)},
        {"pl_open12", 2, 3, 3, true, kGame | (3u << 28)},
        {"pl_far8_open16", 2, 3, 3, true, (kGame & ~(15u << 22)) | (2u << 22) | (4u << 28)},
        {"pl_chr_rays2", 2, 2, 3, true, kGame},
        {"pl_no_chr_pass", 2, 0, 0, true, kGame & ~(15u << 22)},
        {"pl_plain_2h", 2, 0, 0, false, 0},
        {"pl_plain_1h", 1, 0, 0, false, 0},
    };
    constexpr size_t kPlN = sizeof(pl_cases) / sizeof(pl_cases[0]);
    std::vector<double> pl_ms[kPlN], pl_env_ms[kPlN], pl_chr_ms[kPlN], pl_floor_ms[kPlN], pl_cache_ms[kPlN];
    struct Stamp {
      ID3D12GraphicsCommandList* list;
      ID3D12QueryHeap* queries;
    };
    // The bounce cache warm (64 frames of the game's case with it, as in game) before the rounds.
    ff7rt::probes::SetBounceCache(true, true);
    for (uint32_t f = 0; f < 64; ++f) {
      std::vector<uint8_t> prof_out;
      ff7rt::gi::LightInputs gi = game_in;
      gi.frame = 54000 - 64 + f;
      sample.Run(sample.shader(), &prof_out, &error, [&](ID3D12GraphicsCommandList* list) {
        ff7rt::probes::RecordBegin(list);
        ff7rt::probes::RecordBounceCache(list, gi);
        ff7rt::probes::RecordPixelLight(list, gi, 1, 2, 0, 3, 3, true, kGame);
        ff7rt::probes::RecordFloor(list, gi, false);
        ff7rt::probes::RecordEnd(list);
      });
    }
    for (int round = 0; round < 6; ++round) {
      for (size_t ci = 0; ci < kPlN; ++ci) {
        const PlCase& c = pl_cases[ci];
        std::vector<uint8_t> prof_out;
        ff7rt::gi::LightInputs gi = game_in;
        gi.frame = (54000 + round * 32 + static_cast<uint32_t>(ci)) & 0xFFFFu;
        ff7rt::probes::SetBounceCache(c.cache, true);
        sample.Run(sample.shader(), &prof_out, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          if (c.cache) ff7rt::probes::RecordBounceCache(list, gi);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 4);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);  // moved to the split by the callback, if any
          Stamp stamp = {list, queries};
          ff7rt::probes::RecordPixelLight(
              list, gi, 1, c.hits, 0, c.char_rays, c.reach, c.floor, c.details,
              [](void* p) {
                auto* s = static_cast<Stamp*>(p);
                s->list->EndQuery(s->queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
              },
              &stamp, c.extra_hits, c.characters_only);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
          if (c.floor) ff7rt::probes::RecordFloor(list, gi, false);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 3);
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 5, stamps, 0);
        });
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 5);
        const auto ms = [&](int a, int b) { return static_cast<double>(t[b] - t[a]) * 1000.0 / ticks; };
        if (round > 0) {
          pl_ms[ci].push_back(ms(0, 3));
          // Without a split the stamp at 1 stays where it was written, before the pass: the whole pass is the
          // environment's.
          const bool split = ms(4, 1) > 0.001;
          pl_cache_ms[ci].push_back(ms(0, 4));
          pl_env_ms[ci].push_back(split ? ms(4, 1) : ms(4, 2));
          pl_chr_ms[ci].push_back(split ? ms(1, 2) : 0.0);
          pl_floor_ms[ci].push_back(ms(2, 3));
        }
      }
    }
    const double pl_base = Percentile(pl_ms[0], 0.5);
    std::printf(
        "\n--- PixelLight (1080p, median of 5 interleaved rounds; the environment's pass, the characters', the "
        "floor's update) ---\n");
    for (size_t ci = 0; ci < kPlN; ++ci) {
      const double m = Percentile(pl_ms[ci], 0.5);
      std::printf(
          "  %-16s : %6.3f ms  (%+6.3f ms, %5.1f%%)  cache %5.3f  env %6.3f  chr %6.3f  floor %5.3f  "
          "[%.3f..%.3f]\n",
          pl_cases[ci].name, m, m - pl_base, 100.0 * m / pl_base, Percentile(pl_cache_ms[ci], 0.5),
          Percentile(pl_env_ms[ci], 0.5), Percentile(pl_chr_ms[ci], 0.5), Percentile(pl_floor_ms[ci], 0.5),
          Percentile(pl_ms[ci], 0.0), Percentile(pl_ms[ci], 1.0));
    }

    // 2. Reflections ablations (interleaved across 6 rounds of 8 frames each).
    std::string reflect_error;
    if (ff7rt::reflections::Initialize(gpu.device, width, height, &reflect_error)) {
      ID3D12Resource* reflect_buffer = ff7rt::reflections::Buffer();
      const size_t reflect_bytes = static_cast<size_t>(reflect_buffer->GetDesc().Width);
      ID3D12Resource* reflect_zeros = gpu.Upload(std::vector<uint8_t>(reflect_bytes, 0));
      struct RfCase {
        const char* name;
        uint32_t s_rate, r_rate, rr_rate;
        bool s1, r1, rr1;
        uint32_t char_rays, char_reach;
        bool chars;
        bool cache = false;  // the bounce cache (its update before the stamps: the pixel light's)
      };
      const RfCase rf_cases[] = {
          // The game's first (src/addon_passes.cpp: two hits below 0.4, one above; the characters' 3 rays within
          // 100 cm).
          {"rf_game", 0, 0, 0, false, true, true, 3, 3, true},
          {"rf_game_cache", 0, 0, 0, false, true, true, 3, 3, true, true},
          {"rf_all_2h_cache", 0, 0, 0, false, false, false, 3, 3, true, true},
          {"rf_game_c1", 0, 0, 0, false, true, true, 0, 3, true},
          {"rf_game_nochr", 0, 0, 0, false, true, true, 0, 0, true},
          {"rf_game_nomask", 0, 0, 0, false, true, true, 0, 0, false},
          {"rf_all_2h", 0, 0, 0, false, false, false, 3, 3, true},
          {"rf_all_1h", 0, 0, 0, true, true, true, 3, 3, true},
          {"rf_all_1h_nochr", 0, 0, 0, true, true, true, 0, 0, true},
          {"rf_all_1h_cache", 0, 0, 0, true, true, true, 3, 3, true, true},
      };
      constexpr size_t kRfN = sizeof(rf_cases) / sizeof(rf_cases[0]);
      std::vector<double> rf_rays_ms[kRfN], rf_res_ms[kRfN];
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(reflect_buffer, 0, reflect_zeros, 0, reflect_bytes);
      });
      {  // The bounce cache warm: 64 frames of the pixel light and the reflections with it.
        ff7rt::probes::SetBounceCache(true, true);
        ff7rt::reflections::Settings s = ff7rt::reflections::RrForm(ff7rt::reflections::Settings{});
        s.rough_one_hit = s.rougher_one_hit = true;
        s.character_rays = 3;
        s.character_reach = 3;
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          for (uint32_t f = 0; f < 64; ++f) {
            ff7rt::gi::LightInputs li = in;
            li.frame = 60000 - 64 + f;
            li.out_pitch = width;
            ff7rt::probes::RecordBounceCache(list, li);
            ff7rt::reflections::RecordRays(list, li, s);
          }
          ff7rt::probes::RecordEnd(list);
        });
      }
      for (int round = 0; round < 6; ++round) {
        for (size_t ci = 0; ci < kRfN; ++ci) {
          const RfCase& c = rf_cases[ci];
          ff7rt::reflections::Settings s = ff7rt::reflections::RrForm(ff7rt::reflections::Settings{});
          s.smooth_rate = c.s_rate;
          s.rough_rate = c.r_rate;
          s.rougher_rate = c.rr_rate;
          s.smooth_one_hit = c.s1;
          s.rough_one_hit = c.r1;
          s.rougher_one_hit = c.rr1;
          s.character_rays = c.char_rays;
          s.character_reach = c.char_reach;
          s.characters = c.chars;
          s.sky_to_composite = true;
          constexpr uint32_t kF = 8;
          ff7rt::probes::SetBounceCache(c.cache, true);
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            for (uint32_t f = 0; f < kF; ++f) {
              ff7rt::gi::LightInputs li = in;
              li.frame = 60000 + round * 16 + f;
              li.out_pitch = width;
              if (c.cache) ff7rt::probes::RecordBounceCache(list, li);
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 3 + 0);
              ff7rt::reflections::RecordRays(list, li, s);
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 3 + 1);
              ff7rt::reflections::RecordResolveTests(list, li, s, screen_out->GetGPUVirtualAddress());
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 3 + 2);
            }
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, kF * 3, stamps, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, kF * 3);
          double mr = 0, mres = 0;
          for (uint32_t f = 0; f < kF; ++f) {
            mr += static_cast<double>(t[f * 3 + 1] - t[f * 3 + 0]) * 1000.0 / ticks / kF;
            mres += static_cast<double>(t[f * 3 + 2] - t[f * 3 + 1]) * 1000.0 / ticks / kF;
          }
          if (round > 0) {
            rf_rays_ms[ci].push_back(mr);
            rf_res_ms[ci].push_back(mres);
          }
        }
      }
      const double rf_base = Percentile(rf_rays_ms[0], 0.5);
      std::printf("\n--- Reflections (1080p, median of 5 interleaved rounds x 8 frames) ---\n");
      for (size_t ci = 0; ci < kRfN; ++ci) {
        const double mr = Percentile(rf_rays_ms[ci], 0.5), mres = Percentile(rf_res_ms[ci], 0.5);
        std::printf("  %-16s : rays=%6.3f ms (%+6.3f, %5.1f%%)  resolve=%5.3f ms  total=%6.3f ms\n", rf_cases[ci].name,
                    mr, mr - rf_base, 100.0 * mr / rf_base, mres, mr + mres);
      }
      // 3. Software-SER PathIndirect benchmark + GBV validation (exact game PathTraced indirect pass).
      {
        std::vector<double> pi_ms, pi_cache_ms;
        ff7rt::probes::SetBounceCache(true, true);
        for (int round = 0; round < 6; ++round) {
          constexpr uint32_t kF = 8;
          std::vector<uint8_t> prof_out;
          sample.Run(sample.shader(), &prof_out, &error, [&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            for (uint32_t f = 0; f < kF; ++f) {
              ff7rt::gi::LightInputs gi = game_in;
              gi.frame = 70000 + round * 16 + f;
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 3 + 0);
              ff7rt::probes::RecordBounceCache(list, gi);
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 3 + 1);
              ff7rt::probes::RecordPathIndirect(list, gi, 1, reflect_buffer->GetGPUVirtualAddress(), true, true, true,
                                                0, true, 2, ctx.pt_test_bits);
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 3 + 2);
            }
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, kF * 3, stamps, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, kF * 3);
          double mc = 0, mpi = 0;
          for (uint32_t f = 0; f < kF; ++f) {
            mc += static_cast<double>(t[f * 3 + 1] - t[f * 3 + 0]) * 1000.0 / ticks / kF;
            mpi += static_cast<double>(t[f * 3 + 2] - t[f * 3 + 1]) * 1000.0 / ticks / kF;
          }
          if (round > 0) {
            pi_cache_ms.push_back(mc);
            pi_ms.push_back(mpi);
          }
        }
        const double mc = Percentile(pi_cache_ms, 0.5), mpi = Percentile(pi_ms, 0.5);
        std::printf("\n--- PathIndirect Software-SER (1080p, median of 5 rounds x 8 frames%s) ---\n",
                    ctx.pt_test_bits != 0 ? ", with --pt-test-bits" : "");
        std::printf("  path_indirect    : cache=%5.3f ms  indirect=%6.3f ms  total=%6.3f ms\n", mc, mpi, mc + mpi);
        // A view's first frame at places never seen (docs/plan.md, "Steady noise"): the bounce cache emptied, so every
        // ray's hit is a cell with no light yet, then the two frames after it (the cells it claimed lit by then).
        std::vector<double> cold_ms[3];
        for (int round = 0; round < 6; ++round) {
          std::vector<uint8_t> prof_out;
          sample.Run(sample.shader(), &prof_out, &error, [&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            for (uint32_t f = 0; f < 3; ++f) {
              ff7rt::gi::LightInputs gi = game_in;
              gi.frame = 71000 + round * 16 + f;
              ff7rt::probes::RecordBounceCache(list, gi, f == 0);
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2 + 0);
              ff7rt::probes::RecordPathIndirect(list, gi, 1, reflect_buffer->GetGPUVirtualAddress(), true, true, true,
                                                0, true, 2, ctx.pt_test_bits);
              list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, f * 2 + 1);
            }
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 6, stamps, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 6);
          if (round > 0)
            for (uint32_t f = 0; f < 3; ++f)
              cold_ms[f].push_back(static_cast<double>(t[f * 2 + 1] - t[f * 2 + 0]) * 1000.0 / ticks);
        }
        std::printf("  a cold frame     : indirect=%6.3f ms, the next %6.3f, the one after %6.3f (the cache emptied)\n",
                    Percentile(cold_ms[0], 0.5), Percentile(cold_ms[1], 0.5), Percentile(cold_ms[2], 0.5));
      }
      reflect_zeros->Release();
      ff7rt::reflections::Shutdown();
    }
    stamps->Release();
    queries->Release();
    *exit_code = 0;
    return true;
  }
  return false;
}

}  // namespace ff7rt::probes_test
