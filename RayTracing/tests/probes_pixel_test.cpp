// Split module of probes_test.cpp: RR pixel light, floor, contact shading, bounce cache, flares, ReSTIR GI & guided.
// SPDX-License-Identifier: MIT

#include "probes_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

#include "compute.hpp"
#include "view_layout.h"

namespace ff7rt::probes_test {

void RunProbesPixelChecks(Context& ctx) {
  const bool lamp_checks = !ctx.lamps_dir.empty();
  (void)lamp_checks;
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
  const float* const camera = ctx.camera;
  const float* const pre = ctx.pre;
  const float pre_exposure = ctx.pre_exposure;
  auto& frame = ctx.frame;
  auto& lamp_address = ctx.lamp_address;
  auto& lamp_count = ctx.lamp_count;
  auto& ref_lamp_address = ctx.ref_lamp_address;
  auto& ref_lamp_count = ctx.ref_lamp_count;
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
  const uint32_t screen_frames = ctx.screen_frames;
  const bool screen_diagnosis = ctx.screen_diagnosis;
  const auto& screen_dump = ctx.screen_dump;
  const uint32_t floor_frames = ctx.floor_frames;
  const uint32_t floor_reach = ctx.floor_reach;
  const uint32_t floor_character_rays = ctx.floor_character_rays;
  const uint32_t floor_details = ctx.floor_details;
  const uint32_t floor_first_dynamic = ctx.floor_first_dynamic;
  const char* const argv6 = ctx.argv6;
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
  const uint32_t restir_frames = ctx.restir_frames;
  const uint32_t restir_long = ctx.restir_long;
  const uint32_t restir_trace = ctx.restir_trace;
  const auto& restir_dump = ctx.restir_dump;
  const uint32_t guided_frames = ctx.guided_frames;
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
  const auto& screen_settings = ctx.screen_settings;
  const auto& screen_steadiness = ctx.screen_steadiness;
  const auto& screen_noise_by_tile = ctx.screen_noise_by_tile;
  const auto& screen_cost = ctx.screen_cost;
  const auto& screen_light = ctx.screen_light;
  const auto& fallback_share = ctx.fallback_share;
  const auto& tiles_of = ctx.tiles_of;
  const auto& independence = ctx.independence;
  const auto fitting_report = [&](const char* what, const std::vector<float>& values, bool checked,
                                  const std::vector<float>* one_values = nullptr, const char* tiles_image = nullptr) {
    return ctx.fitting_report(what, values, checked, one_values, tiles_image);
  };
  const auto& against_gather = ctx.against_gather;
  const auto& as_composite = ctx.as_composite;
  const auto& ao_converged = ctx.ao_converged;
  const auto& pso = ctx.pso;
  const auto& bind_test = ctx.bind_test;
  const auto& finish = ctx.finish;
  (void)scene; (void)sample; (void)gpu; (void)check; (void)in; (void)game_in; (void)every; (void)game_schedule;
  (void)width; (void)height; (void)pixels; (void)ref_w; (void)ref_h; (void)camera; (void)pre; (void)pre_exposure;
  (void)frame; (void)lamp_address; (void)lamp_count; (void)ref_lamp_address; (void)ref_lamp_count;
  (void)out; (void)zeros; (void)screen_out; (void)ao_out; (void)paths_pso; (void)paths_one_pso; (void)test_root; (void)error;
  (void)gbv; (void)images; (void)lamps_dir; (void)lamp_copies; (void)gather; (void)gather_hits;
  (void)screen_frames; (void)screen_diagnosis; (void)screen_dump;
  (void)floor_frames; (void)floor_reach; (void)floor_character_rays; (void)floor_details; (void)floor_first_dynamic; (void)argv6; (void)contact_frames; (void)pixel_frames;
  (void)pixel_hits; (void)bounce_cache; (void)pixel_lag; (void)pixel_tag; (void)character_flares; (void)flares_only; (void)character_rays; (void)character_reach;
  (void)restir_frames; (void)restir_long; (void)restir_trace; (void)restir_dump; (void)guided_frames; (void)reflections; (void)rr_frames;
  (void)rr_frame_count; (void)rr_upscaler; (void)emissive_bin; (void)rr_reflect_reach; (void)rr_reflect_rays;
  (void)rr_glossy_form; (void)rr_fake_motion; (void)sword_test; (void)emissive_test; (void)rr_profile;
  (void)fits; (void)gbuffer_c; (void)ssr_capture; (void)view; (void)facing; (void)ref; (void)ref_one; (void)light; (void)one_light;
  (void)day_lamps; (void)load_lamps; (void)update; (void)sample_light; (void)probe_census; (void)run_reference;
  (void)gather_raw; (void)gather_light; (void)screen_settings; (void)screen_steadiness; (void)screen_noise_by_tile;
  (void)screen_cost; (void)screen_light; (void)fallback_share; (void)tiles_of; (void)independence;
  (void)fitting_report; (void)against_gather; (void)as_composite; (void)ao_converged; (void)pso; (void)bind_test;
  (void)finish;
  if (!lamp_checks && floor_frames > 64) {
    const auto half = [](uint16_t h) {
      const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
      const float v = e == 0 ? std::ldexp(static_cast<float>(m), -24)
                      : e == 31 ? 0.0f
                                : std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
      return (h & 0x8000u) ? -v : v;
    };
    const uint32_t pitch = sample.width();
    const std::vector<uint8_t>& bake_bytes = sample.expected(1);  // B, SampleGI's u1
    const auto lum_at = [&](const std::vector<uint8_t>& b, uint32_t x, uint32_t y) {
      const size_t q = (size_t{y} * pitch + x) * 8;
      if (q + 8 > b.size()) return 0.0;
      uint16_t h[4];
      memcpy(h, b.data() + q, 8);
      return Luminance(half(h[0]), half(h[1]), half(h[2]));
    };
    constexpr uint32_t kT = 64;
    const uint32_t tx = (width + kT - 1) / kT, ty = (height + kT - 1) / kT;
    std::vector<double> bake_t(size_t{tx} * ty, 0.0);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x)
        if (fits[size_t{y} * width + x]) bake_t[size_t{y / kT} * tx + x / kT] += lum_at(bake_bytes, x, y);
    std::vector<double> ours_alone;
    for (int with_floor = 0; with_floor < 2; ++with_floor) {
      std::vector<double> ours_t(bake_t.size(), 0.0);
      std::vector<float> mean_rgb(images.empty() ? 0 : pixels * 3, 0.0f);  // --images: B's mean over the frames counted
      std::vector<double> l_sum(pixels, 0.0), l_sq(pixels, 0.0);  // each pixel's luminance in B over the frames
      uint32_t counted = 0;
      for (uint32_t f = 0; f < floor_frames; ++f) {
        std::vector<uint8_t> out;
        ff7rt::gi::LightInputs gi = game_in;
        gi.frame = (51000 + f) & 0xFFFFu;
        if (!sample.Run(sample.shader(), &out, &error, [&](ID3D12GraphicsCommandList* list) {
              ff7rt::probes::RecordBegin(list);
              ff7rt::probes::RecordPixelLight(list, gi, 1, 2, 0, floor_character_rays, floor_reach, with_floor != 0,
                                              floor_details | floor_first_dynamic);
              if (with_floor) ff7rt::probes::RecordFloor(list, gi, f == 0);
              ff7rt::probes::RecordEnd(list);
            })) {
          std::printf("the floor's frames: %s\n", error.c_str());
          break;
        }
        if (f < 64) continue;
        out = sample.UavTexels(1);  // B (Run gives its u0)
        ++counted;
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const double l = lum_at(out, x, y);
            l_sum[size_t{y} * width + x] += l;
            l_sq[size_t{y} * width + x] += l * l;
          }
        if (!mean_rgb.empty())
          for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
              const size_t q = (size_t{y} * pitch + x) * 8;
              uint16_t h[4];
              memcpy(h, out.data() + q, 8);
              for (int c = 0; c < 3; ++c) mean_rgb[(size_t{y} * width + x) * 3 + c] += half(h[c]);
            }
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x)
            if (fits[size_t{y} * width + x]) ours_t[size_t{y / kT} * tx + x / kT] += lum_at(out, x, y);
      }
      for (double& v : ours_t) v /= std::max(1u, counted);
      // By Unreal's shading model (G-buffer B's alpha): B's sum over the bake's, and each pixel's noise (its spread over
      // the frames over its mean, floored at a tenth of the model's mean) at the median and 90th percentile.
      {
        static const std::vector<uint8_t> gb = ff7rt::test::ReadFile(argv6);
        double ours_m[16] = {}, bake_m[16] = {};
        std::vector<double> noise_m[16];
        double mean_all[16] = {};
        uint32_t n_m[16] = {};
        for (size_t p = 0; p < pixels; ++p) {
          if (!fits[p] || p * 4 + 3 >= gb.size()) continue;
          const uint32_t m = gb[p * 4 + 3] & 15u;
          mean_all[m] += l_sum[p] / std::max(1u, counted);
          ++n_m[m];
        }
        for (size_t p = 0; p < pixels; ++p) {
          if (!fits[p] || p * 4 + 3 >= gb.size()) continue;
          const uint32_t m = gb[p * 4 + 3] & 15u;
          const uint32_t x = static_cast<uint32_t>(p % width), y = static_cast<uint32_t>(p / width);
          const double mean = l_sum[p] / std::max(1u, counted);
          const double sd = std::sqrt(std::max(0.0, l_sq[p] / std::max(1u, counted) - mean * mean));
          ours_m[m] += mean;
          bake_m[m] += lum_at(bake_bytes, x, y);
          noise_m[m].push_back(sd / std::max(mean, 0.1 * mean_all[m] / std::max(1u, n_m[m])));
        }
        for (uint32_t m = 0; m < 16; ++m)
          if (n_m[m] > 2000)
            std::printf("    shading model %u (%u pixels): B over the bake %.3f; each pixel's noise %.3f at the median, %.3f "
                        "at the 90th\n",
                        m, n_m[m], bake_m[m] > 0 ? ours_m[m] / bake_m[m] : 0.0, Percentile(noise_m[m], 0.5),
                        Percentile(noise_m[m], 0.9));
      }
      if (!images.empty()) {  // B's mean over the frames counted, <prefix>_floor_b.pfm or _nofloor_b.pfm; the bake, _bake.pfm
        for (float& v : mean_rgb) v /= std::max(1u, counted);
        WritePfm(images + (with_floor ? "_floor_b.pfm" : "_nofloor_b.pfm"), width, height, mean_rgb);
        std::vector<float> bake_rgb(pixels * 3, 0.0f);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t q = (size_t{y} * pitch + x) * 8;
            uint16_t g[4];
            memcpy(g, bake_bytes.data() + q, 8);
            for (int c = 0; c < 3; ++c) bake_rgb[(size_t{y} * width + x) * 3 + c] = half(g[c]);
          }
        WritePfm(images + "_bake.pfm", width, height, bake_rgb);
      }
      std::vector<double> err;
      double ours_sum = 0, bake_sum = 0;
      for (size_t k = 0; k < bake_t.size(); ++k)
        if (bake_t[k] > 0 && ours_t[k] > 0) {
          err.push_back(std::fabs(ours_t[k] - bake_t[k]) / bake_t[k]);
          ours_sum += ours_t[k];
          bake_sum += bake_t[k];
        }
      std::printf("  the RR form's light in B %s the bake's floor, %u frames: against the bake per 64 px tile |ours - "
                  "bake| / bake %.3f at the median, %.3f at the 90th percentile (%zu tiles); the sums %.3fx the bake's\n",
                  with_floor ? "with" : "without", counted, Percentile(err, 0.5), Percentile(err, 0.9), err.size(),
                  bake_sum > 0 ? ours_sum / bake_sum : 0.0);
    }
    // The cost: our light without and with the floor (its fit's atomics and the cells' update), after SampleGI.
    if (!gbv) {
      ID3D12QueryHeap* q = nullptr;
      const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
      gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&q));
      ID3D12Resource* st = gpu.Uav(16);
      UINT64 ticks = 1;
      gpu.queue()->GetTimestampFrequency(&ticks);
      for (int with_floor = 0; with_floor < 2; ++with_floor) {
        std::vector<double> ms;
        for (int round = 0; round < 6; ++round) {
          std::vector<uint8_t> out;
          ff7rt::gi::LightInputs gi = game_in;
          gi.frame = (53000 + round) & 0xFFFFu;
          sample.Run(sample.shader(), &out, &error, [&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 0);
            ff7rt::probes::RecordPixelLight(list, gi, 1, 2, 0, floor_character_rays, floor_reach, with_floor != 0,
                                            floor_details | floor_first_dynamic);
            if (with_floor) ff7rt::probes::RecordFloor(list, gi, false);
            list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(q, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, st, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(st, 2);
          if (round > 0) ms.push_back(static_cast<double>(t[1] - t[0]) * 1000.0 / ticks);
        }
        std::printf("  the RR form's light %s the bake's floor: %.3f ms a frame (the median of 5)\n",
                    with_floor ? "with" : "without", Percentile(ms, 0.5));
      }
      st->Release();
      q->Release();
    }
    // Stable (check 3): once settled, each cell's floor over 16 more frames: its change a frame (luminance) over its
    // level, at the median and 90th percentile of the cells, and the largest.
    {
      const auto levels_now = [&]() {
        const std::vector<uint8_t> c = gpu.Read(ff7rt::probes::FloorBuffer(), 16 + 131072 * 48);
        std::vector<double> l(131072, -1.0);
        for (size_t i = 0; i < l.size(); ++i) {
          float rgb[3], w;
          memcpy(rgb, c.data() + 16 + i * 48 + 12, 12);
          memcpy(&w, c.data() + 16 + i * 48 + 24, 4);
          if (w > 0) l[i] = Luminance(std::max(0.0f, rgb[0]), std::max(0.0f, rgb[1]), std::max(0.0f, rgb[2]));
        }
        return l;
      };
      std::vector<double> before = levels_now(), changes;
      for (uint32_t f = 0; f < 16; ++f) {
        std::vector<uint8_t> out;
        ff7rt::gi::LightInputs gi = game_in;
        gi.frame = (51000 + floor_frames + f) & 0xFFFFu;
        sample.Run(sample.shader(), &out, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          ff7rt::probes::RecordPixelLight(list, gi, 1, 2, 0, 0, 0, true);
          ff7rt::probes::RecordFloor(list, gi, false);
          ff7rt::probes::RecordEnd(list);
        });
        const std::vector<double> after = levels_now();
        for (size_t i = 0; i < after.size(); ++i)
          if (before[i] > 0.1 && after[i] >= 0) changes.push_back(std::fabs(after[i] - before[i]) / before[i]);
        before = after;
      }
      std::printf("  the floor at rest: each cell's change a frame over its level %.4f at the median, %.4f at the 90th "
                  "percentile, %.4f at the most (%zu cell frames)\n",
                  Percentile(changes, 0.5), Percentile(changes, 0.9), Percentile(changes, 1.0), changes.size());
    }
    // The floor's cells: their level and the change to the next cell along x (where both hold one).
    const std::vector<uint8_t> cells = gpu.Read(ff7rt::probes::FloorBuffer(), 16 + 131072 * 112);
    std::vector<double> levels, steps;
    const auto cell = [&](int x, int y, int z, float* rgb) {
      const size_t at = 16 + ((size_t(z) * 64 + y) * 64 + x) * 48;
      float w;
      memcpy(rgb, cells.data() + at + 12, 12);
      memcpy(&w, cells.data() + at + 24, 4);
      return w > 0;
    };
    for (int z = 0; z < 32; ++z)
      for (int y = 0; y < 64; ++y)
        for (int x = 0; x + 1 < 64; ++x) {
          float a[3], b[3];
          if (!cell(x, y, z, a)) continue;
          const double la = Luminance(std::max(0.0f, a[0]), std::max(0.0f, a[1]), std::max(0.0f, a[2]));
          levels.push_back(la);
          if (cell(x + 1, y, z, b) && la > 0) {
            const double lb = Luminance(std::max(0.0f, b[0]), std::max(0.0f, b[1]), std::max(0.0f, b[2]));
            steps.push_back(std::fabs(lb - la) / std::max(la, lb));
          }
        }
    std::printf("  the floor: %zu cells hold one, their level %.1f %.1f %.1f at the 10th, 50th, 90th percentiles "
                "(absolute E / pi); the change to the next cell %.3f at the median, %.3f at the 90th\n",
                levels.size(), Percentile(levels, 0.1), Percentile(levels, 0.5), Percentile(levels, 0.9),
                Percentile(steps, 0.5), Percentile(steps, 0.9));
  }
  // Builds 48-49, contact shading (docs/plan.md, "Build 48", "Build 49"): the RR form's light in B over
  // `contact_frames` frames (its characters' rays, reach and far field's lookups as the add-on's, no floor) without,
  // with the environment's first hop meeting the characters and props (RecordPixelLight's details bit 26), and with the
  // characters' too (bit 27). The environment's: per pixel the ratio of the first two lights' 9 x 9 means, the view's
  // light a little lower, the pixels beside what stands on a surface darker, none much brighter. The characters':
  // their pixels' light (the last two) lower, some of it much lower (an arm by the body), little brighter.
  if (!lamp_checks && contact_frames > 0) {
    const auto half = [](uint16_t h) {
      const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
      const float v = e == 0 ? std::ldexp(static_cast<float>(m), -24)
                      : e == 31 ? 0.0f
                                : std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
      return (h & 0x8000u) ? -v : v;
    };
    const uint32_t pitch = sample.width();
    std::vector<double> contact_light[3];
    const uint32_t contact_details[3] = {3u << 22, 3u << 22 | 1u << 26, 3u << 22 | 3u << 26};
    for (int on = 0; on < 3; ++on) {
      contact_light[on].assign(pixels, 0.0);
      for (uint32_t f = 0; f < contact_frames; ++f) {
        std::vector<uint8_t> out;
        ff7rt::gi::LightInputs gi = game_in;
        gi.frame = (57000 + f) & 0xFFFFu;
        if (!sample.Run(sample.shader(), &out, &error, [&](ID3D12GraphicsCommandList* list) {
              ff7rt::probes::RecordBegin(list);
              ff7rt::probes::RecordPixelLight(list, gi, 1, 2, 0, 3, 3, false, contact_details[on]);
              ff7rt::probes::RecordEnd(list);
            })) {
          check(false, "contact shading's frames: " + error);
          break;
        }
        out = sample.UavTexels(1);  // B
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t q = (size_t{y} * pitch + x) * 8;
            if (q + 8 > out.size()) continue;
            uint16_t h[4];
            memcpy(h, out.data() + q, 8);
            contact_light[on][size_t{y} * width + x] += Luminance(half(h[0]), half(h[1]), half(h[2]));
          }
      }
    }
    // 9 x 9 means by summed-area tables.
    const auto box = [&](const std::vector<double>& l) {
      std::vector<double> sat(size_t{width + 1} * (height + 1), 0.0), out(pixels, 0.0);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x)
          sat[size_t{y + 1} * (width + 1) + x + 1] = l[size_t{y} * width + x] + sat[size_t{y} * (width + 1) + x + 1] +
                                                     sat[size_t{y + 1} * (width + 1) + x] -
                                                     sat[size_t{y} * (width + 1) + x];
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const uint32_t x0 = x >= 4 ? x - 4 : 0, y0 = y >= 4 ? y - 4 : 0;
          const uint32_t x1 = std::min(width, x + 5), y1 = std::min(height, y + 5);
          const double s = sat[size_t{y1} * (width + 1) + x1] - sat[size_t{y0} * (width + 1) + x1] -
                           sat[size_t{y1} * (width + 1) + x0] + sat[size_t{y0} * (width + 1) + x0];
          out[size_t{y} * width + x] = s / ((x1 - x0) * (y1 - y0));
        }
      return out;
    };
    const std::vector<double> off = box(contact_light[0]), on = box(contact_light[1]);
    double sum_off = 0, sum_on = 0;
    uint32_t counted = 0, darker = 0, much_darker = 0, brighter = 0, same = 0;
    for (size_t p = 0; p < pixels; ++p) {
      if (!fits[p] || !(off[p] > 1e-6)) continue;
      ++counted;
      sum_off += contact_light[0][p];
      sum_on += contact_light[1][p];
      same += contact_light[0][p] == contact_light[1][p];
      const double r = on[p] / off[p];
      darker += r < 0.9;
      much_darker += r < 0.7;
      brighter += r > 1.25;
    }
    const double share = 100.0 / std::max(1u, counted);
    const double view_ratio = sum_off > 0 ? sum_on / sum_off : 0;
    std::printf("contact shading, %u frames: the view's light %.4fx with the characters and props in the first hop; of "
                "%u pixels %.2f%% unchanged, %.2f%% below 0.9x (9 x 9 means), %.2f%% below 0.7x, %.3f%% above 1.25x\n",
                contact_frames, view_ratio, counted, same * share, darker * share, much_darker * share,
                brighter * share);
    // Kalm (the suite's view, 24 frames, 2026-12-05): 0.986x, 0.32% below 0.7x, 0.053% above 1.25x; The Hold's bar
    // (8760, 64 frames): 0.939x, 5.35%, 0.37%.
    check(view_ratio > 0.95 && view_ratio <= 1.0, "contact shading moves the view's light more than a little");
    check(much_darker * share >= 0.1, "contact shading darkens nothing beside the characters and props");
    check(brighter * share < 0.2, "contact shading makes pixels much brighter");
    // The characters' and props' own pixels, each its own light (no means across their edges).
    double people_off = 0, people_on = 0;
    uint32_t people = 0, people_darker = 0, people_much = 0, people_brighter = 0;
    for (size_t p = 0; p < pixels; ++p) {
      if (!fits[p] || !(facing[p * 3 + 1] > 1.5f) || !(contact_light[1][p] > 1e-6)) continue;
      ++people;
      people_off += contact_light[1][p];
      people_on += contact_light[2][p];
      const double r = contact_light[2][p] / contact_light[1][p];
      people_darker += r < 0.9;
      people_much += r < 0.5;
      people_brighter += r > 1.25;
    }
    const double people_share = 100.0 / std::max(1u, people);
    const double people_ratio = people_off > 0 ? people_on / people_off : 0;
    std::printf("contact shading on the characters and props, %u frames: their light %.4fx with their own first hop "
                "meeting them too; of %u pixels %.2f%% below 0.9x, %.2f%% below 0.5x, %.3f%% above 1.25x\n",
                contact_frames, people_ratio, people, people_darker * people_share, people_much * people_share,
                people_brighter * people_share);
    // Kalm (24 frames, 2026-12-05): 0.965x, 0.86% below 0.5x (between Cloud's arm and body, behind his knee), 1.84%
    // above 1.25x: the undersides of folds over sunlit cloth (Cloud's trousers at the knee, the belt), whose rays now
    // meet that cloth, not the ground beyond it (in sunlight a bounce brighter than the ground's).
    check(people_ratio > 0.8 && people_ratio < 1.0, "the characters' contact moves their light too much or not at all");
    check(people_much * people_share >= 0.2, "the characters' contact darkens nothing much");
    check(people_brighter * people_share < 3.0, "the characters' contact makes their pixels much brighter");
    if (!images.empty()) {
      std::vector<float> ratio(pixels * 3, 1.0f);
      for (size_t p = 0; p < pixels; ++p)
        if (fits[p] && off[p] > 1e-6)
          for (int c = 0; c < 3; ++c) ratio[p * 3 + c] = static_cast<float>(on[p] / off[p]);
      WritePfm(images + "_contact_ratio.pfm", width, height, ratio);
    }
  }
  if (!lamp_checks && pixel_frames > 0) {
    ff7rt::probes::SetBounceCache(bounce_cache, true);
    const auto pixel_frame = [&](ID3D12GraphicsCommandList* list, uint32_t frame) {
      ff7rt::gi::LightInputs li = in;
      li.frame = frame & 0xFFFFu;
      ff7rt::probes::RecordBounceCache(list, li);
      ff7rt::probes::RecordPixelLight(list, li, 1, pixel_hits, screen_out->GetGPUVirtualAddress());
    };
    const auto pixel_run = [&](uint32_t frames, uint32_t first, std::vector<std::vector<float>>* each) {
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
          for (uint32_t g = f; g < std::min(f + batch, frames); ++g) pixel_frame(list, first + g);
          ff7rt::probes::RecordEnd(list);
        });
        if (each != nullptr) each->push_back(gpu.ReadArray<float>(screen_out, pixels * 4));
      }
      return each != nullptr ? std::vector<float>() : gpu.ReadArray<float>(screen_out, pixels * 4);
    };
    // The bounce cache's cells live after a run (its list's count).
    const auto bounce_cells = [&]() -> uint32_t {
      if (!bounce_cache || ff7rt::probes::StateBuffer() == nullptr) return 0;
      ID3D12Resource* readback = gpu.Uav(16);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(readback, 0, ff7rt::probes::StateBuffer(), ff7rt::probes::BounceCountOffset(), 4);
      });
      const uint32_t n = gpu.ReadArray<uint32_t>(readback, 1)[0];
      readback->Release();
      return n;
    };
    if (bounce_cache) pixel_run(64, 21000 - 64, nullptr);  // the cache warm, as in game
    fitting_report(bounce_cache ? "the RR form's ambient light with the bounce cache, each pixel's own ray a frame, over "
                                  "the frames (reported)"
                                : "the RR form's ambient light, each pixel's own ray a frame, over the frames (reported)",
                   pixel_run(pixel_frames, 21000, nullptr), false, nullptr, "rr_ambient");
    if (bounce_cache) {
      const uint32_t cells = bounce_cells();
      std::printf("  the bounce cache: %u cells live after the frames (%.0f%% of its slots)\n", cells,
                  100.0 * cells / ff7rt::probes::kBounceSlots);
      // Kalm (the suite) 336,325 cells, 9367 262,357 (of 2^19 slots then, 64% and 50%) since the update's rays
      // stopped claiming cells; 9367 filled 2^19 before.
      check(cells > 0 && cells < ff7rt::probes::kBounceSlots * 0.9,
            "the bounce cache holds no cells, or its table is nearly full (claims failing)");
    }
    std::vector<std::vector<float>> each;
    if (bounce_cache) pixel_run(64, 23000 - 64, nullptr);
    pixel_run(32, 23000, &each);
    independence("the RR form's ambient light", each);
    if (!gbv) {
      ID3D12QueryHeap* q = nullptr;
      const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
      gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&q));
      ID3D12Resource* st = gpu.Uav(16);
      UINT64 ticks = 1;
      gpu.queue()->GetTimestampFrequency(&ticks);
      std::vector<double> ms;
      for (int round = 0; round < 6; ++round) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          for (uint32_t g = 0; g < 16; ++g) pixel_frame(list, 25000 + round * 16 + g);
          list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 1);
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(q, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, st, 0);
        });
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(st, 2);
        if (round > 0) ms.push_back(static_cast<double>(t[1] - t[0]) * 1000.0 / ticks / 16);
      }
      std::printf("  the RR form's ambient light: %.3f ms a frame (the median of 5 means of 16 frames)\n",
                  Percentile(ms, 0.5));
      st->Release();
      q->Release();
    }
    if (pixel_lag && lamp_count > 0) {
      // The view's mean light (luminance over the samples) in one frame's pixels the scene holds.
      const auto view_mean = [&](const std::vector<float>& v) {
        double sum = 0;
        size_t n = 0;
        for (size_t p = 0; p < pixels; ++p)
          if (fits[p] && v[p * 4 + 3] > 0) {
            sum += Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]) / v[p * 4 + 3];
            ++n;
          }
        return n > 0 ? sum / n : 0.0;
      };
      uint32_t pixel_at = 40000;
      // `frames` game frames (the probes' trace and blend with these lamps, then the cache and the pixels' rays), each
      // frame's view mean into `means` when given (a frame a submission then, else 8).
      const auto game_frames = [&](uint32_t frames, D3D12_GPU_VIRTUAL_ADDRESS lamps, uint32_t lamps_n,
                                   std::vector<double>* means) {
        const uint32_t batch = means != nullptr ? 1 : 8;
        for (uint32_t f = 0; f < frames; f += batch) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
            ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            list->SetDescriptorHeaps(1, &scene.heap);
            ff7rt::probes::RecordBegin(list);
            for (uint32_t g = f; g < std::min(f + batch, frames); ++g) {
              ff7rt::probes::RecordUpdate(list, in, camera, frame++, game_schedule, lamps, lamps_n);
              list->SetDescriptorHeaps(1, &scene.heap);
              pixel_frame(list, pixel_at++);
            }
            ff7rt::probes::RecordEnd(list);
          });
          if (means != nullptr) means->push_back(view_mean(gpu.ReadArray<float>(screen_out, pixels * 4)));
        }
      };
      std::vector<double> lit, after, settled;
      game_frames(256, lamp_address, lamp_count, nullptr);
      game_frames(16, lamp_address, lamp_count, &lit);
      game_frames(32, 0, 0, &after);
      game_frames(256, 0, 0, nullptr);
      game_frames(64, 0, 0, &settled);
      double lit_level = 0, level = 0;
      for (double m : lit) lit_level += m / lit.size();
      for (double m : settled) level += m / settled.size();
      // Four frames' mean at frames 1-4, 5-8, 13-16, 29-32 after the switch, over the settled level.
      const auto at = [&](size_t last) {
        double s = 0;
        for (size_t i = last - 4; i < last; ++i) s += after[i] / 4;
        return level > 0 ? s / level : 0.0;
      };
      std::printf("  the RR form's ambient light%s, the lamps switched off: the view's light %.3fx its level without "
                  "them before; over that level at frames 1-4, 5-8, 13-16, 29-32 after: %.3f %.3f %.3f %.3f\n",
                  bounce_cache ? " with the bounce cache" : "", level > 0 ? lit_level / level : 0.0, at(4), at(8),
                  at(16), at(32));
      // 9367 (2026-12-05): 1.053 1.049 1.042 1.017 with the cache, 0.995 0.998 1.003 0.989 without.
      check(std::fabs(at(32) - 1) <= 0.05, "the RR form's ambient light is still 5% off its new level 32 frames after "
                                           "the lamps switched off");
      game_frames(256, lamp_address, lamp_count, nullptr);
    }
    if (bounce_cache) {
      // Build 62 (docs/plan.md, "Our ambient light after the menu", check 1): the cache through 300 frames our scene
      // does not fit the view (the pause menu: the RR form's rays do nothing there), then frames that fit. Its cells'
      // keys and light byte for byte as before the stretch, the cells live within 1%, and the light of the 16 frames
      // after as near the 16 before as two such windows at rest are (per 64 x 64 tile). Then build 61's rule (its cells
      // aging by the game's frame count), which must fail it: else this check could not see the bug.
      ID3D12Resource* unfit = gpu.Uav(256, 1);  // the verdict's first word not 0: our scene does not fit
      const uint64_t slots = ff7rt::probes::kBounceSlots;
      const uint64_t keys_at = uint64_t{ff7rt::probes::kProbes} * ff7rt::probes::kStateBytes;
      const uint64_t light_at = keys_at + slots * (4 + 4 + 16);  // past the keys, the frames asked, the points
      ID3D12Resource* copy = gpu.Uav(slots * (4 + 8));
      const auto cache_bytes = [&]() {  // the slots' keys, then their light
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(copy, 0, ff7rt::probes::StateBuffer(), keys_at, slots * 4);
          list->CopyBufferRegion(copy, slots * 4, ff7rt::probes::StateBuffer(), light_at, slots * 8);
        });
        return gpu.ReadArray<uint32_t>(copy, slots * 3);
      };
      const auto stretch = [&](uint32_t frames, uint32_t first) {  // frames our scene does not fit
        for (uint32_t f = 0; f < frames; f += 8) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            for (uint32_t g = f; g < std::min(f + 8, frames); ++g) {
              ff7rt::gi::LightInputs li = in;
              li.frame = (first + g) & 0xFFFFu;
              li.fit = unfit->GetGPUVirtualAddress();
              ff7rt::probes::RecordBounceCache(list, li);
              ff7rt::probes::RecordPixelLight(list, li, 1, pixel_hits, screen_out->GetGPUVirtualAddress());
            }
            ff7rt::probes::RecordEnd(list);
          });
        }
      };
      // Each 64 x 64 tile's mean luminance over the pixels our scene holds (a window's sums over its counts).
      const uint32_t tiles_x = (width + 63) / 64, tiles_y = (height + 63) / 64;
      const auto tile_means = [&](const std::vector<float>& v) {
        std::vector<double> sum(size_t{tiles_x} * tiles_y, 0), n(sum.size(), 0);
        for (size_t p = 0; p < pixels; ++p)
          if (fits[p] && v[p * 4 + 3] > 0) {
            const size_t t = (p / width / 64) * tiles_x + (p % width) / 64;
            sum[t] += Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]) / v[p * 4 + 3];
            n[t] += 1;
          }
        for (size_t t = 0; t < sum.size(); ++t) sum[t] = n[t] >= 256 ? sum[t] / n[t] : -1;
        return sum;
      };
      const auto tile_rms = [&](const std::vector<double>& a, const std::vector<double>& b) {
        double s = 0;
        size_t n = 0;
        for (size_t t = 0; t < a.size(); ++t)
          if (a[t] > 1e-6 && b[t] > 1e-6) {
            const double d = (b[t] - a[t]) / a[t];
            s += d * d;
            ++n;
          }
        return n > 0 ? std::sqrt(s / n) : 0.0;
      };
      struct Through {
        uint32_t cells_before, cells_after;
        bool same;
        size_t keys_before, keys_after;
        double rest, after;
      };
      const auto through = [&](uint32_t first) {
        Through r{};
        const std::vector<double> a = tile_means(pixel_run(16, first, nullptr));
        const std::vector<double> b = tile_means(pixel_run(16, first + 16, nullptr));
        r.cells_before = bounce_cells();
        const std::vector<uint32_t> before = cache_bytes();
        stretch(300, first + 32);
        const std::vector<uint32_t> after = cache_bytes();
        r.same = before == after;
        for (uint64_t s = 0; s < slots; ++s) {
          r.keys_before += before[s] != 0;
          r.keys_after += after[s] != 0;
        }
        const std::vector<double> c = tile_means(pixel_run(16, first + 332, nullptr));
        r.cells_after = bounce_cells();
        r.rest = tile_rms(a, b);
        r.after = tile_rms(b, c);
        return r;
      };
      const Through now = through(30000);
      std::printf("the bounce cache through 300 frames our scene does not fit: its keys and light %s (%zu cells held "
                  "before, %zu after); %u cells live after the 16 frames before, %u after the 16 after; the tiles' "
                  "light %.2f%% apart (RMS) across the stretch, %.2f%% between two windows at rest\n",
                  now.same ? "the same" : "CHANGED", now.keys_before, now.keys_after, now.cells_before,
                  now.cells_after, 100 * now.after, 100 * now.rest);
      check(now.same, "the bounce cache changed while our scene did not fit the view");
      check(now.cells_before > 0 && std::fabs(double(now.cells_after) / now.cells_before - 1) <= 0.01,
            "the bounce cache's live cells moved more than 1% across a stretch our scene did not fit");
      check(now.after <= 1.25 * now.rest, "the RR form's ambient light after a stretch our scene did not fit is "
                                          "further from the light before it than two windows at rest");
      // Build 61's rule, the cache cleared and warmed under it first.
      ff7rt::probes::SetBounceCache(true, true, true);
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        ff7rt::probes::RecordBegin(list);
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::gi::LightInputs li = in;
        li.frame = 31000 & 0xFFFFu;
        ff7rt::probes::RecordBounceCache(list, li, true);
        ff7rt::probes::RecordEnd(list);
      });
      pixel_run(64, 31001, nullptr);
      const Through old = through(31065);
      std::printf("  with build 61's rule (aging by the game's frame count): its keys and light %s (%zu cells held "
                  "before, %zu after); %u cells live, then %u; the tiles' light %.2f%% apart across the stretch, %.2f%% "
                  "at rest\n",
                  old.same ? "the same" : "changed", old.keys_before, old.keys_after, old.cells_before, old.cells_after,
                  100 * old.after, 100 * old.rest);
      check(old.keys_after == 0, "build 61's rule kept cells through the stretch: the check above cannot see it");
      unfit->Release();
      copy->Release();
    }
    ff7rt::probes::SetBounceCache(false, true);  // the later parts without it
  }
  if (!lamp_checks && pixel_tag > 0) {
    const auto tag_frame = [&](uint32_t g) {
      gpu.Run([&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
        ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        ff7rt::probes::RecordBegin(list);
        list->SetDescriptorHeaps(1, &scene.heap);
        ff7rt::gi::LightInputs li = in;
        li.frame = (41000 + g) & 0xFFFFu;
        ff7rt::probes::RecordPixelTag(list, li, screen_out->GetGPUVirtualAddress());
        ff7rt::probes::RecordEnd(list);
      });
      return gpu.ReadArray<float>(screen_out, pixels * 4);
    };
    std::vector<double> mean(pixels, 0.0);
    for (uint32_t g = 0; g < pixel_tag; ++g) {
      const std::vector<float> v = tag_frame(g);
      for (size_t p = 0; p < pixels; ++p) mean[p] += v[p * 4] / pixel_tag;
    }
    constexpr uint32_t kT = 64;
    const uint32_t tx = (width + kT - 1) / kT, ty = (height + kT - 1) / kT;
    std::vector<double> tile(size_t{tx} * ty, 0.0);
    std::vector<uint32_t> tile_n(tile.size(), 0);
    for (uint32_t y = 0; y < height; ++y)
      for (uint32_t x = 0; x < width; ++x) {
        const size_t p = size_t{y} * width + x;
        if (!fits[p]) continue;
        tile[size_t{y / kT} * tx + x / kT] += mean[p];
        ++tile_n[size_t{y / kT} * tx + x / kT];
      }
    for (size_t t = 0; t < tile.size(); ++t) tile[t] /= std::max(1u, tile_n[t]);
    // [people][kind + 4 x hit]: flares and their light; lamp distances in bins.
    double flares[2][8] = {}, flare_light[2][8] = {}, all_light[2] = {}, all_n[2] = {};
    static const float kBins[] = {5, 10, 25, 50, 100, 200, 1e9};
    double lamp_bins[2][7] = {};
    for (uint32_t g = 0; g < pixel_tag; ++g) {
      const std::vector<float> v = tag_frame(g);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t p = size_t{y} * width + x;
          if (!fits[p]) continue;
          const int who = !facing.empty() && facing[p * 3 + 1] > 1.5f ? 1 : 0;
          const float* t = v.data() + p * 4;
          all_light[who] += t[0];
          all_n[who] += 1;
          const double tm = tile[size_t{y / kT} * tx + x / kT];
          if (!(tm > 0) || !(t[0] > 10 * tm)) continue;
          const int k = std::clamp(static_cast<int>(t[1] + 0.5f), 0, 7);
          flares[who][k] += 1;
          flare_light[who][k] += t[0];
          if ((k & 3) == 1) {
            int b = 0;
            while (t[3] > kBins[b]) ++b;
            lamp_bins[who][b] += 1;
          }
        }
    }
    static const char* kKinds[] = {"the sun", "the lamps", "the sky", "the cascades"};
    for (int who = 1; who >= 0; --who) {
      double n = 0, l = 0;
      for (int k = 0; k < 8; ++k) {
        n += flares[who][k];
        l += flare_light[who][k];
      }
      std::printf("  pixel tags, %s: %.3f%% of the pixel frames flare (past 10x their tile's mean), carrying %.1f%% of "
                  "the light\n",
                  who ? "the characters and props" : "the environment", 100 * n / std::max(1.0, all_n[who]),
                  100 * l / std::max(1e-9, all_light[who]));
      for (int k = 0; k < 8; ++k)
        if (flares[who][k] > 0)
          std::printf("    %s at hit %d: %.1f%% of the flares, %.1f%% of their light\n", kKinds[k & 3], k / 4 + 1,
                      100 * flares[who][k] / n, 100 * flare_light[who][k] / std::max(1e-9, l));
      double lamps = 0;
      for (int b = 0; b < 7; ++b) lamps += lamp_bins[who][b];
      if (lamps > 0)
        std::printf("    the lamps' flares by the brightest lamp's distance: <5 cm %.1f%%, 5-10 %.1f%%, 10-25 %.1f%%, "
                    "25-50 %.1f%%, 50-100 %.1f%%, 100-200 %.1f%%, farther %.1f%%\n",
                    100 * lamp_bins[who][0] / lamps, 100 * lamp_bins[who][1] / lamps, 100 * lamp_bins[who][2] / lamps,
                    100 * lamp_bins[who][3] / lamps, 100 * lamp_bins[who][4] / lamps, 100 * lamp_bins[who][5] / lamps,
                    100 * lamp_bins[who][6] / lamps);
    }
  }
  if (!lamp_checks && character_flares > 0) {
    const auto half = [](uint16_t h) {
      const uint32_t e = (h >> 10) & 31u, m = h & 1023u;
      const float v = e == 0 ? std::ldexp(static_cast<float>(m), -24)
                      : e == 31 ? 0.0f
                                : std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
      return (h & 0x8000u) ? -v : v;
    };
    const uint32_t pitch = sample.width();
    const std::vector<uint8_t> gb = ff7rt::test::ReadFile(argv6);
    // The characters' and props' pixels the tests' scene holds (kind 0, skin 1, hair 3: Unreal's shading models 3 and
    // 7, the hair sparkles of 2026-12-06), and every 16th of the environment's (kind 2: what RR keeps history of, the
    // noise it averages away; build 41's change leaves it alone).
    std::vector<uint32_t> who;
    std::vector<uint8_t> kind;
    for (size_t p = 0; p < pixels; ++p)
      if (fits[p] && !facing.empty() && facing[p * 3 + 1] > 1.5f) {
        who.push_back(static_cast<uint32_t>(p));
        const uint32_t model = p * 4 + 3 < gb.size() ? gb[p * 4 + 3] & 15u : 0u;
        kind.push_back(model == 3u ? 1 : model == 7u ? 3 : 0);
      } else if (fits[p] && p % 16 == 0) {
        who.push_back(static_cast<uint32_t>(p));
        kind.push_back(2);
      }
    std::printf("character flares: %zu pixels of characters and props (%zu skin, %zu hair), %zu of the environment's, "
                "%u frames each\n",
                static_cast<size_t>(std::count_if(kind.begin(), kind.end(), [](uint8_t k) { return k != 2; })),
                static_cast<size_t>(std::count(kind.begin(), kind.end(), 1)),
                static_cast<size_t>(std::count(kind.begin(), kind.end(), 3)),
                static_cast<size_t>(std::count(kind.begin(), kind.end(), 2)), character_flares);
    ID3D12QueryHeap* queries = nullptr;
    const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 3, 0};
    gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
    ID3D12Resource* stamps = gpu.Uav(3 * 8);
    UINT64 ticks = 1;
    gpu.queue()->GetTimestampFrequency(&ticks);
    struct Variant {
      const char* what;
      const char* file;
      uint32_t diag;  // PixelLightExtra's: 1 the hits' sun, 2 their lamps, 4 the sky, 8 the far field
      bool floor;
      bool white = false;  // each ray its own white noise (RecordPixelLight's details bit 6)
      uint32_t lookups = 0;  // the open directions apart, 4 x this many (details bits 22-25, build 41)
      uint32_t rays = 4;     // the character rays
      uint32_t contact = 0;  // details bits 26-27: 1 the environment's first hop meets the characters and props, 2 theirs
      uint32_t hits = 2;     // the hits a ray shades (the add-on's RrHits)
      uint32_t open_tests = 0;  // the directions asked whether they are open (details bits 28-31 x 4; 0: 2 x lookups)
      uint32_t more = 0;        // further details bits: kAddonDetail, the add-on's detail pixels (its DetailBits)
      bool characters_only = false;  // the characters alone in their pass, the props the environment's (build 54)
      uint32_t extra_hits = 0;  // the characters' own hits (the add-on's RrCharacterHits; 0: `hits`)
      bool bounce = false;      // the bounce cache (build 52; the add-on's BounceCache)
    };
    // The add-on's detail pixels (addon_passes.cpp, DetailBits, at the ini's defaults): RrDetailRays 2 (bits 2-5),
    // RrDetailNormal 0.95 (bits 8-15, 242; the tests' 0 is 0.8, fewer of them).
    constexpr uint32_t kAddonDetail = 2u << 2 | 242u << 8;
    const Variant variants[] = {{"as the add-on runs it", "game", 0, true},
                                {"each ray its own white noise (before build 40)", "white", 0, true, true},
                                {"without the floor", "nofloor", 0, false},
                                {"the hits' lamps off", "nolamps", 2, true},
                                {"the hits' sun off", "nosun", 1, true},
                                {"the sky off", "nosky", 4, true},
                                {"the far field off (past the first 100 cm)", "nofar", 8, true},
                                {"12 open directions apart, 3 rays (build 41)", "open12r3", 0, true, false, 3, 3},
                                {"8 open directions apart, 2 rays", "open8r2", 0, true, false, 2, 2},
                                {"12 open directions apart, 2 rays", "open12r2", 0, true, false, 3, 2},
                                {"16 open directions apart, 3 rays", "open16r3", 0, true, false, 4, 3},
                                {"12 open directions apart, 3 rays, white noise", "open12r3white", 0, true, true, 3, 3},
                                {"build 41's, the environment's contact (build 48)", "contact1", 0, true, false, 3, 3, 1},
                                {"build 41's, and the characters' contact (build 49)", "contact3", 0, true, false, 3, 3,
                                 3},
                                {"no contact, 12 lookups, 12 tests", "contact1l12t12", 0, true, false, 3, 3, 1, 2, 12},
                                {"contact, 12 lookups, 12 tests", "contact3l12t12", 0, true, false, 3, 3, 3, 2, 12},
                                {"contact, 12 lookups, 16 tests", "contact3l12t16", 0, true, false, 3, 3, 3, 2, 16},
                                {"contact, 8 lookups, 16 tests", "contact3l8t16", 0, true, false, 2, 3, 3, 2, 16},
                                {"contact, 8 lookups, 24 tests", "contact3l8t24", 0, true, false, 2, 3, 3, 2, 24},
                                {"contact, 8 lookups, 12 tests", "contact3l8t12", 0, true, false, 2, 3, 3, 2, 12},
                                {"contact, 4 lookups, 24 tests", "contact3l4t24", 0, true, false, 1, 3, 3, 2, 24},
                                // The add-on's own form (build 49's defaults, its detail pixels as DetailBits gives them),
                                // with its contact 3, 1 and 0 (session 82's steps) and with 12 tests.
                                {"the add-on's form (build 49)", "addon3", 0, true, false, 3, 3, 3, 2, 0, kAddonDetail},
                                {"the add-on's form, the environment's contact alone", "addon1", 0, true, false, 3, 3, 1, 2,
                                 0, kAddonDetail},
                                {"the add-on's form, no contact", "addon0", 0, true, false, 3, 3, 0, 2, 0, kAddonDetail},
                                {"the add-on's form, 12 tests", "addon3t12", 0, true, false, 3, 3, 3, 2, 12,
                                 kAddonDetail},
                                {"the add-on's form, the characters alone in their pass", "addon3chars", 0, true, false, 3,
                                 3, 3, 2, 0, kAddonDetail, true},
                                // Which pixels take the characters' pass (details bit 1: 500 a character's, 1000 a
                                // detail pixel's), with the props and without; the add-on's form without the contact
                                // and the floor, as the reference sees the scene (the environment alone), with the props
                                // and without (tools/props_reference.py).
                                {"which pixels: the characters and props", "kindall", 0, false, false, 3, 3, 3, 2, 0,
                                 kAddonDetail | 2u},
                                {"which pixels: the characters alone", "kindchars", 0, false, false, 3, 3, 3, 2, 0,
                                 kAddonDetail | 2u, true},
                                {"the add-on's form, no contact or floor", "addon0nf", 0, false, false, 3, 3, 0, 2, 0,
                                 kAddonDetail},
                                {"the add-on's form, no contact or floor, the characters alone", "addon0nfchars", 0, false,
                                 false, 3, 3, 0, 2, 0, kAddonDetail, true},
                                // Today's form (build 63's ini: one traced hit and the bounce cache, the characters'
                                // two, 3 rays, 12 lookups, the contact, the props as the environment) and its terms
                                // left out, for the hair sparkles (2026-12-06).
                                {"today's form (build 63)", "today", 0, true, false, 3, 3, 3, 1, 0, kAddonDetail, true, 2,
                                 true},
                                {"today's, the hits' sun off", "todaynosun", 1, true, false, 3, 3, 3, 1, 0, kAddonDetail,
                                 true, 2, true},
                                {"today's, the hits' lamps off", "todaynolamps", 2, true, false, 3, 3, 3, 1, 0,
                                 kAddonDetail, true, 2, true},
                                {"today's, the sky off", "todaynosky", 4, true, false, 3, 3, 3, 1, 0, kAddonDetail, true, 2,
                                 true},
                                {"today's, the far field off", "todaynofar", 8, true, false, 3, 3, 3, 1, 0, kAddonDetail,
                                 true, 2, true},
                                {"today's, without the floor", "todaynofloor", 0, false, false, 3, 3, 3, 1, 0,
                                 kAddonDetail, true, 2, true},
                                {"today's, without the bounce cache", "todaynocache", 0, true, false, 3, 3, 3, 1, 0,
                                 kAddonDetail, true, 2, false},
                                {"today's, each ray its own white noise", "todaywhite", 0, true, true, 3, 3, 3, 1, 0,
                                 kAddonDetail, true, 2, true}};
    if (!images.empty()) {  // which pixels the means below hold: 1 a character's or prop's, 2 skin, 3 the environment's
      std::vector<float> kinds(pixels * 3, 0.0f);
      for (size_t k = 0; k < who.size(); ++k)
        for (int c = 0; c < 3; ++c) kinds[size_t{who[k]} * 3 + c] = kind[k] == 3 ? 4.0f : kind[k] == 2 ? 3.0f : kind[k] == 1 ? 2.0f : 1.0f;
      WritePfm(images + "_flares_kind.pfm", width, height, kinds);
    }
    double game_sum = 0;
    for (const Variant& v : variants) {
      if (!flares_only.empty() && flares_only.find("," + std::string(v.file) + ",") == std::string::npos &&
          !(v.diag == 0 && v.floor && !v.white && v.lookups == 0))  // the add-on's form always: the ratios' base
        continue;
      const size_t n = who.size();
      std::vector<float> values(size_t{character_flares} * n);
      ff7rt::probes::SetBounceCache(v.bounce, true);
      bool ok = true;
      double ms = 0, extra_ms = 0;
      for (uint32_t f = 0; f < 32 + character_flares && ok; ++f) {
        std::vector<uint8_t> frame_out;
        ff7rt::gi::LightInputs gi = game_in;
        gi.frame = (61000 + f) & 0xFFFFu;
        ok = sample.Run(sample.shader(), &frame_out, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::probes::RecordBegin(list);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
          struct Between {
            ID3D12GraphicsCommandList* list;
            ID3D12QueryHeap* queries;
          } between = {list, queries};
          ff7rt::probes::RecordPixelLight(
              list, gi, 1, v.hits, 0, v.rays, 3, v.floor,
              v.diag << 16 | (v.white ? 0x40u : 0u) | v.lookups << 22 | v.contact << 26 | (v.open_tests / 4) << 28 |
                  v.more,
              [](void* c) {
                auto* b = static_cast<Between*>(c);
                b->list->EndQuery(b->queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
              },
              &between, v.extra_hits, v.characters_only);
          ff7rt::compute::UavBarrier(list);
          list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 2);
          if (v.floor) ff7rt::probes::RecordFloor(list, gi, f == 0);
          ff7rt::probes::RecordEnd(list);
          list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 3, stamps, 0);
        });
        if (!ok) std::printf("  %s: %s\n", v.what, error.c_str());
        if (!ok || f < 32) continue;
        const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 3);
        ms += static_cast<double>(t[2] - t[0]) * 1000.0 / static_cast<double>(ticks) / character_flares;
        extra_ms += static_cast<double>(t[2] - t[1]) * 1000.0 / static_cast<double>(ticks) / character_flares;
        frame_out = sample.UavTexels(1);  // B
        float* row = values.data() + size_t{f - 32} * n;
        for (size_t k = 0; k < n; ++k) {
          const size_t p = who[k], q = ((p / width) * pitch + p % width) * 8;
          uint16_t h[4] = {};
          if (q + 8 <= frame_out.size()) memcpy(h, frame_out.data() + q, 8);
          row[k] = static_cast<float>(Luminance(half(h[0]), half(h[1]), half(h[2])));
        }
      }
      if (!ok) continue;
      // Per pixel: its median over the frames, its mean, its spread; per pixel frame its ratio to that median.
      double past[4][3] = {}, light_past4[4] = {}, light_sum[4] = {}, frames_n[4] = {};
      std::vector<double> noise[4];
      std::vector<float> share4(images.empty() ? 0 : pixels * 3, 0.0f), spread(share4.size(), 0.0f),
          means(share4.size(), 0.0f);
      std::vector<float> column(character_flares);
      double all_mean = 0;  // the characters' and props' (the environment's pixels apart)
      size_t counted = 0;
      for (size_t k = 0; k < n; ++k)
        if (kind[k] != 2) {
          ++counted;
          for (uint32_t f = 0; f < character_flares; ++f) all_mean += values[size_t{f} * n + k];
        }
      all_mean /= std::max<double>(1.0, double(counted) * character_flares);
      const double floor_level = 0.02 * all_mean;  // a pixel's median below a fiftieth of the mean counts as that
      for (size_t k = 0; k < n; ++k) {
        for (uint32_t f = 0; f < character_flares; ++f) column[f] = values[size_t{f} * n + k];
        std::vector<float> sorted = column;
        std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
        const double med = std::max<double>(sorted[sorted.size() / 2], floor_level);
        double sum = 0, sq = 0;
        uint32_t over4 = 0;
        for (float x : column) {
          sum += x;
          sq += double(x) * x;
          for (int t = 0; t < 4; ++t) {
            if ((t == 0 && kind[k] == 2) || (t > 0 && kind[k] != t)) continue;
            if (x > 2 * med) past[t][0] += 1;
            if (x > 4 * med) {
              past[t][1] += 1;
              light_past4[t] += x - med;
            }
            if (x > 8 * med) past[t][2] += 1;
            light_sum[t] += x;
            frames_n[t] += 1;
          }
          over4 += x > 4 * med;
        }
        const double mean = sum / character_flares;
        const double deviation = std::sqrt(std::max(0.0, sq / character_flares - mean * mean));
        if (kind[k] != 2) noise[0].push_back(deviation / std::max(mean, floor_level));
        if (kind[k] != 0) noise[kind[k]].push_back(deviation / std::max(mean, floor_level));
        if (!share4.empty())
          for (int c = 0; c < 3; ++c) {
            share4[size_t{who[k]} * 3 + c] = static_cast<float>(over4) / character_flares;
            spread[size_t{who[k]} * 3 + c] = static_cast<float>(deviation / std::max(mean, floor_level));
            means[size_t{who[k]} * 3 + c] = static_cast<float>(mean);
          }
      }
      const double total = light_sum[0] / std::max(1.0, frames_n[0]) * double(n);
      if (v.diag == 0 && v.floor && !v.white && v.lookups == 0) game_sum = total;
      std::printf("  %s: the characters' light %.4fx the add-on's; the pixel light pass %.3f ms (the characters' and "
                  "detail pixels' own %.3f)\n",
                  v.what, game_sum > 0 ? total / game_sum : 0.0, ms, extra_ms);
      for (int t = 0; t < 4; ++t)
        std::printf("    %s: pixel frames past 2x their median %.3f%%, 4x %.3f%%, 8x %.3f%%; the light past 4x %.1f%%; "
                    "each pixel's noise %.3f at the median, %.3f at the 90th, %.3f at the 99th\n",
                    t == 0 ? "all of them" : t == 1 ? "skin" : t == 2 ? "the environment" : "hair",
                    100 * past[t][0] / std::max(1.0, frames_n[t]),
                    100 * past[t][1] / std::max(1.0, frames_n[t]), 100 * past[t][2] / std::max(1.0, frames_n[t]),
                    100 * light_past4[t] / std::max(1e-9, light_sum[t]), Percentile(noise[t], 0.5),
                    Percentile(noise[t], 0.9), Percentile(noise[t], 0.99));
      if (!share4.empty()) {
        WritePfm(images + "_flares_" + v.file + ".pfm", width, height, share4);
        WritePfm(images + "_spread_" + v.file + ".pfm", width, height, spread);
        WritePfm(images + "_mean_" + v.file + ".pfm", width, height, means);
      }
    }
    ff7rt::probes::SetBounceCache(false, true);  // the later parts without it
  }
  // "ReSTIR GI for the RR form" (docs/plan.md, stage 6): its steps (A: the reservoir and shading alone, which must be
  // the RR form's light; B: temporal reuse; C: and spatial; C without the permutation), each from a fresh buffer over
  // --restir frames: the light against the reference (check 1), each frame's noise over 32 frames, floored at a tenth
  // of its 64 px tile's (check 2; the characters and props apart), its independence (check 3) and its cost (check 4).
  if (!lamp_checks && (restir_frames > 0 || restir_long > 0 || restir_trace > 0 || guided_frames > 0)) {
    const auto restir_run = [&](const ff7rt::probes::RestirSettings& rs, uint32_t frames, uint32_t first,
                                std::vector<std::vector<float>>* each, bool keep = false) {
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
            li.frame = (first + g) & 0xFFFFu;
            ff7rt::probes::RestirSettings now = rs;
            now.fresh = rs.fresh || (g == 0 && !keep);
            ff7rt::probes::RecordRestir(list, li, now, screen_out->GetGPUVirtualAddress());
          }
          ff7rt::probes::RecordEnd(list);
        });
        if (each != nullptr) each->push_back(gpu.ReadArray<float>(screen_out, pixels * 4));
      }
      return each != nullptr ? std::vector<float>() : gpu.ReadArray<float>(screen_out, pixels * 4);
    };
    // Each pixel's deviation over the frames over the larger of its mean and a tenth of its 64 px tile's mean, at the
    // median and 90th percentile, on the pixels the tests' scene holds; the characters and props apart.
    const auto pixel_noise = [&](const char* what, const std::vector<std::vector<float>>& frames) {
      const double n = static_cast<double>(frames.size());
      std::vector<double> mean(pixels, 0.0), sq(pixels, 0.0);
      for (const auto& v : frames)
        for (size_t p = 0; p < pixels; ++p) {
          const double l = v[p * 4 + 3] > 0 ? Luminance(v[p * 4] / v[p * 4 + 3], v[p * 4 + 1] / v[p * 4 + 3],
                                                        v[p * 4 + 2] / v[p * 4 + 3])
                                            : 0.0;
          mean[p] += l / n;
          sq[p] += l * l / n;
        }
      constexpr uint32_t kT = 64;
      const uint32_t tx = (width + kT - 1) / kT, ty = (height + kT - 1) / kT;
      std::vector<double> tile(size_t{tx} * ty, 0.0);
      std::vector<uint32_t> tile_n(tile.size(), 0);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t p = size_t{y} * width + x;
          if (!fits[p]) continue;
          tile[size_t{y / kT} * tx + x / kT] += mean[p];
          ++tile_n[size_t{y / kT} * tx + x / kT];
        }
      std::vector<double> all, people;
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t p = size_t{y} * width + x, t = size_t{y / kT} * tx + x / kT;
          const double tm = tile[t] / std::max(1u, tile_n[t]);
          if (!fits[p] || !(tm > 0)) continue;
          const double d = std::sqrt(std::max(0.0, sq[p] - mean[p] * mean[p])) / std::max(mean[p], 0.1 * tm);
          all.push_back(d);
          if (!facing.empty() && facing[p * 3 + 1] > 1.5f) people.push_back(d);
        }
      std::printf("  %s: each frame's noise (%zu frames) %.3f at the median, %.3f at the 90th percentile; the characters "
                  "and props (%zu pixels) %.3f, %.3f\n",
                  what, frames.size(), Percentile(all, 0.5), Percentile(all, 0.9), people.size(), Percentile(people, 0.5),
                  Percentile(people, 0.9));
    };
    struct RestirVariant {
      const char* what;
      ff7rt::probes::RestirSettings settings;
    };
    ff7rt::probes::RestirSettings no_reuse;
    no_reuse.hits = pixel_hits;
    no_reuse.spatial = 0;
    no_reuse.m_cap = 0;
    ff7rt::probes::RestirSettings temporal = no_reuse;
    temporal.m_cap = 8;
    ff7rt::probes::RestirSettings both = temporal;
    both.spatial = 2;
    ff7rt::probes::RestirSettings unpermuted = both;
    unpermuted.permute = false;
    ff7rt::probes::RestirSettings long_history = both;
    long_history.m_cap = 20;
    ff7rt::probes::RestirSettings more_spatial = both;
    more_spatial.spatial = 4;
    const RestirVariant restir_variants[] = {
        {"ReSTIR GI step A (the reservoir alone: the RR form's light)", no_reuse},
        {"ReSTIR GI step B (temporal reuse, M to 8, permuted)", temporal},
        {"ReSTIR GI step C (temporal and 2 spatial fed back, a visibility ray each)", both},
        {"ReSTIR GI step C without the permutation", unpermuted},
        {"ReSTIR GI step C with M to 20", long_history},
        {"ReSTIR GI step C with 4 spatial", more_spatial},
    };
    // The long run: the light over the N frames against the reference, then over the next 32 frames on the same
    // history its noise and its excess: the share of the reference's pixels at more than 8x the reference in a frame
    // (fireflies and halos alike) and in at least half the 32 frames (what stays: a halo).
    if (guided_frames > 0) {
      // Mode 0 the plain rays, 1 the guided rays, 2 the plain rays with --character-rays on the characters and props.
      const auto record = [&](ID3D12GraphicsCommandList* list, const ff7rt::gi::LightInputs& li, int mode, bool fresh) {
        if (mode == 1)
          ff7rt::probes::RecordPixelGuided(list, li, fresh, screen_out->GetGPUVirtualAddress());
        else
          ff7rt::probes::RecordPixelLight(list, li, 1, 2, screen_out->GetGPUVirtualAddress(),
                                          mode == 2 ? character_rays : 0, mode == 3 ? character_reach : 0);
      };
      const auto run = [&](int guided, uint32_t frames, uint32_t first, std::vector<std::vector<float>>* each,
                           bool keep) {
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
              li.frame = (first + g) & 0xFFFFu;
              record(list, li, guided, g == 0 && !keep);
            }
            ff7rt::probes::RecordEnd(list);
          });
          if (each != nullptr) each->push_back(gpu.ReadArray<float>(screen_out, pixels * 4));
        }
        return each != nullptr ? std::vector<float>() : gpu.ReadArray<float>(screen_out, pixels * 4);
      };
      // The light the flares carry: a pixel frame past 10x its 64 px tile's mean (over these frames).
      const auto flares = [&](const char* what, const std::vector<std::vector<float>>& frames) {
        std::vector<double> mean(pixels, 0.0);
        for (const auto& v : frames)
          for (size_t p = 0; p < pixels; ++p)
            if (v[p * 4 + 3] > 0) mean[p] += Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]) / v[p * 4 + 3];
        constexpr uint32_t kT = 64;
        const uint32_t tx = (width + kT - 1) / kT, ty = (height + kT - 1) / kT;
        std::vector<double> tile(size_t{tx} * ty, 0.0);
        std::vector<uint32_t> tile_n(tile.size(), 0);
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t p = size_t{y} * width + x;
            if (!fits[p]) continue;
            tile[size_t{y / kT} * tx + x / kT] += mean[p];
            tile_n[size_t{y / kT} * tx + x / kT] += static_cast<uint32_t>(frames.size());
          }
        for (size_t t = 0; t < tile.size(); ++t) tile[t] /= std::max(1u, tile_n[t]);
        double all[2] = {}, hot[2] = {}, n[2] = {}, hot_n[2] = {};
        // The characters' and props' by Unreal's shading model (G-buffer B's alpha, its low 4 bits).
        static const std::vector<uint8_t> gbuffer_b_bytes = ff7rt::test::ReadFile(argv6);
        double m_n[16] = {}, m_hot_n[16] = {}, m_all[16] = {}, m_hot[16] = {};
        for (const auto& v : frames)
          for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x) {
              const size_t p = size_t{y} * width + x;
              if (!fits[p] || !(v[p * 4 + 3] > 0)) continue;
              const int who = !facing.empty() && facing[p * 3 + 1] > 1.5f ? 1 : 0;
              const double l = Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]) / v[p * 4 + 3];
              const double tm = tile[size_t{y / kT} * tx + x / kT];
              all[who] += l;
              n[who] += 1;
              const uint32_t model = p * 4 + 3 < gbuffer_b_bytes.size() ? gbuffer_b_bytes[p * 4 + 3] & 15u : 0u;
              if (who == 1) {
                m_all[model] += l;
                m_n[model] += 1;
              }
              if (tm > 0 && l > 10 * tm) {
                hot[who] += l;
                hot_n[who] += 1;
                if (who == 1) {
                  m_hot[model] += l;
                  m_hot_n[model] += 1;
                }
              }
            }
        std::printf("  %s: the flares (past 10x their tile's mean) %.3f%% of the pixel frames carrying %.1f%% of the light; "
                    "the characters and props %.3f%%, %.1f%%\n",
                    what, 100 * hot_n[0] / std::max(1.0, n[0]), 100 * hot[0] / std::max(1e-9, all[0]),
                    100 * hot_n[1] / std::max(1.0, n[1]), 100 * hot[1] / std::max(1e-9, all[1]));
        for (int m = 0; m < 16; ++m)
          if (m_n[m] > 1000 * frames.size() / 64.0)
            std::printf("    the characters' and props' shading model %d: %.0f pixels, flares %.3f%% of their frames "
                        "carrying %.1f%% of their light\n",
                        m, m_n[m] / frames.size(), 100 * m_hot_n[m] / m_n[m], 100 * m_hot[m] / std::max(1e-9, m_all[m]));
      };
      for (int guided = 0; guided < 4; ++guided) {
        if (guided == 3 && character_reach == 0) break;
        char mode_name[96];
        if (guided == 3)
          std::snprintf(mode_name, sizeof(mode_name), "the characters' far field from the cascades past %.0f cm",
                        25.0 * (1u << (character_reach - 1)));
        else
          std::snprintf(mode_name, sizeof(mode_name), "the plain rays, %u on the characters", character_rays);
        const char* what = guided == 1 ? "the guided rays" : guided >= 2 ? mode_name : "the plain rays";
        char line[160];
        std::snprintf(line, sizeof(line), "%s over %u frames", what, guided_frames);
        const std::vector<float> long_light = run(guided, guided_frames, 43000, nullptr, false);
        fitting_report(line, long_light, false);
        // On the characters and props alone, and the environment: the sum of ours over the reference's, at the
        // reference's pixels; the characters by Unreal's shading model too.
        {
          static const std::vector<uint8_t> gb = ff7rt::test::ReadFile(argv6);
          double ours[2] = {}, theirs[2] = {}, m_ours[16] = {}, m_theirs[16] = {};
          for (uint32_t j = 0; j < ref_h; ++j)
            for (uint32_t i = 0; i < ref_w; ++i) {
              const float* r = ref.data() + (size_t{j} * ref_w + i) * 4;
              const size_t p = size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
              const float* v = long_light.data() + p * 4;
              if (r[3] <= 0 || v[3] <= 0 || !fits[p]) continue;
              const int who = !facing.empty() && facing[p * 3 + 1] > 1.5f ? 1 : 0;
              const double o = Luminance(v[0], v[1], v[2]) / v[3], t = Luminance(r[0], r[1], r[2]) / r[3];
              ours[who] += o;
              theirs[who] += t;
              if (who == 1) {
                const uint32_t m = p * 4 + 3 < gb.size() ? gb[p * 4 + 3] & 15u : 0u;
                m_ours[m] += o;
                m_theirs[m] += t;
              }
            }
          std::printf("  %s: over the reference, the environment %.3f, the characters and props %.3f (models: 1 %.3f, "
                      "3 skin %.3f, 7 hair %.3f, 8 cloth %.3f)\n",
                      what, ours[0] / std::max(1e-9, theirs[0]), ours[1] / std::max(1e-9, theirs[1]),
                      m_ours[1] / std::max(1e-9, m_theirs[1]), m_ours[3] / std::max(1e-9, m_theirs[3]),
                      m_ours[7] / std::max(1e-9, m_theirs[7]), m_ours[8] / std::max(1e-9, m_theirs[8]));
        }
        run(guided, 16, 45000, nullptr, false);  // the guides built
        std::vector<std::vector<float>> each;
        run(guided, 64, 45016, &each, true);
        pixel_noise(what, each);
        flares(what, each);
        independence(what, each);
        if (!gbv) {
          ID3D12QueryHeap* q = nullptr;
          const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
          gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&q));
          ID3D12Resource* st = gpu.Uav(16);
          UINT64 ticks = 1;
          gpu.queue()->GetTimestampFrequency(&ticks);
          std::vector<double> ms;
          for (int round = 0; round < 6; ++round) {
            gpu.Run([&](ID3D12GraphicsCommandList* list) {
              ff7rt::probes::RecordBegin(list);
              list->SetDescriptorHeaps(1, &scene.heap);
              list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 0);
              for (uint32_t g = 0; g < 16; ++g) {
                ff7rt::gi::LightInputs li = in;
                li.frame = (47000 + round * 16 + g) & 0xFFFFu;
                record(list, li, guided, false);
              }
              list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 1);
              ff7rt::probes::RecordEnd(list);
              list->ResolveQueryData(q, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, st, 0);
            });
            const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(st, 2);
            if (round > 0) ms.push_back(static_cast<double>(t[1] - t[0]) * 1000.0 / ticks / 16);
          }
          std::printf("  %s: %.3f ms a frame\n", what, Percentile(ms, 0.5));
          st->Release();
          q->Release();
        }
      }
    }
    if (restir_trace > 0) {
      const auto half = [](uint32_t h) {
        const uint32_t e = (h >> 10) & 31u, m = h & 1023u, sign = (h >> 15) & 1u;
        float v = e == 0 ? std::ldexp(static_cast<float>(m), -24)
                  : e == 31 ? (m ? NAN : INFINITY)
                            : std::ldexp(static_cast<float>(m | 1024u), static_cast<int>(e) - 25);
        return sign ? -v : v;
      };
      struct Res {
        float y[3], light[3], m, w, distance;
        uint32_t ny;
      };
      const auto load = [&](const std::vector<uint8_t>& b, uint32_t array, size_t p) {
        const uint8_t* at = b.data() + 144 + (size_t{array} * pixels + p) * 32;
        uint32_t u[8];
        memcpy(u, at, 32);
        Res r;
        for (int c = 0; c < 3; ++c) memcpy(&r.y[c], &u[c], 4);
        r.ny = u[3];
        r.light[0] = half(u[4] & 0xFFFF);
        r.light[1] = half(u[4] >> 16);
        r.light[2] = half(u[5] & 0xFFFF);
        r.m = half(u[5] >> 16);
        memcpy(&r.w, &u[6], 4);
        r.distance = half(u[7] & 0xFFFF) * 100;
        return r;
      };
      std::vector<float> shaded;  // the frame's E / pi a pixel (rgba, a the count)
      const auto frame_of = [&](uint32_t g) {
        gpu.Run([&](ID3D12GraphicsCommandList* list) {
          list->CopyBufferRegion(screen_out, 0, zeros, 0, pixels * 16);
          ff7rt::compute::Transition(list, screen_out, D3D12_RESOURCE_STATE_COPY_DEST,
                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
          ff7rt::probes::RecordBegin(list);
          list->SetDescriptorHeaps(1, &scene.heap);
          ff7rt::gi::LightInputs li = in;
          li.frame = (39000 + g) & 0xFFFFu;
          ff7rt::probes::RestirSettings now = both;
          now.fresh = g == 0;
          ff7rt::probes::RecordRestir(list, li, now, screen_out->GetGPUVirtualAddress());
          ff7rt::probes::RecordEnd(list);
        });
        shaded = gpu.ReadArray<float>(screen_out, pixels * 4);
        return gpu.Read(ff7rt::probes::RestirBuffer(), 144 + pixels * 64);
      };
      uint32_t found = UINT32_MAX;
      size_t at = 0;
      for (uint32_t g = 0; g < restir_trace && found == UINT32_MAX; ++g) {
        const std::vector<uint8_t> b = frame_of(g);
        double most = 0;
        for (size_t p = 0; p < pixels; ++p) {
          const double v = Luminance(shaded[p * 4], shaded[p * 4 + 1], shaded[p * 4 + 2]);
          if (v > most) {
            most = v;
            at = p;
          }
        }
        if (g % 25 == 0) std::printf("  trace: frame %u, the most E / pi %.3g at %zu, %zu\n", g, most, at % width, at / width);
        if (most > 1e5) found = g;
      }
      if (found != UINT32_MAX) {
        std::printf("  trace: past 1e6 at frame %u, pixel %zu, %zu\n", found, at % width, at / width);
        for (uint32_t g = 0; g <= found; ++g) {
          const std::vector<uint8_t> b = frame_of(g);
          if (g + 40 < found) continue;
          for (uint32_t array = 0; array < 2; ++array) {
            const Res r = load(b, array, at);
            std::printf("  trace %u %s: y %.1f %.1f %.1f ny %08x light %.4g %.4g %.4g M %.1f W %.4g dist %.0f E/pi %.4g\n",
                        g, array == 0 ? "temporal" : "spatial ", r.y[0], r.y[1], r.y[2], r.ny, r.light[0], r.light[1],
                        r.light[2], r.m, r.w, r.distance,
                        Luminance(shaded[at * 4], shaded[at * 4 + 1], shaded[at * 4 + 2]));
          }
        }
      }
    }
    if (restir_long > 0) {
      ff7rt::probes::RestirSettings spatial_only = both;
      spatial_only.m_cap = 0;
      const RestirVariant long_variants[] = {{"ReSTIR GI step A (no reuse)", no_reuse},
                                             {"ReSTIR GI step B (temporal alone)", temporal},
                                             {"ReSTIR GI spatial alone", spatial_only},
                                             {"ReSTIR GI step C", both},
                                             {"ReSTIR GI step C without the permutation", unpermuted}};
      for (const RestirVariant& v : long_variants) {
        char what[160];
        std::snprintf(what, sizeof(what), "%s over %u frames", v.what, restir_long);
        const std::vector<float> long_mean = restir_run(v.settings, restir_long, 37000, nullptr);
        fitting_report(what, long_mean, false);
        if (!restir_dump.empty()) {
          std::vector<float> rgb(pixels * 3, 0.0f);
          for (size_t p = 0; p < pixels; ++p)
            if (long_mean[p * 4 + 3] > 0)
              for (int c = 0; c < 3; ++c) rgb[p * 3 + c] = long_mean[p * 4 + c] / long_mean[p * 4 + 3];
          const char* name = v.settings.spatial == 0 ? (v.settings.m_cap == 0 ? "_mean_a.pfm" : "_mean_b.pfm")
                             : v.settings.m_cap == 0 ? "_mean_spatial.pfm"
                             : v.settings.permute    ? "_mean_c.pfm"
                                                     : "_mean_c_unpermuted.pfm";
          WritePfm(restir_dump + name, width, height, rgb);
        }
        std::vector<std::vector<float>> each;
        restir_run(v.settings, 32, 37000 + restir_long, &each, true);
        std::snprintf(what, sizeof(what), "%s, the 32 frames after %u", v.what, restir_long);
        pixel_noise(what, each);
        std::vector<float> sum(pixels * 4, 0.0f);
        for (const auto& f : each)
          for (size_t i = 0; i < sum.size(); ++i) sum[i] += f[i];
        fitting_report(what, sum, false);
        std::vector<uint32_t> over(size_t{ref_w} * ref_h, 0);
        std::vector<double> frame_share;
        size_t seen = 0;
        for (const auto& f : each) {
          size_t n = 0, hot = 0;
          for (uint32_t j = 0; j < ref_h; ++j)
            for (uint32_t i = 0; i < ref_w; ++i) {
              const float* r = ref.data() + (size_t{j} * ref_w + i) * 4;
              const size_t p = size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
              const float* x = f.data() + p * 4;
              if (r[3] <= 0 || x[3] <= 0 || !fits[p]) continue;
              const double rl = Luminance(r[0], r[1], r[2]) / r[3], xl = Luminance(x[0], x[1], x[2]) / x[3];
              ++n;
              if (rl > 0 && xl > 8 * rl) {
                ++hot;
                ++over[size_t{j} * ref_w + i];
              }
            }
          frame_share.push_back(n > 0 ? static_cast<double>(hot) / n : 0.0);
          seen = n;
        }
        size_t stays = 0;
        for (uint32_t c : over) stays += c >= 16 ? 1 : 0;
        std::printf("  %s: past 8x the reference in a frame %.3f%% of %zu pixels at the median, %.3f%% at the most; in "
                    "at least 16 of the 32 frames %.3f%%\n",
                    what, 100 * Percentile(frame_share, 0.5), seen, 100 * Percentile(frame_share, 1.0),
                    seen > 0 ? 100.0 * stays / seen : 0.0);
        if (!restir_dump.empty()) {
          std::vector<float> rgb(pixels * 3, 0.0f);
          for (size_t p = 0; p < pixels; ++p)
            if (each[0][p * 4 + 3] > 0)
              for (int c = 0; c < 3; ++c) rgb[p * 3 + c] = each[0][p * 4 + c] / each[0][p * 4 + 3];
          const char* name = v.settings.spatial == 0 ? (v.settings.m_cap == 0 ? "_a.pfm" : "_b.pfm")
                             : v.settings.m_cap == 0 ? "_spatial.pfm"
                             : v.settings.permute    ? "_c.pfm"
                                                     : "_c_unpermuted.pfm";
          WritePfm(restir_dump + name, width, height, rgb);
        }
      }
    }
    for (const RestirVariant& v : restir_variants) {
      if (restir_long > 0 || restir_frames == 0) break;
      fitting_report(v.what, restir_run(v.settings, restir_frames, 31000, nullptr), false);
      std::vector<std::vector<float>> each;
      restir_run(v.settings, 32 + 16, 33000, &each);  // 16 frames for the history to build, then 32 read
      each.erase(each.begin(), each.begin() + 16);
      pixel_noise(v.what, each);
      independence(v.what, each);
      if (!gbv) {
        ID3D12QueryHeap* q = nullptr;
        const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
        gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&q));
        ID3D12Resource* st = gpu.Uav(16);
        UINT64 ticks = 1;
        gpu.queue()->GetTimestampFrequency(&ticks);
        std::vector<double> ms;
        for (int round = 0; round < 6; ++round) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            ff7rt::probes::RecordBegin(list);
            list->SetDescriptorHeaps(1, &scene.heap);
            list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 0);
            for (uint32_t g = 0; g < 16; ++g) {
              ff7rt::gi::LightInputs li = in;
              li.frame = (35000 + round * 16 + g) & 0xFFFFu;
              ff7rt::probes::RecordRestir(list, li, v.settings, screen_out->GetGPUVirtualAddress());
            }
            list->EndQuery(q, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(q, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, st, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(st, 2);
          if (round > 0) ms.push_back(static_cast<double>(t[1] - t[0]) * 1000.0 / ticks / 16);
        }
        std::printf("  %s: %.3f ms a frame\n", v.what, Percentile(ms, 0.5));
        st->Release();
        q->Release();
      }
    }
  }
  // Stage 6's reflections offline (--reflections <prefix>; docs/plan.md, stage 6, "Our reflections, offline",
  // "Reflections at budget"), the cascades converged: our R (src/reflections.hlsl) as the composite would show it, R x
  // the game's specular factor at the reference's pixels (gi_reference.hlsl, Factor), pre-exposed, float32 rgb a
  // reference pixel in rows of ref_w, <prefix>_<name>.bin, for tools/specular_compare.py against the specular
}

}  // namespace ff7rt::probes_test
