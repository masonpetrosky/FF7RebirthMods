// Split module of probes_test.cpp: --lamps checks (stage 5 "Lamps", night light, grid, marks, cost).
// SPDX-License-Identifier: MIT

#include "probes_test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ff7rt::probes_test {

int RunProbesLampChecks(Context& ctx) {
  auto& scene = ctx.scene;
  auto& gpu = ctx.gpu;
  auto& check = ctx.check;
  auto& in = ctx.in;
  auto& every = ctx.every;
  auto& game_schedule = ctx.game_schedule;
  const uint32_t width = ctx.width, height = ctx.height;
  const size_t pixels = ctx.pixels;
  const uint32_t ref_w = ctx.ref_w, ref_h = ctx.ref_h;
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
  const auto& fits = ctx.fits;
  const char* const argv2 = ctx.argv2;
  const auto& gbuffer_c = ctx.gbuffer_c;
  const auto& ssr_capture = ctx.ssr_capture;
  const auto& view = ctx.view;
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
  const auto& place_gathered = ctx.place_gathered;
  const auto& gather_light = ctx.gather_light;
  const auto& screen_settings = ctx.screen_settings;
  const auto& screen_steadiness = ctx.screen_steadiness;
  const auto& screen_noise_by_tile = ctx.screen_noise_by_tile;
  const auto& screen_cost = ctx.screen_cost;
  const auto& screen_light = ctx.screen_light;
  const auto& fallback_share = ctx.fallback_share;
  const auto& tiles_of = ctx.tiles_of;
  const auto& independence = ctx.independence;
  const auto& fitting_report = ctx.fitting_report;
  const auto& against_gather = ctx.against_gather;
  const auto& as_composite = ctx.as_composite;
  const auto& ao_converged = ctx.ao_converged;
  const auto& pso = ctx.pso;
  const auto& bind_test = ctx.bind_test;
  const auto& finish = ctx.finish;
  (void)scene; (void)gpu; (void)check; (void)in; (void)every; (void)game_schedule;
  (void)width; (void)height; (void)pixels; (void)ref_w; (void)ref_h; (void)camera; (void)pre; (void)translated_camera; (void)pre_exposure;
  (void)frame; (void)lamp_address; (void)lamp_count; (void)ref_lamp_address; (void)ref_lamp_count; (void)gbuffer_c_address;
  (void)out; (void)zeros; (void)ao_out; (void)paths_pso; (void)paths_one_pso; (void)test_root; (void)error;
  (void)gbv; (void)images; (void)lamps_dir; (void)lamp_copies; (void)gather; (void)gather_hits;
  (void)screen_frames; (void)screen_diagnosis; (void)screen_dump;
  (void)fits; (void)argv2; (void)gbuffer_c; (void)ssr_capture; (void)view; (void)ref; (void)ref_one; (void)light; (void)one_light;
  (void)day_lamps; (void)load_lamps; (void)update; (void)sample_light; (void)probe_census; (void)run_reference;
  (void)gather_raw; (void)place_gathered; (void)gather_light; (void)screen_settings; (void)screen_steadiness; (void)screen_noise_by_tile;
  (void)screen_cost; (void)screen_light; (void)fallback_share; (void)tiles_of; (void)independence;
  (void)fitting_report; (void)against_gather; (void)as_composite; (void)ao_converged; (void)pso; (void)bind_test;
  (void)finish;
    // Kalm's lamps from its light draws' uniforms.
    std::vector<ff7rt::lamps::Lamp> lamps = load_lamps(lamps_dir);
    std::printf("the lamps: %zu from %s\n", lamps.size(), lamps_dir.c_str());
    for (const auto& l : lamps) {
      double d = 0;
      for (int a = 0; a < 3; ++a) d += (l.position[a] - camera[a]) * (l.position[a] - camera[a]);
      std::printf("  %s %.0f cm from the camera, radius %.0f cm, colour %.0f %.0f %.0f, source %.0f cm\n",
                  l.spot_cos > -2 ? "a spot" : "a point light", std::sqrt(d), 1 / l.inv_radius, l.color[0],
                  l.color[1], l.color[2], l.source_radius);
    }
    check(lamps.size() == 7, "Kalm's capture does not give its 7 lamps");
    const auto upload = [&](const std::vector<ff7rt::lamps::Lamp>& given) {
      lamp_count = static_cast<uint32_t>(given.size());
      lamp_address = ff7rt::probes::UploadLamps(given.data(), lamp_count);
    };
    const auto fresh_probes = [&]() {
      ff7rt::probes::Shutdown();
      if (ff7rt::probes::Initialize(gpu.device, ff7rt::probes::kProbes, ff7rt::probes::kMaxRays, &error)) return true;
      std::printf("the probes: %s\n", error.c_str());
      return false;
    };
    const ff7rt::gi::LightInputs day = in;
    // 2. The light: Kalm at night, the lamps alone, the probes converged and the reference with the same lamps.
    for (float& c : in.sun_color) c = 0;
    in.sky_on = false;
    if (!fresh_probes()) return 2;
    upload(lamps);
    update(every, 256, camera);
    probe_census("at night, the lamps alone, converged");
    // Where the light of a probe update comes from (reported): one more frame of every probe, its turned rays'
    // radiance (the Rays buffer, float4 radiance and signed distance a ray, the fixed rays after each probe's turned
    // ones): how unevenly it is spread, the share of the sum the brightest 1% and 0.1% of the rays carry.
    {
      update(every, 1, camera);
      const uint32_t probes_traced = ff7rt::probes::UpdatedCount(every), stride = every.rays + ff7rt::probes::kFixedRays;
      const std::vector<float> r = gpu.ReadArray<float>(ff7rt::probes::RaysBuffer(), size_t{probes_traced} * stride * 4);
      std::vector<double> lum;
      double total = 0;
      for (uint32_t k = 0; k < probes_traced; ++k)
        for (uint32_t i = 0; i < every.rays; ++i) {
          const float* v = r.data() + (size_t{k} * stride + i) * 4;
          const double l = Luminance(v[0], v[1], v[2]);
          lum.push_back(l);
          total += l;
        }
      std::sort(lum.begin(), lum.end());
      const auto top_share = [&](double fraction) {
        double sum = 0;
        const size_t n = static_cast<size_t>(lum.size() * fraction);
        for (size_t i = lum.size() - n; i < lum.size(); ++i) sum += lum[i];
        return total > 0 ? sum / total : 0.0;
      };
      size_t lit = 0;
      for (double l : lum) lit += l > 0;
      std::printf("  a probe update's rays at night: %zu turned rays, %.1f%% with light; luminance mean %.4g, median "
                  "%.4g, 99th percentile %.4g, 99.9th %.4g, the brightest %.4g; the brightest 1%% carry %.1f%% of "
                  "the light, the brightest 0.1%% %.1f%%\n",
                  lum.size(), 100.0 * lit / std::max<size_t>(lum.size(), 1), total / std::max<size_t>(lum.size(), 1),
                  lum[lum.size() / 2], lum[lum.size() * 99 / 100], lum[lum.size() * 999 / 1000], lum.back(),
                  100 * top_share(0.01), 100 * top_share(0.001));
    }
    const std::vector<float> night = sample_light();
    ref_lamp_address = lamp_address;
    ref_lamp_count = lamp_count;
    const std::vector<float> night_ref = run_reference(paths_pso);
    // "Every lamp, through a grid" (docs/plan.md, stage 6), check 2: the same reference with every lamp tested at
    // each hit (the upload without its grid) prints the same light: a hit's cell lists its lamps in their order, so
    // the sums are the same sums.
    {
      const D3D12_GPU_VIRTUAL_ADDRESS with_grid = ref_lamp_address;
      ref_lamp_address = ff7rt::probes::UploadLamps(lamps.data(), lamp_count, false);
      const std::vector<float> no_grid = run_reference(paths_pso);
      ref_lamp_address = with_grid;
      constexpr uint32_t kT = 64 / kStep;
      const uint32_t tx = (ref_w + kT - 1) / kT, ty = (ref_h + kT - 1) / kT;
      std::vector<double> a(size_t{tx} * ty, 0.0), b(a.size(), 0.0);
      size_t same = 0, values = 0;
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          const size_t r = (size_t{j} * ref_w + i) * 4, t = size_t{j / kT} * tx + i / kT;
          for (int c = 0; c < 3; ++c) {
            same += night_ref[r + c] == no_grid[r + c];
            ++values;
          }
          a[t] += Luminance(night_ref[r], night_ref[r + 1], night_ref[r + 2]);
          b[t] += Luminance(no_grid[r], no_grid[r + 1], no_grid[r + 2]);
        }
      double brightest = 0;
      for (double v : b) brightest = std::max(brightest, v);
      std::vector<double> ratios;
      for (size_t t = 0; t < a.size(); ++t)
        if (b[t] > brightest * 0.01) ratios.push_back(a[t] / b[t] - 1);
      const double p10 = Percentile(ratios, 0.1), p50 = Percentile(ratios, 0.5), p90 = Percentile(ratios, 0.9);
      std::printf("the lamps' grid (every lamp through it, check 2): the reference at night with it over the reference "
                  "testing every lamp minus 1 on %zu lamp-lit tiles at the 10th, 50th, 90th percentiles %+.5f %+.5f "
                  "%+.5f; %zu of %zu values the same bit for bit\n",
                  ratios.size(), p10, p50, p90, same, values);
      check(std::fabs(p50) <= 0.001 && std::fabs(p10) <= 0.005 && std::fabs(p90) <= 0.005,
            "the lamps' grid changes the reference's light (0.1% at the median tile, 0.5% at the 10th or 90th)");
    }
    const std::vector<float> night_shown = as_composite(night, ao_converged(true));
    // The tiles the lamps light: the reference's light at least a hundredth of its brightest tile's.
    std::vector<uint8_t> lamp_lit;
    {
      const std::vector<Tile> t = tiles_of(night_shown, night_ref, &fits);
      double brightest = 0;
      for (const Tile& x : t)
        if (x.valid) brightest = std::max(brightest, x.reference);
      for (const Tile& x : t) lamp_lit.push_back(x.valid && x.reference >= brightest / 100);
    }
    const auto night_report = [&](const char* what, const std::vector<float>& values, bool checked) {
      const std::vector<Tile> t = tiles_of(values, night_ref, &fits);
      std::vector<double> ratios, references;
      for (size_t i = 0; i < t.size(); ++i)
        if (t[i].valid && lamp_lit[i]) {
          ratios.push_back(t[i].ratio - 1);
          references.push_back(t[i].reference);
        }
      const double dark = Percentile(references, 0.1);
      std::vector<double> dark_ratios;
      for (size_t i = 0; i < t.size(); ++i)
        if (t[i].valid && lamp_lit[i] && t[i].reference <= dark) dark_ratios.push_back(t[i].ratio);
      const double p10 = Percentile(ratios, 0.1), median = Percentile(ratios, 0.5), p90 = Percentile(ratios, 0.9),
                   dark_median = Percentile(dark_ratios, 0.5);
      std::printf("  %s: in %zu tiles the lamps light, ours over the reference minus 1 at the 10th, 50th, 90th "
                  "percentiles %+.3f %+.3f %+.3f; in the darkest tenth (%zu tiles) %.3f at the median\n",
                  what, ratios.size(), p10, median, p90, dark_ratios.size(), dark_median);
      if (!checked) return;
      check(ratios.size() >= 10 && std::fabs(median) <= 0.10 && std::fabs(p10) <= 0.25 && std::fabs(p90) <= 0.25,
            "the lamps' light is off the reference (10% at the median, 25% at the 10th or 90th percentile)");
      check(dark_median <= 1.5, "the lamps' light leaks into the darkest tiles they light (more than 1.5x)");
    };
    std::printf("lamps' 2. the light, Kalm at night with its lamps alone:\n");
    night_report("the probes' own light (reported)", night, false);
    night_report("as the composite shows it, the AO the probes' spacing", night_shown, true);
    // As the eye takes it (reported): with the game's own direct light from the lamps added to both (its radial light's
    // diffuse, unshadowed as the game draws it: Color x window x spot x wrapped N.L / max(1, d^2) / pi at the pixel's
    // surface, by its depth and G-buffer A's normal), ours (as the composite shows it, or --gather's) and the reference,
    // per tile.
    const auto eye_report = [&](const char* what, const std::vector<float>& shown) {
      float rows[4][4] = {}, rect[4] = {};
      memcpy(rows, view.data() + FF7RT_VIEW_CLIP_TO_TRANSLATED_WORLD, sizeof(rows));
      memcpy(rect, view.data() + FF7RT_VIEW_RECT_MIN, 8);
      memcpy(rect + 2, view.data() + FF7RT_VIEW_SIZE_AND_INV_SIZE, 8);
      const std::vector<uint8_t> raw =
        ff7rt::test::ReadFile(ff7rt::test::SceneDepthStem(argv2).string() + ".bin");
      const auto direct_at = [&](uint32_t x, uint32_t y) {
        const size_t p = size_t{y} * width + x;
        float z = 0;
        if (raw.size() < pixels * 8 || scene.gbuffer_a_raw.size() < pixels * 4) return 0.0;
        memcpy(&z, raw.data() + p * 8, 4);
        if (!(z > 0)) return 0.0;
        const double ndc[2] = {(x + 0.5 - rect[0]) / rect[2] * 2 - 1, 1 - (y + 0.5 - rect[1]) / rect[3] * 2};
        double h[4];
        for (int i = 0; i < 4; ++i) h[i] = ndc[0] * rows[0][i] + ndc[1] * rows[1][i] + z * rows[2][i] + rows[3][i];
        double point[3], n[3];
        for (int a = 0; a < 3; ++a) point[a] = h[a] / h[3] - pre[a];  // world
        uint32_t packed = 0;
        memcpy(&packed, scene.gbuffer_a_raw.data() + p * 4, 4);
        for (int a = 0; a < 3; ++a) n[a] = ((packed >> (10 * a)) & 1023) / 1023.0 * 2 - 1;
        const double nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!(nl > 0)) return 0.0;
        double sum = 0;
        for (const auto& l : lamps) {
          double to[3], d2 = 0;
          for (int a = 0; a < 3; ++a) {
            to[a] = l.position[a] - point[a];
            d2 += to[a] * to[a];
          }
          const double x2 = d2 * l.inv_radius * l.inv_radius;
          double window = std::clamp(1 - x2 * x2, 0.0, 1.0);
          window *= window;
          if (!(window > 0) || d2 < l.source_radius * l.source_radius || !(d2 > 1e-4)) continue;
          const double d = std::sqrt(d2);
          double spot = 1, nol = 0;
          for (int a = 0; a < 3; ++a) nol += n[a] / nl * to[a] / d;
          if (l.spot_cos > -2) {
            double c = 0;
            for (int a = 0; a < 3; ++a) c += to[a] / d * l.direction[a];
            spot = std::clamp((c - l.spot_cos) * l.spot_scale, 0.0, 1.0);
            spot *= spot;
          }
          if (l.source_radius > 0) {
            const double sin_a = std::sqrt(std::clamp(l.source_radius * l.source_radius / std::max(1.0, d2), 0.0, 1.0));
            if (sin_a > std::max(1e-5, nol)) {
              const double wrap = std::max(-sin_a, nol) + sin_a;
              nol = wrap * wrap * 0.25 / sin_a;
            }
          }
          if (!(nol > 0)) continue;
          sum += Luminance(l.color[0], l.color[1], l.color[2]) * window * spot * nol / std::max(1.0, d2);
        }
        return sum / 3.14159265;
      };
      constexpr uint32_t kTile = 64;
      const uint32_t tiles_x = (width + kTile - 1) / kTile;
      std::vector<double> ours_tile(lamp_lit.size(), 0), ref_tile(lamp_lit.size(), 0), indirect_tile(lamp_lit.size(), 0);
      for (uint32_t j = 0; j < ref_h; ++j)
        for (uint32_t i = 0; i < ref_w; ++i) {
          const float* r = night_ref.data() + (size_t{j} * ref_w + i) * 4;
          const uint32_t x = i * kStep + kStep / 2, y = j * kStep + kStep / 2;
          const size_t p = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
          if (r[3] <= 0 || shown[p * 4 + 3] <= 0 || !fits[p] || t >= lamp_lit.size() || !lamp_lit[t]) continue;
          const double direct = direct_at(x, y), reference = Luminance(r[0], r[1], r[2]) / r[3];
          ours_tile[t] += direct + Luminance(shown[p * 4], shown[p * 4 + 1], shown[p * 4 + 2]) / shown[p * 4 + 3];
          ref_tile[t] += direct + reference;
          indirect_tile[t] += reference;
        }
      std::vector<double> ratios, references, shares;
      for (size_t t = 0; t < lamp_lit.size(); ++t)
        if (ref_tile[t] > 0) {
          ratios.push_back(ours_tile[t] / ref_tile[t] - 1);
          references.push_back(ref_tile[t]);
          shares.push_back(indirect_tile[t] / ref_tile[t]);
        }
      const double dark = Percentile(references, 0.1);
      std::vector<double> dark_ratios;
      for (size_t t = 0, k = 0; t < lamp_lit.size(); ++t)
        if (ref_tile[t] > 0) {
          if (references[k] <= dark) dark_ratios.push_back(ratios[k] + 1);
          ++k;
        }
      std::printf("  as the eye takes it%s, with the game's direct light from the lamps (reported): in %zu tiles ours "
                  "over the reference minus 1 at the 10th, 50th, 90th percentiles %+.3f %+.3f %+.3f; in the darkest "
                  "tenth %.3f at the median; the bounce's share of the reference's light at the 10th, 50th, 90th "
                  "percentiles of the tiles %.3f %.3f %.3f\n",
                  what, ratios.size(), Percentile(ratios, 0.1), Percentile(ratios, 0.5), Percentile(ratios, 0.9),
                  Percentile(dark_ratios, 0.5), Percentile(shares, 0.1), Percentile(shares, 0.5),
                  Percentile(shares, 0.9));
    };
    eye_report("", night_shown);
    std::vector<float> night_gathered;
    if (gather) {
      const std::vector<float> night_raw = gather_raw();
      night_gathered = place_gathered(night_raw);
      night_report("the screen probes' step 1, the light gathered at the pixels, the probes for the later bounces",
                   night_gathered, false);
      eye_report(" (step 1, gathered at the pixels)", night_gathered);
      if (screen_frames > 0) {
        const std::vector<float> night_screen = screen_light(screen_frames);
        night_report("the screen probes' stage A, converged", night_screen, false);
        eye_report(" (the screen probes' stage A)", night_screen);
        against_gather("at night, the screen probes' stage A", night_screen, night_raw);
        std::printf("  at night, the screen probes' stage A: the cascades took %.2f%% of the pixel frames on the "
                    "lamp-lit tiles, %.2f%% on all\n",
                    100 * fallback_share(night_screen, lamp_lit), 100 * fallback_share(night_screen, {}));
        const ScreenSteadiness st = screen_steadiness(160, lamp_lit, "night");
        std::printf("  at night, the screen probes' stage B on the lamp-lit tiles, the temporal filter on: each pixel's "
                    "light's deviation over its mean over 32 frames %.4f at the median, %.4f at the 90th percentile; "
                    "over 32 samples 8 frames apart (the drift) %.4f, %.4f\n",
                    st.noise_median, st.noise_p90, st.drift_median, st.drift_p90);
        screen_noise_by_tile("  at night, the screen probes' stage B on the lamp-lit tiles", st);
        night_report("the screen probes' stage B, its light over those samples", st.mean, false);
        night_report("the screen probes' stage A again after those frames (the probes as they then stood)",
                     screen_light(screen_frames), false);
      }
    }
    // The drift at night (reported; build 6's measure, session 41's slow waves): 32 samples 8 frames apart of the
    // add-on's schedule with the view still, each pixel's light's std over its mean, on the lamp-lit tiles' pixels the
    // tests' scene holds.
    {
      constexpr uint32_t kSamples = 32, kTile = 64;
      const uint32_t tiles_x = (width + kTile - 1) / kTile;
      std::vector<double> sum(pixels, 0.0), sum_sq(pixels, 0.0), g_sum, g_sum_sq;
      std::vector<uint32_t> samples(pixels, 0), g_samples;
      if (gather) {
        g_sum.assign(pixels, 0.0);
        g_sum_sq.assign(pixels, 0.0);
        g_samples.assign(pixels, 0);
      }
      for (uint32_t k = 0; k < kSamples; ++k) {
        update(game_schedule, 8, camera);
        const std::vector<float> v = sample_light();
        for (size_t p = 0; p < pixels; ++p) {
          if (v[p * 4 + 3] <= 0) continue;
          const double l = Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]);
          sum[p] += l;
          sum_sq[p] += l * l;
          ++samples[p];
        }
        if (!gather) continue;
        const std::vector<float> g = gather_light();  // the same rays each time: the probes' drift alone through it
        for (size_t p = 0; p < pixels; ++p) {
          if (g[p * 4 + 3] <= 0) continue;
          const double l = Luminance(g[p * 4], g[p * 4 + 1], g[p * 4 + 2]) / g[p * 4 + 3];
          g_sum[p] += l;
          g_sum_sq[p] += l * l;
          ++g_samples[p];
        }
      }
      if (gather) {
        std::vector<double> g_drift;
        for (size_t p = 0; p < pixels; ++p) {
          const size_t ti = size_t{static_cast<uint32_t>(p / width) / kTile} * tiles_x + (p % width) / kTile;
          if (g_samples[p] != kSamples || fits[p] == 0 || ti >= lamp_lit.size() || !lamp_lit[ti]) continue;
          const double mean = g_sum[p] / kSamples;
          if (!(mean > 0)) continue;
          g_drift.push_back(std::sqrt(std::max(0.0, g_sum_sq[p] / kSamples - mean * mean)) / mean);
        }
        std::printf("  the drift at night through the screen probes' step 1 (the light gathered at the pixels, the same "
                    "rays at each sample): on %zu lamp-lit reference pixels %.4f at the median, %.4f at the 90th "
                    "percentile\n",
                    g_drift.size(), Percentile(g_drift, 0.5), Percentile(g_drift, 0.9));
      }
      std::vector<double> drift;
      for (size_t p = 0; p < pixels; ++p) {
        const size_t ti = size_t{static_cast<uint32_t>(p / width) / kTile} * tiles_x + (p % width) / kTile;
        if (samples[p] != kSamples || fits[p] == 0 || ti >= lamp_lit.size() || !lamp_lit[ti]) continue;
        const double mean = sum[p] / kSamples;
        if (!(mean > 0)) continue;
        drift.push_back(std::sqrt(std::max(0.0, sum_sq[p] / kSamples - mean * mean)) / mean);
      }
      std::printf("  the drift at night: over 32 samples 8 frames apart, each pixel's light's std over its mean on %zu "
                  "lamp-lit pixels: %.4f at the median, %.4f at the 90th percentile (by day the bound is 0.0048)\n",
                  drift.size(), Percentile(drift, 0.5), Percentile(drift, 0.9));
      if (every.adaptive_hysteresis)  // probes build 7's 2.
        check(!drift.empty() && Percentile(drift, 0.5) <= 0.0048,
              "with the texels' own hysteresis the lamps' light still drifts at night (more than 0.48%)");
    }
    if (!images.empty()) {
      std::vector<float> rgb(pixels * 3, 0.0f), reference(size_t{ref_w} * ref_h * 3, 0.0f);
      for (size_t p = 0; p < pixels; ++p)
        for (int c = 0; c < 3; ++c) rgb[p * 3 + c] = night_shown[p * 4 + c];
      for (size_t p = 0; p < size_t{ref_w} * ref_h; ++p)
        if (night_ref[p * 4 + 3] > 0)
          for (int c = 0; c < 3; ++c) reference[p * 3 + c] = night_ref[p * 4 + c] / night_ref[p * 4 + 3];
      WritePfm(images + "_night_probes.pfm", width, height, rgb);
      WritePfm(images + "_night_reference.pfm", ref_w, ref_h, reference);
      if (!night_gathered.empty()) {  // at the reference's pixels, as its picture
        std::vector<float> gathered(size_t{ref_w} * ref_h * 3, 0.0f);
        for (uint32_t j = 0; j < ref_h; ++j)
          for (uint32_t i = 0; i < ref_w; ++i) {
            const size_t p = size_t{j * kStep + kStep / 2} * width + i * kStep + kStep / 2;
            if (night_gathered[p * 4 + 3] > 0)
              for (int c = 0; c < 3; ++c)
                gathered[(size_t{j} * ref_w + i) * 3 + c] = night_gathered[p * 4 + c] / night_gathered[p * 4 + 3];
          }
        WritePfm(images + "_night_gathered.pfm", ref_w, ref_h, gathered);
      }
    }

    // 3. The turn, with the kept list and (reported) with each frame's drawn lamps alone.
    float clip[16] = {};
    memcpy(clip, view.data(), sizeof(clip));  // View_TranslatedWorldToClip, +0
    const auto turned = [&](float degrees, float m[16]) {
      const double a = degrees * 3.14159265358979 / 180, c = std::cos(a), s = std::sin(a);
      double r[4][4] = {{c, -s, 0, 0}, {s, c, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
      for (int j = 0; j < 2; ++j)
        r[3][j] = translated_camera[j] - (translated_camera[0] * r[0][j] + translated_camera[1] * r[1][j]);
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
          double v = 0;
          for (int k = 0; k < 4; ++k) v += r[i][k] * clip[k * 4 + j];
          m[i * 4 + j] = static_cast<float>(v);
        }
    };
    const auto drawn_in = [&](const float m[16]) {
      std::vector<ff7rt::lamps::Lamp> drawn;
      for (const auto& l : lamps) {
        float centre[3], radius = 0;
        ff7rt::lamps::CullSphere(l, centre, &radius);
        if (ff7rt::lamps::SphereInView(m, pre, centre, radius)) drawn.push_back(l);
      }
      return drawn;
    };
    // Per lamp-lit tile, the light after over before (the pixels the tests' scene holds).
    const auto tile_change = [&](const std::vector<float>& before, const std::vector<float>& after) {
      constexpr uint32_t kTile = 64;
      const uint32_t tiles_x = (width + kTile - 1) / kTile;
      std::vector<double> sum_before(lamp_lit.size(), 0), sum_after(lamp_lit.size(), 0);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = 0; x < width; ++x) {
          const size_t p = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
          if (t >= lamp_lit.size() || !lamp_lit[t] || !fits[p] || before[p * 4 + 3] <= 0 || after[p * 4 + 3] <= 0)
            continue;
          sum_before[t] += Luminance(before[p * 4], before[p * 4 + 1], before[p * 4 + 2]);
          sum_after[t] += Luminance(after[p * 4], after[p * 4 + 1], after[p * 4 + 2]);
        }
      std::vector<double> change;
      for (size_t t = 0; t < lamp_lit.size(); ++t)
        if (sum_before[t] > 0) change.push_back(std::fabs(sum_after[t] / sum_before[t] - 1));
      return change;
    };
    // Each run from fresh probes and the same frame number: the same rays, so the view held still over the same 60
    // frames (mode 0) is the turns' A/A (the probes' own change over those frames at night).
    struct TurnRun {
      std::vector<float> before, after;
      uint32_t fewest = 0;
    };
    const uint32_t frame0 = frame + 1024;
    const auto turn = [&](int mode) {  // 0 the view still, 1 the turn with the kept list, 2 with the drawn lamps alone
      TurnRun run;
      if (!fresh_probes()) return run;
      frame = frame0;
      ff7rt::lamps::KeptList list;
      const ff7rt::lamps::Settings settings;
      list.Update(drawn_in(clip), clip, pre, camera, 0.0, settings);
      // Lamps build 4: the marks the lamps came with run out first, so that the turn is all this measures.
      for (uint32_t i = 0; i < settings.mark_updates; ++i) list.Update(drawn_in(clip), clip, pre, camera, 0.0, settings);
      upload(mode == 2 ? drawn_in(clip) : list.given());
      update(every, 256, camera);
      run.before = sample_light();
      run.fewest = static_cast<uint32_t>(lamps.size());
      for (uint32_t f = 0; f < 60; ++f) {
        const float degrees = mode == 0 ? 0.0f : f < 30 ? 180.0f * (f + 1) / 30 : 180.0f * (59 - f) / 30;
        float m[16];
        turned(degrees, m);
        const std::vector<ff7rt::lamps::Lamp> drawn = drawn_in(m);
        list.Update(drawn, m, pre, camera, (f + 1) / 60.0, settings);
        const std::vector<ff7rt::lamps::Lamp> given = mode == 2 ? drawn : list.given();
        run.fewest = std::min(run.fewest, static_cast<uint32_t>(given.size()));
        upload(given);
        update(game_schedule, 1, camera);
      }
      run.after = sample_light();
      return run;
    };
    const TurnRun still = turn(0), kept_run = turn(1), drawn_run = turn(2);
    const std::vector<double> still_change = tile_change(still.before, still.after),
                              kept_change = tile_change(kept_run.before, kept_run.after),
                              drawn_change = tile_change(drawn_run.before, drawn_run.after),
                              kept_vs_still = tile_change(still.after, kept_run.after),
                              drawn_vs_still = tile_change(still.after, drawn_run.after);
    std::printf("lamps' 3. the turn (180 degrees over 30 frames and back over 30, the add-on's schedule), on %zu "
                "lamp-lit tiles, each tile's change at the median and the 90th percentile: with the kept list after "
                "it against before %.4f %.4f (the probes given at least %u lamps); the view held still over the same "
                "frames %.4f %.4f (the A/A); the turn against the still view after them %.4f %.4f; with each frame's "
                "drawn lamps alone (reported) %.4f %.4f against before and %.4f %.4f against the still view (at least "
                "%u lamps)\n",
                kept_change.size(), Percentile(kept_change, 0.5), Percentile(kept_change, 0.9), kept_run.fewest,
                Percentile(still_change, 0.5), Percentile(still_change, 0.9), Percentile(kept_vs_still, 0.5),
                Percentile(kept_vs_still, 0.9), Percentile(drawn_change, 0.5), Percentile(drawn_change, 0.9),
                Percentile(drawn_vs_still, 0.5), Percentile(drawn_vs_still, 0.9), drawn_run.fewest);
    check(!kept_change.empty() && Percentile(kept_change, 0.5) <= 0.02,
          "the probes' lamp light changes by more than 2% over the turn with the kept list");

    // Lamps build 4's 6.: a lamp switched on and off at night. Kalm converged with every lamp (the light it goes to),
    // then from fresh probes without the lamp nearest the camera; on the add-on's schedule, through a kept list updated
    // every frame as the add-on's is (its marks), the game drawing that lamp from then on, later no more. On the tiles
    // it lights (its converged light at least a tenth of the tile's), each tile's way from the light without it to the
    // light with it, every 8 frames: the frames until the median tile is 90% of the way there, then 90% of the way
    // back. The other lamp-lit tiles: their change from the light without it after both switches (against the A/A of
    // 3.: the view held still).
    {
      size_t pick = 0;
      double nearest = 1e30;
      for (size_t i = 0; i < lamps.size(); ++i) {
        double d = 0;
        for (int a = 0; a < 3; ++a) d += (lamps[i].position[a] - camera[a]) * (lamps[i].position[a] - camera[a]);
        if (d < nearest) {
          nearest = d;
          pick = i;
        }
      }
      std::vector<ff7rt::lamps::Lamp> without = lamps;
      without.erase(without.begin() + static_cast<std::ptrdiff_t>(pick));
      const auto converged = [&](const std::vector<ff7rt::lamps::Lamp>& given) {
        std::vector<float> v;
        if (!fresh_probes()) return v;
        frame = frame0;
        upload(given);
        update(every, 256, camera);
        return sample_light();
      };
      constexpr uint32_t kTile = 64;
      const uint32_t tiles_x = (width + kTile - 1) / kTile;
      const auto tile_sums = [&](const std::vector<float>& v) {
        std::vector<double> s(lamp_lit.size(), 0);
        if (v.size() < pixels * 4) return s;
        for (uint32_t y = 0; y < height; ++y)
          for (uint32_t x = 0; x < width; ++x) {
            const size_t p = size_t{y} * width + x, t = size_t{y / kTile} * tiles_x + x / kTile;
            if (t >= s.size() || !fits[p] || v[p * 4 + 3] <= 0) continue;
            s[t] += Luminance(v[p * 4], v[p * 4 + 1], v[p * 4 + 2]);
          }
        return s;
      };
      const std::vector<double> s1 = tile_sums(converged(lamps)), s0 = tile_sums(converged(without));
      std::vector<size_t> its, others;
      for (size_t t = 0; t < s1.size(); ++t) {
        if (!(s1[t] > 0)) continue;
        if (s1[t] - s0[t] >= 0.1 * s1[t])
          its.push_back(t);
        else if (lamp_lit[t])
          others.push_back(t);
      }
      const auto way = [&](const std::vector<double>& s, bool back) {
        std::vector<double> f;
        for (size_t t : its) {
          const double w = (s[t] - s0[t]) / (s1[t] - s0[t]);
          f.push_back(back ? 1 - w : w);
        }
        return Percentile(f, 0.5);
      };
      // The kept list as the add-on keeps it, a frame an update; the probes stand converged without the lamp, so the
      // list starts there with its marks run out.
      ff7rt::lamps::KeptList list;
      const ff7rt::lamps::Settings settings;
      for (uint32_t i = 0; i <= settings.mark_updates; ++i) list.Update(without, clip, pre, camera, 0.0, settings);
      double seconds = 0;
      const auto frames_drawing = [&](const std::vector<ff7rt::lamps::Lamp>& drawn, uint32_t n) {
        for (uint32_t i = 0; i < n; ++i) {
          seconds += 1.0 / 60;
          list.Update(drawn, clip, pre, camera, seconds, settings);
          upload(list.given());
          update(game_schedule, 1, camera);
        }
      };
      constexpr uint32_t kStepFrames = 8, kMaxFrames = 1600;
      uint32_t on_frames = 0, off_frames = 0;
      double on_way = 0, off_way = 0;
      for (uint32_t f = kStepFrames; f <= kMaxFrames && on_frames == 0; f += kStepFrames) {
        frames_drawing(lamps, kStepFrames);
        on_way = way(tile_sums(sample_light()), false);
        if (on_way >= 0.9) on_frames = f;
      }
      for (uint32_t f = kStepFrames; f <= kMaxFrames && off_frames == 0; f += kStepFrames) {
        frames_drawing(without, kStepFrames);
        off_way = way(tile_sums(sample_light()), true);
        if (off_way >= 0.9) off_frames = f;
      }
      const std::vector<double> s_end = tile_sums(sample_light());
      std::vector<double> other_change;
      for (size_t t : others)
        if (s0[t] > 0) other_change.push_back(std::fabs(s_end[t] / s0[t] - 1));
      // The A/A of the other tiles: from the same start, as many frames with the lamp never switched.
      const uint32_t switch_frames = (on_frames > 0 ? on_frames : kMaxFrames) + (off_frames > 0 ? off_frames : kMaxFrames);
      const std::vector<double> s0_again = tile_sums(converged(without));
      list.Clear();
      for (uint32_t i = 0; i <= settings.mark_updates; ++i) list.Update(without, clip, pre, camera, 0.0, settings);
      frames_drawing(without, switch_frames);
      const std::vector<double> s_still = tile_sums(sample_light());
      std::vector<double> other_still;
      for (size_t t : others)
        if (s0_again[t] > 0) other_still.push_back(std::fabs(s_still[t] / s0_again[t] - 1));
      std::printf("lamps build 4's 6. a lamp switched on and off at night (the one %.0f cm from the camera, on %zu tiles "
                  "it lights): 90%% of the way to its light after %u frames (%s), 90%% of the way back after %u (%s); "
                  "the other %zu lamp-lit tiles' change after both, at the median and 90th percentile, %.4f %.4f "
                  "(their A/A, as many frames with no switch: %.4f %.4f)\n",
                  std::sqrt(nearest), its.size(), on_frames, on_frames > 0 ? "of the add-on's schedule" : "not within 1600",
                  off_frames, off_frames > 0 ? "of the add-on's schedule" : "not within 1600", other_change.size(),
                  Percentile(other_change, 0.5), Percentile(other_change, 0.9), Percentile(other_still, 0.5),
                  Percentile(other_still, 0.9));
      if (on_frames == 0 || off_frames == 0) {
        float centre[3], radius = 0;
        ff7rt::lamps::CullSphere(lamps[pick], centre, &radius);
        std::printf("  (the median tile's way after 1600 frames: %.3f there, %.3f back; the lamp %s the view's frustum, "
                    "so the kept list %s)\n",
                    on_way, off_way, ff7rt::lamps::SphereInView(clip, pre, centre, radius) ? "in" : "out of",
                    ff7rt::lamps::SphereInView(clip, pre, centre, radius)
                        ? "drops it after two frames undrawn"
                        : "keeps it 30 s since its last draw, as a lamp the camera turned from");
      }
      check(!its.empty() && on_frames > 0 && on_frames <= 440 && off_frames > 0 && off_frames <= 440,
            "a lamp switched on or off takes the probes longer than a change of the sun's light (440 frames)");

      // Lamps build 4's 4.: many lamps, no bias. The lamps given 8 times over (a hit in a lamp's reach then has 8 or
      // more lighting it, so it takes kLampPicks of them by their light), converged with 256 rays and the hysteresis
      // fixed at 0.995, against 8 times the lamps' light converged alike: per lamp-lit tile, their ratio.
      std::vector<ff7rt::lamps::Lamp> eight;
      for (int k = 0; k < 8; ++k) eight.insert(eight.end(), lamps.begin(), lamps.end());
      ff7rt::probes::Settings slow = every;
      slow.rays = std::min(256u, ff7rt::probes::kMaxRays);
      slow.hysteresis = 0.995f;
      slow.adaptive_hysteresis = false;
      const auto converged_slow = [&](const std::vector<ff7rt::lamps::Lamp>& given) {
        std::vector<float> v;
        if (!fresh_probes()) return v;
        frame = frame0;
        upload(given);
        update(slow, 256, camera);
        return sample_light();
      };
      const std::vector<double> once = tile_sums(converged_slow(lamps)), eightfold = tile_sums(converged_slow(eight));
      std::vector<double> bias;
      for (size_t t = 0; t < once.size(); ++t)
        if (lamp_lit[t] && once[t] > 0) bias.push_back(eightfold[t] / (8 * once[t]) - 1);
      std::printf("lamps build 4's 4. many lamps, no bias: the lamps given 8 times over (%zu), converged with 256 rays and "
                  "the hysteresis 0.995, over 8 times their light minus 1 on %zu lamp-lit tiles at the 10th, 50th, 90th "
                  "percentiles %+.4f %+.4f %+.4f\n",
                  eight.size(), bias.size(), Percentile(bias, 0.1), Percentile(bias, 0.5), Percentile(bias, 0.9));
      check(!bias.empty() && std::fabs(Percentile(bias, 0.5)) <= 0.02 && std::fabs(Percentile(bias, 0.1)) <= 0.05 &&
                std::fabs(Percentile(bias, 0.9)) <= 0.05,
            "many lamps' light, a few of them picked a hit, is off the light of every one (2% at the median tile)");
    }

    // 4. The cost by day: the probes' passes on the add-on's schedule with none and with the 7 lamps.
    in = day;
    ref_lamp_address = 0;
    {
      ID3D12QueryHeap* queries = nullptr;
      const D3D12_QUERY_HEAP_DESC qd = {D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
      gpu.device->CreateQueryHeap(&qd, IID_PPV_ARGS(&queries));
      ID3D12Resource* stamps = gpu.Uav(2 * 8);
      UINT64 ticks = 1;
      gpu.queue()->GetTimestampFrequency(&ticks);
      // --lamp-copies: the same lamps given k times over (each hit lights by every copy: the cost of more lamps); and,
      // lamps build 4's 5., given 8 times over (56 for Kalm's: a hit in their reach takes kLampPicks of them).
      const auto copies = [&](uint32_t k) {
        std::vector<ff7rt::lamps::Lamp> v;
        for (uint32_t c = 0; c < k; ++c)
          for (const auto& l : lamps)
            if (v.size() < ff7rt::lamps::kMaxLamps) v.push_back(l);
        return v;
      };
      const std::vector<ff7rt::lamps::Lamp> cost_lamps = copies(lamp_copies), eight = copies(8);
      const auto timed = [&](const std::vector<ff7rt::lamps::Lamp>* given) {
        if (given != nullptr) {
          upload(*given);
        } else {
          lamp_address = 0;
          lamp_count = 0;
        }
        double ms = 0;
        for (uint32_t f = 0; f < 16; ++f) {
          gpu.Run([&](ID3D12GraphicsCommandList* list) {
            list->SetDescriptorHeaps(1, &scene.heap);
            ff7rt::probes::RecordBegin(list);
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0);
            ff7rt::probes::RecordTrace(list, in, camera, frame++, game_schedule, lamp_address, lamp_count);
            ff7rt::probes::RecordBlend(list, in);
            ff7rt::probes::RecordSample(list, in, out->GetGPUVirtualAddress());
            ff7rt::compute::UavBarrier(list);
            list->EndQuery(queries, D3D12_QUERY_TYPE_TIMESTAMP, 1);
            ff7rt::probes::RecordEnd(list);
            list->ResolveQueryData(queries, D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamps, 0);
          });
          const std::vector<uint64_t> t = gpu.ReadArray<uint64_t>(stamps, 2);
          ms += static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(ticks) / 16;
        }
        return ms;
      };
      if (!fresh_probes()) return 2;
      update(game_schedule, 64, camera);
      // Five of each, interleaved, and their medians (one timing alone spreads as much as the bounds: probes build 9).
      std::vector<double> none_runs, lamps_runs, eight_runs;
      for (int r = 0; r < 5; ++r) {
        none_runs.push_back(timed(nullptr));
        lamps_runs.push_back(timed(&cost_lamps));
        eight_runs.push_back(timed(&eight));
      }
      const double none_ms = Percentile(none_runs, 0.5), lamps_ms = Percentile(lamps_runs, 0.5),
                   eight_ms = Percentile(eight_runs, 0.5);
      std::printf("lamps' 4. the cost by day (the mean of 16 frames, the add-on's schedule; the median of 5, "
                  "interleaved): the probes' passes %.3f ms with none (its five %.3f-%.3f), %.3f ms with %zu lamps, "
                  "%.3f ms with %zu (lamps build 4's 5.)\n",
                  none_ms, Percentile(none_runs, 0), Percentile(none_runs, 1), lamps_ms, cost_lamps.size(), eight_ms,
                  eight.size());
      if (gbv) {
        std::printf("  (not judged under GPU-based validation: its timings spread more than the bound)\n");
      } else {
        check(lamps_ms - none_ms <= 0.10, "the lamps cost the probes more than 0.10 ms");
        if (lamp_copies == 1)  // lamps build 4's 5.
          check(lamps_ms - none_ms <= 0.02, "the lamps cost the probes more than 0.02 ms");
        check(eight_ms - none_ms <= 0.10, "the lamps given 8 times over cost the probes more than 0.10 ms");
      }
      queries->Release();
      stamps->Release();
    }
    ao_out->Release();
    return finish();
}

}  // namespace ff7rt::probes_test
