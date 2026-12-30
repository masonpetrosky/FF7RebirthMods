// The direct light over sequences of frames (src/direct/direct_light.hlsl), on fit_seen_test's wall: what the pass
// keeps of the lamps seen (direct_guide.hlsli) must not show when the light changes. The in-game chain runs whole: the
// kept lamp list with its marks (lamps::KeptList), its upload and remap, the shader's lists. Every picture is judged
// against the same place lit without any list, over many frames (the reference).
//   - standing still, a shadow's soft edge keeps its light, whether what casts it is scenery or something that moves;
//   - a camera cut, a lamp switched on, off, brighter or moved, and a shadow that comes or goes are whole in their
//     first frame;
//   - a moving shadow leaves no trail behind it.
// Then what stands in a lamp's way: hair's cards before hair, skin and eyes.
// Last the sun: what the game's own shader leaves of it by its fog regions (sun_scale.hlsli), against the game's rule,
// and all of it on the cast that the artists take it off.
// SPDX-License-Identifier: MIT

#pragma once

#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "direct/direct_light.hpp"
#include "direct/sun_scale.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu.hpp"
#include "gpu/view_layout.h"
#include "indirect/probes.hpp"
#include "lamps/lamps.hpp"
#include "textures.hpp"

namespace ff7rt::test {

// A scene for these checks: its TLAS.
using HistoryScene = D3D12_GPU_VIRTUAL_ADDRESS;

// The wall 5 m ahead alone; and with a sheet 1 m before it over the picture's rows above the middle, `down` cm lower
// (its shadow's edge as much lower and more, by the lamp's place), as scenery or as something that moves. `cards` and
// `body`: a sheet of a character's cut-out cards there, over the whole picture, and a character's solid one.
using HistoryScenes = std::function<HistoryScene(bool sheet, bool moves, float down)>;

// `crowd`: with sixty more lamps about, half of them behind the wall, so that a pixel can ask only some; then the light
// over time alone.
inline void CheckDirectHistory(Gpu& gpu, Checks& check, uint32_t width, uint32_t height, ID3D12Resource* depth,
                               const std::vector<float>& view_values, float tan_x, float tan_y, float near_plane,
                               float wall_distance, const HistoryScenes& scenes, const HistoryScene& cards,
                               const HistoryScene& body, bool crowd) {
  using Microsoft::WRL::ComPtr;
  constexpr auto kBytes = DXGI_FORMAT_R8G8B8A8_UNORM;
  const size_t n = size_t{width} * height;

  // The materials in upright bands, so that a shadow's edge, which lies across, crosses each.
  struct Band {
    const char* name;
    uint32_t from, to;
    uint8_t model, roughness;
    bool moves;  // the game's motion vectors call it moving (it stays where it is)
  };
  const Band bands[] = {{"plain", 0, 72, 1, 220, false},
                        {"polished", 72, 112, 1, 76, false},
                        {"skin", 112, 152, 5, 128, false},
                        {"skin (3)", 152, 168, 3, 128, false},
                        {"eye", 168, 176, 9, 128, false},
                        {"hair", 176, 200, 7, 128, false},
                        {"cloth", 200, 216, 8, 200, false},
                        {"plain, moving", 216, 240, 1, 220, true},
                        {"polished, moving", 240, 256, 1, 76, true}};
  std::vector<uint8_t> a(4 * n), b(4 * n), c(4 * n, 255), zero(4 * n), motion(4 * n), striped(4 * n), dimmed,
      runs(4 * n), stepped(4 * n);
  for (size_t i = 0; i < n; ++i) {
    a[i * 4 + 1] = a[i * 4 + 2] = a[i * 4 + 3] = 128;  // facing -x, a dielectric
    for (const Band& band : bands) {
      if (i % width < band.from || i % width >= band.to) continue;
      b[i * 4 + 2] = band.roughness;
      b[i * 4 + 3] = band.model;
      const uint16_t still = band.moves ? 32768 : 0;  // (0: none given; 32768: a motion of nothing)
      std::memcpy(&motion[i * 4], &still, 2);
      std::memcpy(&motion[i * 4 + 2], &still, 2);
    }
  }
  // The wall again, every other column of the picture 1 cm nearer.
  for (size_t i = 0; i < n; ++i) {
    const float device = near_plane / (i % width % 2 == 0 ? wall_distance - 1 : wall_distance);
    std::memcpy(&striped[i * 4], &device, 4);
  }
  // And the surfaces of the picture's lower half marked for the artists' dimmer of the sun (sun_scale.hlsli).
  dimmed = b;
  for (size_t i = n / 2; i < n; ++i) dimmed[i * 4 + 3] |= 32;
  // The lower half's surfaces on the move, some 6 pixels a frame; and 60 cm nearer than the wall.
  for (size_t i = 0; i < n; ++i) {
    const bool low = i >= n / 2;
    const uint16_t across = low ? static_cast<uint16_t>(32768 + 65535 * (12.0 / width) / 4.0) : 0, up = low ? 32768 : 0;
    std::memcpy(&runs[i * 4], &across, 2);
    std::memcpy(&runs[i * 4 + 2], &up, 2);
    const float device = near_plane / (low ? wall_distance - 60 : wall_distance);
    std::memcpy(&stepped[i * 4], &device, 4);
  }
  ComPtr<ID3D12Resource> normal, material, base, empty, velocity, stripes, marked_low, running, steps, dummy, fit, out;
  normal.Attach(PixelTexture(gpu, a, width, height, kBytes));
  material.Attach(PixelTexture(gpu, b, width, height, kBytes));
  base.Attach(PixelTexture(gpu, c, width, height, kBytes));
  empty.Attach(PixelTexture(gpu, zero, width, height, kBytes));
  velocity.Attach(PixelTexture(gpu, motion, width, height, DXGI_FORMAT_R16G16_UNORM));
  stripes.Attach(PixelTexture(gpu, striped, width, height, DXGI_FORMAT_R32_FLOAT));
  marked_low.Attach(PixelTexture(gpu, dimmed, width, height, kBytes));
  running.Attach(PixelTexture(gpu, runs, width, height, DXGI_FORMAT_R16G16_UNORM));
  steps.Attach(PixelTexture(gpu, stepped, width, height, DXGI_FORMAT_R32_FLOAT));
  dummy.Attach(gpu.Upload(std::vector<uint32_t>(1024, 0)));
  fit.Attach(gpu.Uav(scene_fit::BufferBytes(width, height)));
  out.Attach(gpu.Uav(16 * n));
  // The view: fit_seen_test's, with the matrix the last frame's pixels are found by. Row vectors, as the game's.
  std::vector<float> view = view_values;
  float clip[16] = {};
  clip[1 * 4 + 0] = 1 / tan_x;
  clip[2 * 4 + 1] = 1 / tan_y;
  clip[3 * 4 + 2] = near_plane;
  clip[0 * 4 + 3] = 1;
  std::memcpy(view.data() + FF7RT_VIEW_TRANSLATED_WORLD_TO_CLIP / 4, clip, sizeof(clip));
  ComPtr<ID3D12Resource> view_buffer;
  view_buffer.Attach(gpu.Upload(view));
  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 10,
                                   D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
  ComPtr<ID3D12DescriptorHeap> heap;
  if (!normal || !material || !base || !empty || !velocity || !stripes || !marked_low || !running || !steps || !dummy ||
      !fit || !out || !view_buffer || FAILED(gpu.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)))) {
    check(false, "the direct light's history: textures");
    return;
  }
  auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
  const auto stride = gpu.device->GetDescriptorHandleIncrementSize(hd.Type);
  for (auto* resource : {depth, normal.Get(), material.Get(), base.Get(), empty.Get(), velocity.Get(), stripes.Get(),
                         marked_low.Get(), running.Get(), steps.Get()}) {
    gpu.device->CreateShaderResourceView(resource, nullptr, cpu);
    cpu.ptr += stride;
  }
  const auto handle = [&](uint32_t i) {
    auto h = heap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += uint64_t{i} * stride;
    return h;
  };
  std::string why;
  probes::Settings settings;
  settings.periods[0] = settings.periods[1] = settings.periods[2] = 64;
  settings.rays = 8;
  struct Shutdown {
    ~Shutdown() {
      direct_light::Shutdown();
      probes::Shutdown();
    }
  } shutdown;
  if (!probes::Initialize(gpu.device, probes::UpdatedCount(settings), settings.rays, &why) ||
      !direct_light::Initialize(gpu.device, width, height, &why)) {
    check(false, "the direct light's history: pipelines: " + why);
    return;
  }

  direct_light::Inputs in;
  in.width = width;
  in.height = height;
  in.view = view_buffer->GetGPUVirtualAddress();
  in.depth = handle(0);
  in.gbuffer_a = handle(1);
  in.gbuffer_b = handle(2);
  in.gbuffer_c = in.ao = handle(3);
  in.gbuffer_d = in.gbuffer_e = in.thin_film = handle(4);
  in.velocity = handle(5);
  in.records = in.uv_soup = in.masks = dummy->GetGPUVirtualAddress();
  in.fit = fit->GetGPUVirtualAddress();
  in.no_ssao = true;
  in.test_out = out->GetGPUVirtualAddress();

  const float origin[3] = {};
  lamps::KeptList list;
  double now = 0;
  uint32_t frame = 1;
  bool first = true, alone = false;  // (`alone`: by nothing the frame before left)
  std::vector<lamps::Lamp> about;    // the crowd
  // One frame of the game: its lamps drawn, the kept list, the uploads and the pass, its light left in `out`.
  const auto step = [&](const HistoryScene& scene, std::vector<lamps::Lamp> drawn, bool cut = false, bool add = false) {
    drawn.insert(drawn.end(), about.begin(), about.end());
    if (cut) list.NewView();
    list.Update(drawn, clip, origin, origin, now, lamps::Settings{});
    now += 1.0 / 60;
    const auto& given = list.given();
    in.tlas = scene;
    in.lamp_count = static_cast<uint32_t>(given.size());
    in.lamps = probes::UploadLamps(given.data(), in.lamp_count);
    in.prev_lamp_count = static_cast<uint32_t>(list.remap().size());
    in.lamp_remap = direct_light::UploadRemap(list.remap().data(), in.prev_lamp_count, list.before().data(),
                                              static_cast<uint32_t>(list.before().size()));
    in.fresh = first || alone;
    first = false;
    in.cut = cut;
    in.frame = frame++;
    in.test_accumulate = add;
    bool ok = false;
    gpu.Run([&](ID3D12GraphicsCommandList* cl) {
      cl->SetDescriptorHeaps(1, heap.GetAddressOf());
      ok = direct_light::Record(cl, in, &why);
    });
    if (!ok) check(false, "the direct light's history: " + why);
  };
  // The light in `out`, a luminance a pixel (the added-up frames' share where they were added up).
  const auto picture = [&](float share = 1) {
    const auto values = gpu.ReadArray<float>(out.Get(), 4 * n);
    std::vector<float> l(n);
    for (size_t i = 0; i < n && values.size() == 4 * n; ++i)
      l[i] = (0.2126f * values[4 * i] + 0.7152f * values[4 * i + 1] + 0.0722f * values[4 * i + 2]) * share;
    return l;
  };
  // A place's light without any list: the mean of `frames` frames, each from its own rays alone.
  const auto reference = [&](const HistoryScene& scene, const std::vector<lamps::Lamp>& drawn, int frames = 512) {
    alone = true;
    for (int i = 0; i < frames; ++i) step(scene, drawn, i == 0, i > 0);
    alone = false;
    first = true;
    return picture(1.0f / static_cast<float>(frames));
  };
  const auto settle = [&](const HistoryScene& scene, const std::vector<lamps::Lamp>& drawn, int frames = 60) {
    for (int i = 0; i < frames; ++i) step(scene, drawn);
  };
  // A band's light over some rows, against the reference's there: 1 is right.
  const auto ratio = [&](const std::vector<float>& got, const std::vector<float>& want, const Band& band,
                         uint32_t row_from, uint32_t row_to) {
    double g = 0, w = 0;
    for (uint32_t y = row_from; y < row_to; ++y)
      for (uint32_t x = band.from; x < band.to; ++x) {
        g += got[size_t{y} * width + x];
        w += want[size_t{y} * width + x];
      }
    return w > 0 ? g / w : 0.0;
  };
  // A band's ratio down the picture, eight rows a step, on a line.
  const auto profile = [&](const std::vector<float>& got, const std::vector<float>& want, const Band& band) {
    std::printf("    %-16s", band.name);
    for (uint32_t y = 0; y + 8 <= height; y += 8) std::printf(" %.2f", ratio(got, want, band, y, y + 8));
    std::printf("\n");
  };
  // Every band's ratio over some rows, on a line; the farthest from 1.
  const auto say = [&](const std::string& what, const std::vector<float>& got, const std::vector<float>& want,
                       uint32_t row_from, uint32_t row_to) {
    double worst = 0;
    std::printf("  %-58s", what.c_str());
    for (const Band& band : bands) {
      const double r = ratio(got, want, band, row_from, row_to);
      std::printf(" %.3f", r);
      worst = std::max(worst, std::fabs(r - 1));
    }
    std::printf("\n");
    return worst;
  };

  const auto lamp_at = [](float x, float y, float z, float light, float source) {
    lamps::GameUniforms u = {};
    u.position[0] = x;
    u.position[1] = y;
    u.position[2] = z;
    u.inv_radius = 1.0f / 1500;
    u.color[0] = u.color[1] = u.color[2] = light;
    u.source_radius = source;
    u.spot_angles[0] = -2;
    lamps::Lamp l = {};
    lamps::FromUniforms(u, &l);
    return l;
  };
  // The key lights the picture from 3 m before the wall, its shadow's edge soft; a fill beside it, fainter.
  const lamps::Lamp key = lamp_at(200, 0, 0, 300000, 30), fill = lamp_at(150, -200, 60, 90000, 10),
                    other = lamp_at(180, 150, -40, 250000, 20), third = lamp_at(120, 60, 100, 60000, 20);
  for (int i = 0; crowd && i < 60; ++i) {
    const bool behind = i % 2 != 0;
    const float across = static_cast<float>(i % 10) * 60 - 270, up = static_cast<float>(i / 10) * 60 - 150;
    about.push_back(lamp_at(behind ? wall_distance + 60 : 100, across, up, behind ? 100000.0f : 3000.0f, 10));
  }
  const HistoryScene clear = scenes(false, false, 0), wall = scenes(true, false, 0), mover = scenes(true, true, 0);
  const uint32_t all_rows = height;
  std::printf("Direct light over time, each band's light against the reference:\n  %-58s", "");
  for (const Band& band : bands) std::printf(" %s;", band.name);
  std::printf("\n");

  // 1. Standing still for 320 frames, in the key's soft edge: the light kept whole, by a wall and by something that
  // moves.
  for (const bool moves : {false, true}) {
    const HistoryScene& scene = moves ? mover : wall;
    const auto want = reference(scene, {key, fill}, 1024);
    settle(scene, {key, fill});
    for (int i = 0; i < 260; ++i) step(scene, {key, fill}, false, i > 0);
    const auto got = picture(1.0f / 260);
    // The rows of the edge: where the plain band has 5-95% of the light it has without the sheet.
    const auto lit = reference(clear, {key, fill}, 256);
    const auto fill_only = reference(scene, {fill}, 256);
    uint32_t from = height, to = 0;
    for (uint32_t y = 0; y < height; ++y) {
      const double whole = ratio(lit, lit, bands[0], y, y + 1);
      if (!(whole > 0)) continue;
      double k = 0, all = 0;
      for (uint32_t x = bands[0].from; x < bands[0].to; ++x) {
        k += want[size_t{y} * width + x] - fill_only[size_t{y} * width + x];
        all += lit[size_t{y} * width + x];
      }
      if (k / all > 0.05 && k / all < 0.75) {
        from = std::min(from, y);
        to = std::max(to, y + 1);
      }
    }
    if (!(to > from + 2)) {
      check(false, "the shadow's soft edge is not in the picture");
      return;
    }
    const std::string by = moves ? "something that moves" : "scenery";
    const double edge = say("still, the soft edge of a shadow of " + by, got, want, from, to);
    const double whole = say("still, the whole picture", got, want, 0, all_rows);
    check(edge < 0.03 && whole < 0.015, "a still picture's light is not the reference's (a shadow of " + by + ")");
  }

  // 2. The changes that show at once: the first frame after each, whole.
  struct Change {
    const char* what;
    HistoryScene from, to;
    std::vector<lamps::Lamp> lamps_from, lamps_to;
    bool cut;
    double most;  // the farthest a band's first frame may be from the reference
  };
  auto bright = fill;
  for (float& v : bright.color) v *= 6;
  auto moved = key;
  moved.position[1] += 40;
  moved.position[2] += 30;
  const HistoryScene all_dark = scenes(true, true, 4000);
  const std::vector<Change> changes = {
      {"a cut to lamps all new", clear, clear, {key, fill}, {other, third}, true, 0.03},
      {"a cut to a brighter key, the fill the same", clear, clear, {third, fill}, {key, fill}, true, 0.03},
      {"a lamp switched on", clear, clear, {fill}, {fill, key}, false, 0.03},
      {"a lamp switched off", clear, clear, {fill, key}, {fill}, false, 0.12},
      {"a lamp six times brighter", clear, clear, {key, fill}, {key, bright}, false, 0.05},
      {"a lamp moved half a metre", clear, clear, {key, fill}, {moved, fill}, false, 0.05},
      {"something that moves out of the light", all_dark, clear, {key}, {key}, false, 0.03},
      {"something that moves into the light", clear, mover, {key}, {key}, false, 0.06},
  };
  for (const Change& change : changes) {
    const auto want = reference(change.to, change.lamps_to, 256);
    double off = 0;
    {  // The mean of eight goes (a frame has one or two rays a pixel).
      std::vector<float> got(n, 0.0f), later(n, 0.0f);
      for (int go = 0; go < 8; ++go) {
        list.Clear();
        first = true;
        settle(change.from, change.lamps_from, 40);
        step(change.to, change.lamps_to, change.cut);
        const auto l = picture(1.0f / 8);
        for (int i = 0; i < 7; ++i) step(change.to, change.lamps_to);
        const auto m = picture(1.0f / 8);
        for (size_t i = 0; i < n; ++i) got[i] += l[i], later[i] += m[i];
      }
      const double at_once = say(change.what, got, want, 0, all_rows);
      const double after = say("  ... 7 frames on", later, want, 0, all_rows);
      off = std::max(at_once, after);
    }
    // (Among many lamps a new one is found by lot for a frame: whole in the mean, with that frame's grain.)
    check(off < change.most + (crowd ? 0.03 : 0.0), std::string("not whole in its first frames: ") + change.what);
  }

  // (Among many lamps a frame of the narrowest band is grain: the mean of a few goes there.)
  const auto mean_of = [&](const auto& go) {
    const int goes = crowd ? 24 : 1;
    std::vector<float> sum(n, 0.0f);
    for (int g = 0; g < goes; ++g) {
      const auto one = go();
      for (size_t i = 0; i < n; ++i) sum[i] += one[i] / static_cast<float>(goes);
    }
    return sum;
  };

  // 3. A lamp carried along, 6 cm a frame, and a shadow that moves 8 cm a frame: no light lost, no trail.
  {
    const auto carried = [&](int i) {
      auto l = key;
      l.position[1] += 6.0f * static_cast<float>(i);
      return l;
    };
    const auto carry = [&](int frames) {
      list.Clear();
      first = true;
      settle(clear, {key, fill}, 40);
      for (int i = 1; i <= frames; ++i) step(clear, {carried(i), fill});
      return picture();
    };
    double worst = 0;
    for (const int frames : {1, 8, 24}) {
      const auto got = mean_of([&] { return carry(frames); });
      const auto want = reference(clear, {carried(frames), fill}, 256);
      worst =
          std::max(worst, say("a lamp carried 6 cm a frame, frame " + std::to_string(frames), got, want, 0, all_rows));
    }
    check(worst < 0.06, "a carried lamp's light is not whole");
  }
  {
    std::vector<HistoryScene> path;
    for (int i = 0; i <= 24; ++i) path.push_back(scenes(true, true, 8.0f * static_cast<float>(i) - 100));
    const auto go = [&](bool down) {
      list.Clear();
      first = true;
      settle(down ? path.front() : path.back(), {key, fill}, 40);
      for (size_t i = 1; i < path.size(); ++i) step(down ? path[i] : path[path.size() - 1 - i], {key, fill});
      return picture();
    };
    double trail = 0;
    for (const bool down : {true, false}) {
      const auto want = reference(down ? path.back() : path.front(), {key, fill}, 256);
      const std::string what = down ? "a shadow come 2 m down in 24 frames" : "and gone back up";
      const auto got = mean_of([&] { return go(down); });
      trail = std::max(trail, say(what, got, want, 0, all_rows));
      if (!down)
        for (const Band& band : bands) profile(got, want, band);
    }
    check(trail < 0.06, "a moving shadow leaves a trail");
  }

  if (crowd) {
    // Replay identical frame indices after clearing both histories. Compare every
    // output word, including low-energy pixels that disappear in the band means.
    const auto replay = [&] {
      list.Clear();
      first = true;
      now = 0;
      frame = 1;
      std::vector<uint32_t> samples;
      for (unsigned i = 0; i < 16; ++i) {
        step(i < 8 ? wall : clear, {key, fill}, i == 0);
        if (i == 0) check(in.lamp_count == 62, "crowded replay must exercise the 62-lamp guide");
        if (i == 7 || i == 8 || i == 15) {
          const auto image = gpu.ReadArray<uint32_t>(out.Get(), 4 * n);
          check(image.size() == 4 * n, "incomplete crowded light readback");
          samples.insert(samples.end(), image.begin(), image.end());
        }
      }
      return samples;
    };
    const auto original = replay();
    check(!original.empty() && original == replay(), "identical crowded light replays produced different pixels");
    direct_light::Shutdown();
    return;
  }

  // 4. What stands in a lamp's way. Hair, skin and eyes behind a sheet of a character's cut-out cards have the share
  // they let past (hair_light.hlsli), and so has what is marked as drawn on the skin (body_marks.hlsl; here a part of
  // the plain band by hand), every other surface nothing. And what stands within `lamp_clearance` of a lamp is let off
  // where the game leaves the lamp unshadowed (its own fitting), never where it shadows it (LampStop, there too).
  {
    const Band brow = {"brow", 40, 56, 1, 220, false}, beside = {"beside the brow", 56, 72, 1, 220, false};
    ComPtr<ID3D12Resource> marked;
    {
      std::vector<uint32_t> words(scene_fit::BufferBytes(width, height) / 4, 0u);
      const uint32_t row = FF7RT_BODY_MARKS_ROW(width);
      for (uint32_t y = 0; y < height; ++y)
        for (uint32_t x = brow.from; x < brow.to; ++x) words[FF7RT_BODY_MARKS_AT + y * row + x / 32] |= 1u << (x % 32);
      marked.Attach(gpu.Default(words.data(), words.size() * 4, 0, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    }
    if (!marked) {
      check(false, "no buffer of body marks");
      return;
    }
    in.fit = marked->GetGPUVirtualAddress();
    const lamps::Lamp near_lamp = lamp_at(wall_distance - 118, 0, 0, 90000, 10);  // 18 cm beyond the sheet
    auto near_shadowed = near_lamp;
    near_shadowed.extra = -1;
    const HistoryScene sheet = scenes(true, false, 4000);
    const double lets = in.hair_lets;
    struct Way {
      const char* what;
      const HistoryScene& scene;
      const lamps::Lamp& lamp;
      double body, others;
      float clearance = 25;
    };
    for (const Way& way :
         {Way{"a lamp behind a sheet of hair cards", cards, key, lets, 0},
          Way{"a lamp behind a character", body, key, 0, 0}, Way{"a lamp behind the set's wall", sheet, key, 0, 0},
          Way{"a lamp the game shadows, close behind a hood", body, near_shadowed, 0, 0, 200},
          Way{"one it leaves unshadowed there", body, near_lamp, 1, 1, 200}}) {
      const auto open = reference(clear, {way.lamp}, 64);
      const float clearance = std::exchange(in.lamp_clearance, way.clearance);
      const auto got = reference(way.scene, {way.lamp}, 64);
      in.lamp_clearance = clearance;
      say(way.what, got, open, 0, all_rows);
      for (const Band& band : bands) {
        const bool of_body = band.model == 3 || band.model == 5 || band.model == 7 || band.model == 9;
        if (&band == &bands[0]) continue;  // (its marked part and the rest, below)
        check(std::fabs(ratio(got, open, band, 0, all_rows) - (of_body ? way.body : way.others)) < 0.01,
              std::string(way.what) + ": the light on " + band.name);
      }
      const double on = ratio(got, open, brow, 0, all_rows), off = ratio(got, open, beside, 0, all_rows);
      std::printf("    a brow %.3f, beside it %.3f\n", on, off);
      check(std::fabs(on - way.body) < 0.01 && std::fabs(off - way.others) < 0.01,
            std::string(way.what) + ": the light on a brow, or beside it");
    }
    in.fit = fit->GetGPUVirtualAddress();
    // The contact shadow the game gives eyes, whatever the lamp: what the picture shows nearer beside a pixel, on the
    // way to the light, hides its highlight (all the light this eye has), and only an eye's.
    for (const auto& [lamp, what] : {std::pair{key, "a lamp"}}) {
      const auto open = reference(clear, {lamp}, 64);
      in.depth = handle(6);
      const auto got = reference(clear, {lamp}, 64);
      in.depth = handle(0);
      std::printf("  %s, every other column 1 cm nearer (the nearer, the farther):", what);
      for (const Band& band : bands) {
        double g[2] = {}, w[2] = {};
        for (size_t i = 0; i < n; ++i) {
          if (i % width < band.from || i % width >= band.to) continue;
          g[i % width % 2] += got[i];
          w[i % width % 2] += open[i];
        }
        const double nearer = g[0] / w[0], farther = g[1] / w[1];
        std::printf(" %.3f %.3f;", nearer, farther);
        check(std::fabs(nearer - 1) < 0.03, std::string(what) + ": the nearer columns' light on " + band.name);
        check(std::fabs(farther - (band.model == 9 ? 0 : 1)) < 0.01,
              std::string(what) + ": the farther columns' light on " + band.name);
      }
      std::printf("\n");
    }
  }

  // 5. The sun, as much of it on every pixel as the game's own light shader leaves: the artists' dimmer on what is
  // marked for it, and the fog region's. The game draws one of several regions a pixel, by a noise (its shader in the
  // Kalm capture, docs/recon.md); here that draw itself, over a thousand noise values.
  {
    struct Fog {
      float centre[3], radius, light;  // centre from the camera
    };
    const std::vector<Fog> spheres = {{{0, 0, 0}, 800, 0.2f},
                                      {{300, 100, -50}, 900, 1.5f},
                                      {{2000, 0, 0}, 500, 5},  // (the camera is not in it)
                                      {{0, 0, 0}, 1000, 9}};   // (past the three that count)
    const auto game = [&](const std::vector<Fog>& fog, int count, const double d[3]) {
      if (count == 1) return double{fog[0].light};
      if (count < 1) return 1.0;
      double ways[4] = {}, all = 0;
      for (int i = 0; i < std::min(count, 4); ++i) {
        // The ray to the pixel cuts the sphere round the camera at t and t'; the nearer of the two ways out, whichever
        // side of the camera it lies on.
        double b = 0, c = -double{fog[i].radius} * fog[i].radius;
        for (int k = 0; k < 3; ++k) {
          b -= 2 * d[k] * fog[i].centre[k];
          c += double{fog[i].centre[k]} * fog[i].centre[k];
        }
        const double inside = b * b - 4 * c;
        if (c >= 0 || inside < 0) continue;
        ways[i] = std::min(std::fabs((-b - std::sqrt(inside)) / 2), std::fabs((-b + std::sqrt(inside)) / 2));
        all += ways[i];
      }
      constexpr int kNoise = 1000;
      double sum = 0;
      for (int k = 0; k < kNoise; ++k) {
        const double at = (k + 0.5) / kNoise * all;
        double to = 0, light = 1;
        for (int i = 0; i < 4; ++i) {
          to += ways[i];
          if (to > at) {
            light = fog[i].light;
            break;
          }
        }
        sum += light;
      }
      return sum / kNoise;
    };
    std::memset(in.sun_rows, 0, sizeof(in.sun_rows));
    for (int i = 8; i < 11; ++i) in.sun_rows[i] = 1000;
    in.sun_rows[12] = -0.8f, in.sun_rows[13] = 0.3f, in.sun_rows[14] = 0.52f;
    in.sun_rows[24] = 0.00467f;
    in.has_sun = true;
    in.gbuffer_b = handle(7);
    const auto open = reference(clear, {}, 4);
    struct Dimmed {
      const char* what;
      bool scaled;
      float marked;
      int count;
      std::vector<Fog> fog;
    };
    const float camera[3] = {1200, -3400, 560};
    for (const Dimmed& way :
         {Dimmed{"the scales not asked for", false, 0.3f, 1, {{{0, 0, 0}, 1e6f, 0.4f}}},
          Dimmed{"none", true, 1, 1, {{{0, 0, 0}, 1e6f, 1}}}, Dimmed{"0.3 on the marked half", true, 0.3f, 0, {}},
          Dimmed{"0.3 on the marked half, the region's 0.4", true, 0.3f, 1, {{{0, 0, 0}, 1e6f, 0.4f}}},
          Dimmed{"a region with no sun", true, 1, 1, {{{0, 0, 0}, 1e6f, 0}}},
          Dimmed{"three regions, 0.5 on the marked half", true, 0.5f, 3, spheres}}) {
      SunScale kept;
      float rows[8][4] = {};
      for (size_t i = 0; i < way.fog.size(); ++i) {
        for (int k = 0; k < 3; ++k) rows[i][k] = camera[k] + way.fog[i].centre[k];
        rows[i][3] = way.fog[i].radius;
        rows[4 + i][0] = way.fog[i].light;
      }
      kept.Read(camera, way.marked, way.count, rows);
      auto dim_view = view;
      std::memcpy(dim_view.data() + FF7RT_VIEW_WORLD_CAMERA_ORIGIN / 4, camera, sizeof(camera));
      dim_view[FF7RT_VIEW_SUN_MODIFIER / 4] = way.marked;
      std::memcpy(dim_view.data() + FF7RT_VIEW_FOG_CONTEXTS / 4, &way.count, 4);
      std::memcpy(dim_view.data() + FF7RT_VIEW_FOG_REGIONS / 4, rows, sizeof(rows));
      ComPtr<ID3D12Resource> buffer;
      buffer.Attach(gpu.Upload(dim_view));
      in.view = buffer->GetGPUVirtualAddress();
      in.sun_scaled = way.scaled;
      const auto got = reference(clear, {}, 4);
      in.view = view_buffer->GetGPUVirtualAddress();
      in.sun_scaled = false;
      double worst = 0, sums[2][2] = {}, least = 1e9, most = 0, all_round = 0, on_cpu = 0;
      size_t dark = 0;
      const auto direction = [&](double x, double y, double d[3]) {
        d[0] = 1, d[1] = (2 * x / width - 1) * tan_x, d[2] = (1 - 2 * y / height) * tan_y;
        const double length = std::sqrt(1 + d[1] * d[1] + d[2] * d[2]);
        for (int k = 0; k < 3; ++k) d[k] /= length;
      };
      for (size_t i = 0; i < n; ++i) {
        if (!(open[i] > 0)) ++dark;
        double d[3];
        direction(static_cast<double>(i % width) + 0.5, static_cast<double>(i / width) + 0.5, d);
        const bool mark = i >= n / 2;
        const double right = way.scaled ? game(way.fog, way.count, d) : 1, is = got[i] / open[i];
        worst = std::max(worst, std::fabs(is - right));
        sums[mark][0] += is / static_cast<double>(n / 2);
        sums[mark][1] += right / static_cast<double>(n / 2);
        least = std::min(least, is);
        most = std::max(most, is);
        const float f[3] = {static_cast<float>(d[0]), static_cast<float>(d[1]), static_cast<float>(d[2])};
        if (way.scaled) on_cpu = std::max(on_cpu, std::fabs(kept.Region(f) - right));
      }
      constexpr int kDirections = 2000;
      for (int i = 0; i < kDirections; ++i) {
        const double z = 1 - (2.0 * i + 1) / kDirections, phi = 2.39996322972865 * i, s = std::sqrt(1 - z * z);
        const double d[3] = {s * std::cos(phi), s * std::sin(phi), z};
        all_round += game(way.fog, way.count, d) / kDirections;
      }
      std::printf(
          "  The sun, %s: %.3f and on the marked half %.3f (the game %.3f, %.3f), %.3f to %.3f, a pixel at most"
          " %.4f off; for the bounced light %.3f (all round %.3f)\n",
          way.what, sums[0][0], sums[1][0], sums[0][1], sums[1][1], least, most, worst, kept.Mean(), all_round);
      check(dark == 0 && worst < 0.004, std::string("the sun's light is not the game's: ") + way.what);
      check(on_cpu < 0.004 && std::fabs(kept.Mean() - all_round) < 0.02,
            std::string("the bounced light's sun is not the game's: ") + way.what);
    }
    in.gbuffer_b = handle(2);
    // Its rays, in the soft edge of the sheet's shadow under a sun as wide as a sixth of the sky's height: one a pixel,
    // which sees it whole or not at all, and four where the picture has not held the pixel for long: a cut's first
    // frame, what moves over the picture on its own, and what has come nearer since the frame before.
    in.sun_rows[24] = 0.15f;
    const auto lit = reference(clear, {}, 1);
    const auto parted = [&](bool low) {  // of the plain and the polished bands' pixels, how many see a part of it
      const auto got = picture();
      int parts = 0;
      for (size_t i = low ? n / 2 : 0; i < (low ? n : n / 2); ++i) {
        if (i % width >= bands[1].to) continue;
        const float share = got[i] / lit[i];
        parts += share > 0.05f && share < 0.95f;
      }
      return parts;
    };
    const HistoryScene edge = scenes(true, false, 60);
    settle(edge, {}, 4);
    const int still_up = parted(false), still_low = parted(true);
    step(edge, {}, true);
    const int cut_up = parted(false), cut_low = parted(true);
    settle(edge, {}, 4);
    in.velocity = handle(8);
    step(edge, {});
    const int run_up = parted(false), run_low = parted(true);
    in.velocity = handle(5);
    settle(edge, {}, 4);
    in.depth = handle(9);
    step(edge, {});
    const int near_up = parted(false), near_low = parted(true);
    in.depth = handle(0);
    std::printf(
        "  The sun's soft edge, pixels with a part of it (upper half, lower): still %d %d, a cut's first frame %d %d, "
        "the "
        "lower half moving %d %d, come nearer %d %d\n",
        still_up, still_low, cut_up, cut_low, run_up, run_low, near_up, near_low);
    check(still_up + still_low == 0 && cut_low > 100,
          "the sun's rays: one a pixel at rest, four in a cut's first frame");
    check(run_up == 0 && run_low > 100 && near_up == 0 && near_low > 50,
          "the sun's rays: four on what moves or has come into view, and nowhere else");
    in.has_sun = false;
  }
}

}  // namespace ff7rt::test
