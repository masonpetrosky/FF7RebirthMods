// Offline test of stage 5's way into the game's ambient composite (docs/plan.md, stage 5, "Step 1, our diffuse through
// the composite"), on Kalm's composite 14568 run from its dumped inputs (tests/dispatch_harness.hpp;
// tools/export_dispatch_reference.py writes the manifest) and patched as the add-on patches it
// (src/composite_patch.cpp). composite_test <dxc folder> <manifest> [--gbv]
//   1. The game's composite on its inputs: two runs alike bit for bit; every slot the dispatch did not read filled with
//      a view instead of null changes no texel (the dump holds everything the shader reads); and the output is the
//      capture's (RenderDoc's replay of the dispatch) bit for bit on all but at most 0.01% of the texels. (25 of
//      2,073,600 when written, isolated distant pixels at the top of the frame: the shader picks its probes by bounds
//      tests on the position it rebuilds from the depth, and a last bit two compilations of the same DXIL round
//      differently moves that choice there; the replay's compilation is not ours. The checks after this compare runs
//      of ours, which agree bit for bit.)
//   2. Patched (both modes assembled, signed and, with the folder's dxil.dll, validated), with B as SampleGI left it
//      (alpha 1): the output bit for bit the game's.
//   The material's AO (stage 5 step 2: ours keeps it, the detail no ray of ours sees, with the light that bounces about
//      in it: the game's own factor where its screen-space AO is open, check 6): what the patch takes for it
//      (the debug mode kDebugMaterialAo) is G-buffer C's alpha on every texel, and 1 on the eyes', where the game
//      takes the AO texture's squared, within the debug output's rounding (2^-10).
//   2b. The ambient light of the game's that B has no part in (AmbiguousLightB: one black texel in most frames, a
//      picture in the Mythril Mine and in Chapter 12's cabin) stays under ours as it is under the game's: with B zero,
//      marked or not, the output's alpha is the same. The checks after this one do without it.
//   3. B the game's own diffuse irradiance product (the debug mode's output) with our marker: where the material's AO
//      is 1, the output the game's within B's rounding to half floats (every channel within 2^-9 of the larger,
//      relatively, or 2^-20 absolutely); elsewhere check 6's per-channel rule says it. The same of the clone with
//      both paths, on the game's own reflections and on reflections of ours marked on part of the picture.
//   3c. What the composite makes of the game's bake by our own reading of it (src/bake_grid.hlsl, ShownExact), by which
//      the sky's votes go: the composite's probe light on all but 0.1% of the texels but the eyes', within 2%.
//   3d. The artists' part of the light on what we light (src/fill_mark.h): B's alpha alone asking for a third of the
//      game's bake, by its brightness as SampleGI stores it, the output is the one with a third of the composite's own
//      probe light in B: within 5% on all but 0.1% of the texels, and within 2% on all but 1%. With two thirds in B it
//      is the one with all of that light, with a sixth the one with half. Where the artists dim their light for the
//      shot (Chapter 12's cabin) that third is the least there is: two thirds stay two thirds, and a sixth becomes a
//      third. (The bake in the colour it is stored in, for what it is worth.)
//   4. B zero with our marker: no diffuse left, so the output's alpha (the diffuse's luminance added to what it held)
//      bit for bit as before the dispatch, its colour nowhere above the game's, and below it where the game had
//      diffuse.
//   5. Other shaders the composite is not (SampleGI 14538, the base pass 11450) not taken for it and refused by the
//      patch; the composite's text without its AmbiguousLightB load refused too, with the reason.
//   6. In game form (src/gi.cpp, as the add-on runs it at SampleGI's dispatch): SampleGI offline (A and B the
//      capture's on all but 0.01%), then our marker pass after it in the same list through the descriptor of B the
//      game's dispatch used: B's colour untouched bit for bit, its alpha the marker wherever SampleGI's was valid, A
//      untouched; and the patched composite on that B: where the game's AO is below one half, the diffuse brighter
//      than the game's on at least 90% of the texels (the AO gone from the ambient, session 35's check); per channel,
//      wherever the diffuse is at least a quarter of the output, ours's diffuse against the game's (each output less
//      the one with B zero) B times the painted shade against the game's product on all but 0.01% (the patch changes
//      nothing else), the painted shade being the game's own factor with its AO texture at 1. Printed
//      for session 35: the output's luminance against the game's where the AO is at least 0.95 and below one half,
//      and its parts, B against the game's sum before its AO (the composite's steering toward B, which the marker
//      drops too; the debug mode kDebugSum) and the game's AO and multi-bounce factor.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "bake_grid.hpp"
#include "common/dxc.hpp"
#include "composite_bakes.hpp"
#include "composite_patch.hpp"
#include "dispatch_harness.hpp"
#include "fill_mark.h"
#include "gi.hpp"
#include "gpu.hpp"
#include "kBakeShownExact.h"
#include "pfm.hpp"
#include "view_layout.h"

namespace {

using ff7rt::test::FloatToHalf;
using ff7rt::test::HalfToFloat;

float Channel(const std::vector<uint8_t>& image, size_t texel, int c) {
  uint16_t h;
  memcpy(&h, image.data() + texel * 8 + c * 2, 2);
  return HalfToFloat(h);
}

// Two RGBA16F images: texels that differ in any bit, the largest difference of a channel (absolute, and relative to
// the larger magnitude), and texels with a channel outside the tolerance (relative or absolute, whichever is larger).
struct Difference {
  size_t texels = 0, differing = 0, beyond = 0;
  double max_absolute = 0, max_relative = 0;
};
Difference Compare(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, double relative = 0,
                   double absolute = 0) {
  Difference d;
  d.texels = std::min(a.size(), b.size()) / 8;
  for (size_t t = 0; t < d.texels; ++t) {
    if (memcmp(a.data() + t * 8, b.data() + t * 8, 8) == 0) continue;
    ++d.differing;
    bool beyond = false;
    for (int c = 0; c < 4; ++c) {
      const double fx = Channel(a, t, c), fy = Channel(b, t, c), diff = std::fabs(fx - fy);
      const double scale = std::max(std::fabs(fx), std::fabs(fy));
      d.max_absolute = std::max(d.max_absolute, diff);
      if (scale > 0) d.max_relative = std::max(d.max_relative, diff / scale);
      beyond = beyond || diff > std::max(relative * scale, absolute);
    }
    d.beyond += beyond;
  }
  return d;
}

// The same picture: no texel in 100,000 unlike, and those by the last bit of a channel alone. (The driver compiles a
// patched shader anew and may round a sum the other way: one texel of a close-up of 2026-12-23.)
bool Same(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, const Difference& d) {
  for (size_t i = 0; d.differing != 0 && i + 1 < std::min(a.size(), b.size()); i += 2) {
    int16_t x, y;
    memcpy(&x, a.data() + i, 2);
    memcpy(&y, b.data() + i, 2);
    if (std::abs(x - y) > 1) return false;
  }
  return a.size() == b.size() && d.differing <= d.texels / 100000;
}

// What the composite makes of the bake by our reading, from the tables it has bound (bake_grid.hlsl, ShownExact):
// twelve floats a texel, the light over pi in nits (then 1 where it has pictures), what of the pictures falls on the
// surface, and their mean. Empty, with why, when it could not be run.
std::vector<float> ShownByUs(ff7rt::test::Gpu& gpu, const ff7r::Dxc& dxc, ff7rt::test::DispatchHarness& composite,
                             uint32_t height, float pre_exposure, std::string* why) {
  namespace grid = ff7rt::bake_grid;
  grid::VoteInputs bound;
  uint32_t param = 0, slot = 0;
  if (!ff7rt::test::BoundAtComposite(dxc, composite, &bound, why) || !composite.SlotOf("srv", 14, 0, &param, &slot))
    return {};
  D3D12_DESCRIPTOR_RANGE1 ranges[5];
  D3D12_ROOT_PARAMETER1 extra[5];
  for (UINT i = 0; i < 5; ++i) {
    ranges[i] = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                 1,
                 i,
                 0,
                 D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE,
                 0};
    extra[i] = ff7rt::compute::RootTable(&ranges[i]);
  }
  ID3D12RootSignature* const root = grid::MakeRoot(gpu.device, grid::Reader::kComposite, extra, 5, why);
  ID3D12PipelineState* const pipeline =
      root == nullptr ? nullptr
                      : ff7rt::compute::MakePipeline(gpu.device, root, kBakeShownExact, sizeof(kBakeShownExact),
                                                     "the light the composite shows", why);
  if (pipeline == nullptr) return {};
  grid::Inputs& in = bound.bakes;
  const D3D12_GPU_DESCRIPTOR_HANDLE textures[5] = {bound.depth, bound.gbuffer_a, bound.gbuffer_b, bound.gbuffer_d,
                                                   composite.SlotHandle(param, slot)};
  const uint32_t width = composite.width();
  ID3D12Resource* const out = gpu.Uav(size_t{width} * height * 48);
  in.grid = out->GetGPUVirtualAddress();
  if (!composite.Run(composite.shader(), nullptr, why, [&](ID3D12GraphicsCommandList* list) {
        list->SetComputeRootSignature(root);
        grid::Bind(list, in);
        struct {
          uint32_t width, height;
          float pre_exposure;
        } const constants = {width, height, pre_exposure};
        list->SetComputeRoot32BitConstants(grid::kParamConstants, 3, &constants, 0);
        for (UINT i = 0; i < 5; ++i) list->SetComputeRootDescriptorTable(grid::kParams + i, textures[i]);
        list->SetPipelineState(pipeline);
        list->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
      }))
    return {};
  std::vector<float> light = gpu.ReadArray<float>(out, size_t{width} * height * 12);
  out->Release();
  pipeline->Release();
  root->Release();
  return light;
}

// B (RGBA16F) with `rgb` from an image (or zero) and alpha our marker, 2.
std::vector<uint8_t> Marked(const std::vector<uint8_t>* rgb, size_t texels) {
  std::vector<uint8_t> b(texels * 8, 0);
  for (size_t t = 0; t < texels; ++t) {
    if (rgb != nullptr) memcpy(b.data() + t * 8, rgb->data() + t * 8, 6);
    const uint16_t two = 0x4000;
    memcpy(b.data() + t * 8 + 6, &two, 2);
  }
  return b;
}

}  // namespace

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  if (argc < 3) {
    std::printf(
        "usage: composite_test <dxc folder> <manifest> [--gbv] [--sample <manifest>] [--mesh <shader>] "
        "[--specular-out <file>] [--shown <light.pfm> <mirrored.pfm> <artists.pfm> <prefix>] [--lights <prefix>]\n");
    return 2;
  }
  const std::filesystem::path manifest = argv[2];
  const auto captures = manifest.parent_path().parent_path().parent_path();
  auto sample_manifest = manifest.parent_path().parent_path() / "eid_14538" / "manifest.txt";
  auto mesh_shader = captures / "meshdispatch_f8775_11450" / "eid_11450" / "shader_Mesh.bin";
  bool gbv = false;
  std::string specular_out;  // stage 6 (docs/plan.md, "The path tracer's first piece"): the game's specular alone
  std::string shown[4];      // our light in nits, what surfaces mirror of it, the artists' part of it (nits, and how
                             // large a part of their bake's), and where the pictures go
  std::string lights;        // where the pictures of the bake's light go
  for (int i = 3; i < argc; ++i) {
    if (std::string(argv[i]) == "--gbv") gbv = true;
    if (std::string(argv[i]) == "--sample" && i + 1 < argc) sample_manifest = argv[++i];
    if (std::string(argv[i]) == "--mesh" && i + 1 < argc) mesh_shader = argv[++i];
    if (std::string(argv[i]) == "--specular-out" && i + 1 < argc) specular_out = argv[++i];
    if (std::string(argv[i]) == "--shown" && i + 4 < argc)
      for (std::string& path : shown) path = argv[++i];
    if (std::string(argv[i]) == "--lights" && i + 1 < argc) lights = argv[++i];
  }
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7r::Dxc dxc;
  const std::filesystem::path dirs[] = {argv[1]};
  if (!dxc.Initialize(dirs, 1, &error)) {
    std::printf("dxcompiler: %s\n", error.c_str());
    return 2;
  }
  ff7rt::test::DispatchHarness composite;
  if (!composite.Load(gpu, manifest, &error)) {
    std::printf("harness: %s\n", error.c_str());
    return 2;
  }
  int wrong = 0;
  const auto check = [&](bool ok, const std::string& what) {
    if (!ok) {
      ++wrong;
      std::printf("  FAIL: %s\n", what.c_str());
    }
  };
  const auto run = [&](const std::vector<uint8_t>& shader, const char* what) {
    std::vector<uint8_t> out;
    if (!composite.Run(shader, &out, &error)) {
      std::printf("%s: %s\n", what, error.c_str());
      std::exit(1);
    }
    return out;
  };

  const auto finish = [&]() {
    const UINT64 errors = gpu.DebugErrors();
    check(errors == 0, std::to_string(errors) + " debug layer errors");
    std::printf("debug layer errors: %llu%s\n%s\n", static_cast<unsigned long long>(errors),
                gbv ? " (GPU-based validation on)" : "", wrong == 0 ? "PASS" : "FAIL");
    return wrong == 0 ? 0 : 1;
  };

  // 1. The game's composite, as it is.
  std::vector<uint8_t> game = run(composite.shader(), "the game's composite");

  // --specular-out: the game's specular as the composite adds it (pre-exposed), its output less the same with SSR
  // (0, 0, 0, 1), which takes the reflection R to nothing (its log-space blend toward SSR's colour at weight 1):
  // float32 rgb a texel, then the test ends.
  if (!specular_out.empty()) {
    const uint32_t ssr_id = composite.TextureAt(0, 9);  // ScreenSpaceReflectionsTexture, t9
    const std::vector<uint8_t> ssr = composite.TextureTexels(ssr_id);
    if (ssr_id == 0 || ssr.size() != game.size()) {
      std::printf("SSR (t9) is not in the dump\n");
      return 1;
    }
    std::vector<uint8_t> none(ssr.size(), 0);
    for (size_t t = 0; t < none.size() / 8; ++t) {
      const uint16_t one = 0x3C00;
      memcpy(none.data() + t * 8 + 6, &one, 2);
    }
    if (!composite.SetTexture(ssr_id, none, &error)) {
      std::printf("SSR: %s\n", error.c_str());
      return 1;
    }
    const std::vector<uint8_t> without = run(composite.shader(), "the game's composite with no reflection");
    std::vector<float> specular(game.size() / 8 * 3, 0.0f);
    double sum = 0;
    for (size_t t = 0; t < game.size() / 8; ++t)
      for (int c = 0; c < 3; ++c) {
        specular[t * 3 + c] = Channel(game, t, c) - Channel(without, t, c);
        sum += specular[t * 3 + c];
      }
    std::ofstream f(specular_out, std::ios::binary);
    f.write(reinterpret_cast<const char*>(specular.data()), static_cast<std::streamsize>(specular.size() * 4));
    std::printf("the game's specular (%u x %u, float32 rgb) written to %s: its mean %.4g a channel\n",
                composite.width(), static_cast<unsigned>(game.size() / 8 / composite.width()), specular_out.c_str(),
                sum / static_cast<double>(specular.size()));
    const UINT64 errors = gpu.DebugErrors();
    std::printf("debug layer errors: %llu\n%s\n", static_cast<unsigned long long>(errors),
                f && errors == 0 ? "PASS" : "FAIL");
    return f && errors == 0 ? 0 : 1;
  }
  // --shown: the frame under a light of ours (probes_test's --images) as the player's clone composes it, beside the
  // game's own and the scene before either, in nits and before the subsurface pass; then the test ends.
  if (!shown[0].empty()) {
    const auto view = ff7rt::test::ReadFile(manifest.parent_path() / "cb_Compute_View.bin");
    const auto surface = composite.TextureTexels(composite.TextureAt(0, 4));  // G-buffer B, blue first
    const auto screen = composite.TextureTexels(composite.TextureAt(0, 9));   // the game's screen-space reflections
    const uint32_t width = composite.width(), height = static_cast<uint32_t>(game.size() / 8 / width);
    std::vector<float> light, mirrored, artists;
    float pre_exposure = 0;
    if (view.size() >= 2632) memcpy(&pre_exposure, view.data() + 2628, 4);
    std::vector<uint8_t> clone;
    std::string why;
    if (!(pre_exposure > 0) || surface.size() != game.size() / 2 || screen.size() != game.size() ||
        !ff7rt::test::ReadPfm(shown[0], width, height, &light) ||
        !ff7rt::test::ReadPfm(shown[1], width, height, &mirrored) ||
        !ff7rt::test::ReadPfm(shown[2], width, height, &artists) ||
        !ff7rt::composite::Patch(dxc, composite.shader().data(), composite.shader().size(),
                                 ff7rt::composite::Mode::kOurs, &clone, &why, true)) {
      std::printf("--shown: the pictures are not of this frame, or no clone: %s\n", why.c_str());
      return 1;
    }
    std::vector<uint8_t> b(game.size()), ssr(game.size());
    const auto put = [](std::vector<uint8_t>* texels, size_t t, const float* rgb, float scale, float alpha) {
      const uint16_t half[4] = {FloatToHalf(std::min(rgb[0] * scale, 60000.0f)),
                                FloatToHalf(std::min(rgb[1] * scale, 60000.0f)),
                                FloatToHalf(std::min(rgb[2] * scale, 60000.0f)), FloatToHalf(alpha)};
      memcpy(texels->data() + t * 8, half, 8);
    };
    for (size_t t = 0; t < game.size() / 8; ++t) {
      put(&b, t, &light[t * 3], pre_exposure, 2.0f);
      const uint16_t mark = ff7rt::fill_mark::MarkOf(artists[t * 3] * pre_exposure, artists[t * 3 + 1]);
      memcpy(b.data() + t * 8 + 6, &mark, 2);
      // The artists' share of what is mirrored, about as reflections.hlsl's ReflectRrOut has it (that of the diffuse
      // light, which goes by how open the surface is too; less its rule for a screen's part out of all proportion):
      // whole on hair, skin and what has no rays of its own (glossy.hlsli, OwnReflection at the Performance tier), else
      // as rough as the surface is.
      const uint32_t model = surface[t * 4 + 3] & 15u;
      const float rough = surface[t * 4] / 255.0f, metal = surface[t * 4 + 2] / 255.0f;
      const bool own = model != 2 && model != 3 && model != 5 && model != 7 && (metal >= 0.10f || rough < 0.20f);
      const float x = std::clamp((rough - 0.10f) / 0.52f, 0.0f, 1.0f);
      const float fill = std::max(artists[t * 3 + 1], 0.0f) * (own ? x * x * (3 - 2 * x) : 1.0f);
      const float open = 1 - std::clamp(Channel(screen, t, 3), 0.0f, 1.0f);
      float rgb[3];
      for (int c = 0; c < 3; ++c)
        rgb[c] = mirrored[t * 3 + c] * pre_exposure + std::max(Channel(screen, t, c), 0.0f) * (1 - open * open) * fill;
      put(&ssr, t, rgb, 1.0f, 2.0f + fill * open * open);
    }
    if (!composite.SetTexture(composite.TextureAt(0, 14), b, &error) ||
        !composite.SetTexture(composite.TextureAt(0, 9), ssr, &error)) {
      std::printf("--shown: %s\n", error.c_str());
      return 1;
    }
    const auto ours = run(clone, "the player's clone on our light");
    const auto write = [&](const std::vector<uint8_t>& image, const char* name) {
      std::vector<float> rgb(image.size() / 8 * 3);
      for (size_t t = 0; t < image.size() / 8; ++t)
        for (int c = 0; c < 3; ++c) rgb[t * 3 + c] = Channel(image, t, c) / pre_exposure;
      ff7rt::test::WritePfm(shown[3] + name, width, height, rgb);
    };
    write(composite.before(), "_before.pfm");
    write(game, "_game.pfm");
    write(ours, "_ours.pfm");
    return finish();
  }
  // --lights: the bake's light in nits over pi as SampleGI gives it (_bake.pfm, -1 where it gives none), and by the
  // reflection's direction (_mirrored.pfm); as the composite shows it, by its own probe terms steered toward it
  // (_steered.pfm); and what our reading has of the pictures (_along.pfm, _mean.pfm). Then the test ends.
  if (!lights.empty()) {
    const auto view = ff7rt::test::ReadFile(manifest.parent_path() / "cb_Compute_View.bin");
    const uint32_t width = composite.width(), height = static_cast<uint32_t>(game.size() / 8 / width);
    float pre_exposure = 0;
    if (view.size() >= 2632) memcpy(&pre_exposure, view.data() + 2628, 4);
    std::vector<uint8_t> clone;
    std::string why;
    if (!(pre_exposure > 0) || !ff7rt::composite::Patch(dxc, composite.shader().data(), composite.shader().size(),
                                                        ff7rt::composite::Mode::kDebugProbeLight, &clone, &why)) {
      std::printf("--lights: no clone: %s\n", why.c_str());
      return 1;
    }
    const auto bake = composite.TextureTexels(composite.TextureAt(0, 14));
    const auto steered = run(clone, "the composite's own light from the bake");
    const auto write = [&](const std::vector<uint8_t>& image, const char* name) {
      std::vector<float> rgb(game.size() / 8 * 3);
      for (size_t t = 0; t < game.size() / 8; ++t)
        for (int c = 0; c < 3; ++c)
          rgb[t * 3 + c] = Channel(bake, t, 3) > 0 ? Channel(image, t, c) / pre_exposure : -1.0f;
      ff7rt::test::WritePfm(lights + name, width, height, rgb);
    };
    write(bake, "_bake.pfm");
    write(composite.TextureTexels(composite.TextureAt(0, 13)), "_mirrored.pfm");
    write(steered, "_steered.pfm");
    const std::vector<float> read = ShownByUs(gpu, dxc, composite, height, pre_exposure, &why);
    check(!read.empty(), "our reading of what the composite shows: " + why);
    for (int part = 0; part < 3 && !read.empty(); ++part) {
      std::vector<float> rgb(read.size() / 4);
      for (size_t t = 0; t < rgb.size() / 3; ++t)
        for (int c = 0; c < 3; ++c) rgb[t * 3 + c] = read[t * 12 + part * 4 + c];
      constexpr const char* kNames[] = {"_read.pfm", "_along.pfm", "_mean.pfm"};
      ff7rt::test::WritePfm(lights + kNames[part], width, height, rgb);
    }
    return finish();
  }
  const Difference run_to_run = Compare(game, run(composite.shader(), "the game's composite, again"));
  std::printf("the game's composite twice offline: %zu texels unlike\n", run_to_run.differing);
  check(run_to_run.differing == 0, "two runs of the game's composite differ");
  {
    ff7rt::test::DispatchHarness filled;
    std::vector<uint8_t> with_fill;
    if (!filled.Load(gpu, manifest, &error, true) || !filled.Run(filled.shader(), &with_fill, &error)) {
      std::printf("the filled harness: %s\n", error.c_str());
      return 1;
    }
    const Difference fill = Compare(game, with_fill);
    std::printf("with the %u slots the dispatch did not read filled: %zu texels unlike\n", filled.filled_slots(),
                fill.differing);
    check(fill.differing == 0, "the shader reads slots the dump does not hold");
  }
  const Difference against_capture = Compare(game, composite.expected());
  const Difference added = Compare(composite.before(), composite.expected());
  std::printf(
      "the game's composite offline: %zu texels, %zu unlike the capture's (largest difference %.3g, relative "
      "%.3g); the dispatch changed %zu of them\n",
      against_capture.texels, against_capture.differing, against_capture.max_absolute, against_capture.max_relative,
      added.differing);
  check(against_capture.differing <= against_capture.texels / 10000,
        "the game's composite offline is unlike the capture's on more than 0.01% of the texels");
  std::string where;
  for (size_t t = 0; t < against_capture.texels && against_capture.differing != 0; ++t)
    if (memcmp(game.data() + t * 8, composite.expected().data() + t * 8, 8) != 0)
      where += " " + std::to_string(t % composite.width()) + "," + std::to_string(t / composite.width());
  if (!where.empty()) std::printf("  the texels unlike the capture's:%s\n", where.c_str());

  // 2. Patched, both modes; B as SampleGI left it.
  const std::vector<uint8_t>& code = composite.shader();
  check(ff7rt::composite::IsComposite(code.data(), code.size()), "the composite is not recognized by its names");
  std::vector<uint8_t> ours, debug, sum_code;
  std::string why;
  const auto started = std::chrono::steady_clock::now();
  const bool ours_made =
      ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kOurs, &ours, &why);
  const double patch_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  if (!ours_made ||
      !ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kDebugDiffuse, &debug, &why) ||
      !ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kDebugSum, &sum_code, &why)) {
    std::printf("the patch: %s\n", why.c_str());
    return 1;
  }
  std::printf("patched in %.1f ms: ours %zu bytes, the debug mode %zu (the game's %zu); validated by dxil.dll: %s\n",
              patch_ms, ours.size(), debug.size(), code.size(), dxc.validating() ? "yes" : "no (signed only)");
  const std::vector<uint8_t> unmarked = run(ours, "ours, B the game's");
  const Difference untouched = Compare(unmarked, game);
  std::printf("ours with B as SampleGI left it: %zu texels unlike the game's (largest difference %.3g)\n",
              untouched.differing, untouched.max_absolute);
  check(Same(unmarked, game, untouched), "ours with B unmarked is not the game's composite");

  // The material's own AO, which ours keeps: G-buffer C's alpha (t5), and an eye's (shading model 9, G-buffer B t4)
  // 1; what the patch takes for it (the debug mode kDebugMaterialAo: it times PreExposure).
  const std::vector<uint8_t> composite_view = ff7rt::test::ReadFile(manifest.parent_path() / "cb_Compute_View.bin");
  float pre_exposure = 0;
  if (composite_view.size() >= 2632) memcpy(&pre_exposure, composite_view.data() + 2628, 4);
  const std::vector<uint8_t> gbuffer_b = composite.TextureTexels(composite.TextureAt(0, 4));
  const std::vector<uint8_t> gbuffer_c = composite.TextureTexels(composite.TextureAt(0, 5));
  const size_t game_texels = game.size() / 8;
  const auto is_eye = [&](size_t t) { return t * 4 + 3 < gbuffer_b.size() && (gbuffer_b[t * 4 + 3] & 15) == 9; };
  const auto material_ao = [&](size_t t) {
    return is_eye(t) ? 1.0 : t * 4 + 3 < gbuffer_c.size() ? gbuffer_c[t * 4 + 3] / 255.0 : 0.0;
  };
  {
    std::vector<uint8_t> located_code;
    if (!ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kDebugMaterialAo, &located_code,
                                 &why)) {
      std::printf("the material AO's debug mode: %s\n", why.c_str());
      return 1;
    }
    const std::vector<uint8_t> located = run(located_code, "the material AO's debug mode");
    size_t compared = 0, eyes = 0, unlike = 0, below_one = 0, below_09 = 0;
    for (size_t t = 0; t < game_texels; ++t) {
      eyes += is_eye(t);
      ++compared;
      const double m = material_ao(t);
      below_one += m < 1;
      below_09 += m < 0.9;
      // (Half floats have steps of 2^-24 where a noon's exposure makes them small.)
      unlike += std::fabs(Channel(located, t, 1) / pre_exposure - m) > 1.0 / 1024 + std::exp2(-24.0) / pre_exposure;
    }
    std::printf(
        "the material's AO the patch keeps: on %zu texels G-buffer C's alpha, on the %zu of eyes among them 1, but on "
        "%zu; below 1 on %zu, below 0.9 on %zu\n",
        compared, eyes, unlike, below_one, below_09);
    check(pre_exposure > 0 && compared > game_texels / 2 && unlike == 0,
          "the material's AO the patch keeps is not G-buffer C's alpha");
  }

  // 3. B the game's own diffuse irradiance product, marked: where the material's AO is 1 (ours keeps it), the game's.
  const uint32_t b_id = composite.TextureAt(0, 14);  // EnvironmentIrradianceBTexture, t14
  const std::vector<uint8_t> sample_gi = composite.TextureTexels(b_id);
  check(b_id != 0 && sample_gi.size() == game.size(), "B (t14) is not in the dump");

  // 2b. The game's ambient light that is not in B.
  const uint32_t other_id = composite.TextureAt(0, 12);  // AmbiguousLightBTexture, t12
  if (const std::vector<uint8_t> other = composite.TextureTexels(other_id); other.size() == game.size()) {
    std::vector<uint8_t> black(game.size(), 0);
    for (size_t t = 0; t < game_texels; ++t) {
      const uint16_t one = 0x3C00;
      memcpy(black.data() + t * 8 + 6, &one, 2);
    }
    if (!composite.SetTexture(b_id, black, &error)) return 1;
    const auto under_game = run(code, "the game's composite, B zero");
    if (!composite.SetTexture(b_id, Marked(nullptr, game_texels), &error)) return 1;
    const auto under_ours = run(ours, "ours, B zero, with the game's other light");
    size_t there = 0, unlike = 0;
    for (size_t t = 0; t < game_texels; ++t) {
      const double before = Channel(composite.before(), t, 3), a = Channel(under_game, t, 3),
                   b = Channel(under_ours, t, 3);
      there += b > before;
      unlike += std::fabs(a - b) > std::max(std::fabs(a), std::fabs(b)) / 512;
    }
    std::printf("the game's other ambient light: on %zu texels, unlike under ours on %zu\n", there, unlike);
    check(there > 0 && unlike == 0, "the game's other ambient light is not the same under ours");
    if (!composite.SetTexture(other_id, std::vector<uint8_t>(other.size(), 0), &error) ||
        !composite.SetTexture(b_id, sample_gi, &error))
      return 1;
    game = run(code, "the game's composite without its other light");
  }
  // The two live clones with reflections. Compare a mixture of marked and original
  // SSR against itself while switching between native and marked diffuse input.
  // This exercises both markers in the same invocation on a real view, including sky.
  std::vector<uint8_t> combined, reflection_only;
  const uint32_t ssr_input = composite.TextureAt(0, 9);
  const auto captured_ssr = composite.TextureTexels(ssr_input);
  if (!ssr_input || captured_ssr.size() != game.size() || !(pre_exposure > 0)) {
    std::printf("No matching half-float SSR input or exposure\n");
    return 2;
  }
  auto traced_ssr = captured_ssr;
  for (size_t t = 0; t < game_texels; ++t) {
    if ((t & 48) == 0) continue;
    const uint16_t value[4] = {FloatToHalf(180 * pre_exposure), FloatToHalf(95 * pre_exposure),
                               FloatToHalf(12 * pre_exposure),
                               FloatToHalf(2 + (static_cast<float>((t >> 4) & 3u) - 1.0f) * 0.5f)};
    memcpy(traced_ssr.data() + t * 8, value, 8);
  }
  for (bool both : {false, true}) {
    const auto mode = both ? ff7rt::composite::Mode::kOurs : ff7rt::composite::Mode::kProbes;
    auto& shader = both ? combined : reflection_only;
    if (!ff7rt::composite::Patch(dxc, code.data(), code.size(), mode, &shader, &why, true)) {
      std::printf("The specular patch: %s\n", why.c_str());
      return 1;
    }
    check(Compare(run(shader, "original diffuse and SSR"), game).differing == 0,
          "an inactive player clone changed the image");
  }

  // A full share of the local reflection capture, with no light from the ray,
  // must retain the game's contact shadows even at a material with no cavity AO.
  // The original shader round-trips D through exp2(log2(max(1e-9, D))).
  // Allow one normal half ULP and one subnormal step in the final image.
  {
    std::vector<uint8_t> room(captured_ssr.size(), 0);
    if (!composite.SetTexture(ssr_input, room, &error)) return 1;
    const auto original_room = run(code, "game reflection capture only");
    const uint16_t full = FloatToHalf(3.0f);
    for (size_t t = 0; t < game_texels; ++t) memcpy(room.data() + t * 8 + 6, &full, sizeof(full));
    if (!composite.SetTexture(ssr_input, room, &error)) return 1;
    const auto marked_room = run(reflection_only, "marked reflection capture only");
    const Difference contact = Compare(marked_room, original_room, std::ldexp(1., -10), std::ldexp(1., -24));
    std::printf("Reflection capture contact: %zu of %zu texels outside one half ULP, largest relative error %.6g\n",
                contact.beyond, contact.texels, contact.max_relative);
    check(contact.texels == game_texels && !contact.beyond, "reflection capture lost the game's occlusion");
    if (!composite.SetTexture(ssr_input, captured_ssr, &error)) return 1;
  }

  const std::vector<uint8_t> product = run(debug, "the debug mode");
  size_t lit = 0;
  for (size_t t = 0; t < product.size() / 8; ++t) lit += Channel(product, t, 0) + Channel(product, t, 1) > 0;
  if (!composite.SetTexture(b_id, Marked(&product, product.size() / 8), &error)) {
    std::printf("B: %s\n", error.c_str());
    return 1;
  }
  {
    const auto check_product = [&](const std::vector<uint8_t>& shader, const std::vector<uint8_t>& expected,
                                   bool all_open) {
      const auto same = run(shader, "ours, B the game's product");
      size_t compared = 0, beyond = 0;
      for (size_t t = 0; t < game_texels; ++t) {
        if (!all_open && material_ao(t) < 1) continue;
        ++compared;
        bool off = false;
        for (int c = 0; c < 4; ++c) {
          const double x = Channel(same, t, c), y = Channel(expected, t, c);
          off = off || std::fabs(x - y) > std::max(std::max(std::fabs(x), std::fabs(y)) / 512, 1.0 / (1 << 20));
        }
        beyond += off;
      }
      std::printf("Game diffuse product (%zu lit). Material AO %s 1 on %zu texels, %zu beyond rounding.\n", lit,
                  all_open ? "forced to" : "naturally", compared, beyond);
      check(beyond == 0, "marked product changed the composite at unit material AO");
      return compared;
    };
    check(lit > product.size() / 8 / 2, "the debug mode gave diffuse light on too few texels for a check");
    size_t covered = check_product(ours, game, false);
    check_product(combined, game, false);
    // Both markers in one picture: what the clone for reflections alone gives on the game's light.
    if (!composite.SetTexture(ssr_input, traced_ssr, &error)) return 1;
    if (!composite.SetTexture(b_id, sample_gi, &error)) return 1;
    const auto reflected = run(reflection_only, "the game's light with traced reflections");
    if (!composite.SetTexture(b_id, Marked(&product, product.size() / 8), &error)) return 1;
    check_product(combined, reflected, false);
    if (!composite.SetTexture(ssr_input, captured_ssr, &error)) return 1;
    const size_t changed = Compare(reflected, game).differing;
    std::printf("Traced reflections changed %zu texels\n", changed);
    check(changed > game_texels / 8, "the reflections' marker was ignored");
    if (covered <= game_texels / 4 && gbuffer_c.size() == 4 * game_texels) {
      // Some scenes (the mine carts) have few fully open surfaces. Keep the
      // real comparison and add a controlled one with unit material AO.
      // Regenerate BOTH the native scene and the product with that input.
      auto open = gbuffer_c;
      for (size_t i = 3; i < open.size(); i += 4) open[i] = 255;
      const auto c_id = composite.TextureAt(0, 5);
      if (!composite.SetTexture(b_id, sample_gi, &error) || !composite.SetTexture(c_id, open, &error)) return 1;
      const auto native = run(code, "the game's composite with unit material AO");
      const auto light = run(debug, "the game's diffuse product with unit material AO");
      if (!composite.SetTexture(b_id, Marked(&light, light.size() / 8), &error)) return 1;
      covered = check_product(ours, native, true);
      if (!composite.SetTexture(c_id, gbuffer_c, &error)) return 1;
    }
    check(covered > game_texels / 4, "too few unit material AO texels for the product comparison");
  }

  // 3b. Stage 5's probes (kProbes): B the game's own steered probe light D_B (the debug mode kDebugProbeLight),
  // marked: the game's composite on every texel within B's rounding, for kProbes replaces D_B alone and keeps the
  // game's AmbiguousLightB, m, shaped AO and multi-bounce factor (the probes' brief, check 5).
  {
    std::vector<uint8_t> probes_code, light_code;
    if (!ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kProbes, &probes_code, &why) ||
        !ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kDebugProbeLight, &light_code,
                                 &why)) {
      std::printf("the probes' patch: %s\n", why.c_str());
      return 1;
    }
    if (!composite.SetTexture(b_id, sample_gi, &error)) {  // D_B from the game's own B
      std::printf("B: %s\n", error.c_str());
      return 1;
    }
    std::vector<uint8_t> probe_light = run(light_code, "the probe light's debug mode");
    const Difference with_games_b = Compare(run(probes_code, "the probes' patch, B the game's"), game);
    if (!composite.SetTexture(b_id, Marked(&probe_light, probe_light.size() / 8), &error)) {
      std::printf("B: %s\n", error.c_str());
      return 1;
    }
    const std::vector<uint8_t> same = run(probes_code, "the probes' patch, B the game's D_B");
    size_t lit_texels = 0, beyond = 0;
    for (size_t t = 0; t < game_texels; ++t) {
      lit_texels += Channel(probe_light, t, 0) + Channel(probe_light, t, 1) > 0;
      bool off = false;
      for (int c = 0; c < 4; ++c) {
        const double x = Channel(same, t, c), y = Channel(game, t, c);
        off = off || std::fabs(x - y) > std::max(std::max(std::fabs(x), std::fabs(y)) / 512, 1.0 / (1 << 20));
      }
      beyond += off;
    }
    std::printf(
        "the probes' patch (kProbes, %zu bytes): with B as SampleGI left it %zu texels unlike the game's; with "
        "B the game's own probe light D_B (on %zu texels), marked: %zu of %zu texels beyond B's rounding\n",
        probes_code.size(), with_games_b.differing, lit_texels, beyond, game_texels);
    check(with_games_b.differing == 0 && lit_texels > game_texels / 2 && beyond == 0,
          "the probes' patch with the game's own D_B is not the game's composite");

    // 3c. The same light by our own reading of the game's bakes and pictures.
    if (!composite.SetTexture(b_id, sample_gi, &error)) {
      std::printf("B: %s\n", error.c_str());
      return 1;
    }
    const std::vector<float> read =
        ShownByUs(gpu, dxc, composite, static_cast<uint32_t>(game_texels / composite.width()), pre_exposure, &why);
    check(read.size() == game_texels * 12, "our reading of the light the composite shows: " + why);
    size_t compared = 0, unlike = 0;
    for (size_t t = 0; t < game_texels && read.size() == game_texels * 12; ++t) {
      if (is_eye(t) || read[t * 12 + 3] == 0 || Channel(sample_gi, t, 3) == 0) continue;
      ++compared;
      bool off = false;
      for (int c = 0; c < 3; ++c) {
        const double x = read[t * 12 + c] * pre_exposure, y = Channel(probe_light, t, c);
        off = off || std::fabs(x - y) > std::max(0.02 * std::max(x, y), 1e-4);
      }
      unlike += off;
    }
    std::printf("the light the composite shows by our reading of the bakes: on %zu texels, unlike the game's on %zu\n",
                compared, unlike);
    check(compared > game_texels / 4 && unlike * 1000 <= compared, "our reading of the light the composite shows");

    // 3d. A third of the bake asked for by the mark alone, over two thirds of the light the composite makes of the bake
    // and over a sixth of it: against a third of that light, all of it and half. Where the artists dim theirs for the
    // shot (the View's modifier under 1, on what is marked for it: Chapter 12's cabin), that third is no addition but
    // the least there is: against two thirds and a third. And a third of the bake as it is stored in B.
    constexpr float kPart = 1.0f / 3;
    enum Given { kMarkAlone, kThird, kMarkOverMuch, kMuch, kMarkOverLittle, kLittle, kStored, kGiven };
    float left = 1;
    if (composite_view.size() >= FF7RT_VIEW_AMBIENT_MODIFIER + sizeof(left))
      memcpy(&left, composite_view.data() + FF7RT_VIEW_AMBIENT_MODIFIER, sizeof(left));
    size_t dimmed_texels = 0;
    std::vector<uint8_t> given[kGiven], outputs[kGiven];
    for (auto& texels : given) texels.assign(game_texels * 8, 0);
    for (size_t t = 0; t < game_texels; ++t) {
      const bool baked = Channel(sample_gi, t, 3) != 0,
                 dimmed = left < 1 && t * 4 + 3 < gbuffer_b.size() && (gbuffer_b[t * 4 + 3] & 16) != 0;
      dimmed_texels += dimmed;
      double y = 0;
      for (int c = 0; c < 3; ++c) {
        constexpr double kLuminance[] = {0.2126, 0.7152, 0.0722};
        const float as_stored = baked ? Channel(sample_gi, t, c) : 0.0f,
                    probe = baked ? Channel(probe_light, t, c) : 0.0f;
        y += kLuminance[c] * as_stored;
        const float third = probe * kPart, much = 2 * third, little = third / 2, laid = dimmed ? 0 : third;
        const float of[kGiven] = {
            0, third, much, much + laid, little, dimmed ? third : little + laid, as_stored * kPart};
        for (int i = 0; i < kGiven; ++i) {
          const uint16_t half = FloatToHalf(of[i]);
          memcpy(given[i].data() + t * 8 + c * 2, &half, 2);
        }
      }
      const uint16_t mark = ff7rt::fill_mark::MarkOf(static_cast<float>(y) * kPart, baked ? kPart : 0.0f);
      const uint16_t none = ff7rt::fill_mark::kMarkOurs;
      for (int i = 0; i < kGiven; ++i)
        memcpy(given[i].data() + t * 8 + 6,
               i == kMarkAlone || i == kMarkOverMuch || i == kMarkOverLittle ? &mark : &none, 2);
    }
    for (int i = 0; i < kGiven; ++i) {
      if (!composite.SetTexture(b_id, given[i], &error)) return 1;
      outputs[i] = run(ours, "ours, a third of the bake");
    }
    struct Apart {
      size_t near_by = 0, far_off = 0;  // by more than 2%, by more than 5%
      double most = 0;
    };
    const auto apart = [&](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
      Apart d;
      for (size_t t = 0; t < game_texels; ++t) {
        double off = 0;
        for (int c = 0; c < 3; ++c) {
          const double x = Channel(a, t, c), y = Channel(b, t, c);
          if (std::fabs(x - y) > 1e-4) off = std::max(off, std::fabs(x - y) / std::max(x, y));
        }
        d.near_by += off > 0.02;
        d.far_off += off > 0.05;
        d.most = std::max(d.most, off);
      }
      return d;
    };
    const Apart alone = apart(outputs[kMarkAlone], outputs[kThird]),
                over = apart(outputs[kMarkOverMuch], outputs[kMuch]),
                little = apart(outputs[kMarkOverLittle], outputs[kLittle]),
                plain = apart(outputs[kStored], outputs[kThird]);
    std::printf(
        "a third of the bake by the mark, against a third of the light it is shown as: more than 2%% off on %zu texels "
        "of %zu, more than 5%% on %zu, at most by %.3f; over two thirds of that light in B %zu, %zu, %.3f, over a "
        "sixth %zu, %zu, %.3f (the least there is on the %zu whose light the artists dim, to %.3f; added on the "
        "others); in the colour it is stored in %zu, %zu, %.3f\n",
        alone.near_by, game_texels, alone.far_off, alone.most, over.near_by, over.far_off, over.most, little.near_by,
        little.far_off, little.most, dimmed_texels, left, plain.near_by, plain.far_off, plain.most);
    check(alone.near_by * 100 <= game_texels && alone.far_off * 1000 <= game_texels &&
              over.near_by * 1000 <= game_texels && over.far_off * 10000 <= game_texels &&
              little.near_by * 100 <= game_texels && little.far_off * 1000 <= game_texels,
          "the artists' part of the light is not what the game shows of it");
  }

  // 4. B zero, marked: the diffuse gone.
  if (!composite.SetTexture(b_id, Marked(nullptr, game.size() / 8), &error)) {
    std::printf("B: %s\n", error.c_str());
    return 1;
  }
  const std::vector<uint8_t> dark = run(ours, "ours, B zero");
  size_t alpha_moved = 0, above = 0, below = 0;
  for (size_t t = 0; t < game.size() / 8; ++t) {
    alpha_moved += memcmp(dark.data() + t * 8 + 6, composite.before().data() + t * 8 + 6, 2) != 0;
    bool any_above = false, any_below = false;
    for (int c = 0; c < 3; ++c) {
      const float d = Channel(dark, t, c), g = Channel(game, t, c);
      any_above = any_above || d > g * (1 + 1.0 / 1024) + 1e-7;
      any_below = any_below || d < g * (1 - 1.0 / 512);
    }
    above += any_above;
    below += any_below;
  }
  std::printf(
      "ours with B zero, marked: alpha unlike before the dispatch on %zu texels; colour above the game's on "
      "%zu, below it on %zu\n",
      alpha_moved, above, below);
  check(alpha_moved == 0, "with B zero the composite still added diffuse light (alpha)");
  check(above == 0, "with B zero the composite's colour went above the game's");
  check(below > game.size() / 8 / 4, "with B zero too few texels lost their diffuse light");
  if (!composite.SetTexture(b_id, sample_gi, &error)) std::printf("B: %s\n", error.c_str());

  // 5. What is not the composite is refused.
  for (const std::filesystem::path& other : {sample_manifest.parent_path() / "shader_Compute.bin", mesh_shader}) {
    const std::vector<uint8_t> bytes = ff7rt::test::ReadFile(other);
    std::vector<uint8_t> refused;
    std::string reason;
    const bool taken = !bytes.empty() && ff7rt::composite::IsComposite(bytes.data(), bytes.size());
    const bool patched = !bytes.empty() && ff7rt::composite::Patch(dxc, bytes.data(), bytes.size(),
                                                                   ff7rt::composite::Mode::kOurs, &refused, &reason);
    std::printf("%s: %s, the patch %s (%s)\n", other.filename().string().c_str(),
                taken ? "taken for the composite" : "not the composite", patched ? "applied" : "refused",
                reason.c_str());
    check(!bytes.empty() && !taken && !patched, other.string() + " is taken for the composite or patched");
  }
  {
    std::string text;
    dxc.Disassemble(code.data(), code.size(), &text, &error);
    const size_t load = text.find("@dx.op.textureLoad.f32(i32 66, %dx.types.Handle %1437,");
    std::string reason;
    if (load != std::string::npos) {
      const size_t start = text.rfind('\n', load) + 1, end = text.find('\n', load);
      text.erase(start, end - start + 1);  // AmbiguousLightB's load gone: its channels read an undefined value
    }
    const bool patched =
        load != std::string::npos && ff7rt::composite::PatchText(text, ff7rt::composite::Mode::kOurs, &reason);
    std::printf("the composite without its AmbiguousLightB load: the patch %s (%s)\n", patched ? "applied" : "refused",
                reason.c_str());
    check(load != std::string::npos && !patched, "a composite of another shape was patched");
  }

  // 6. In game form (docs/plan.md, "Step 1 in game"): SampleGI (Kalm 14538) offline, then our marker pass after it in
  // the same list through the descriptor of B the game's dispatch used (as the add-on runs it there), then the patched
  // composite on that B.
  {
    std::string gi_error;
    check(ff7rt::gi::Initialize(gpu.device, &gi_error), "the ambient light's passes: " + gi_error);
    ff7rt::test::DispatchHarness sample;
    std::vector<uint8_t> a_game;
    if (!sample.Load(gpu, sample_manifest, &error) || sample.uav_count() != 2 ||
        !sample.Run(sample.shader(), &a_game, &error)) {
      std::printf("SampleGI: %s\n", error.empty() ? "not its two UAVs" : error.c_str());
      return 1;
    }
    const std::vector<uint8_t> b_game = sample.UavTexels(1);
    const size_t texels = b_game.size() / 8;
    const Difference a_capture = Compare(a_game, sample.expected(0)), b_capture = Compare(b_game, sample.expected(1));
    std::printf("SampleGI offline: A unlike the capture's on %zu texels, B on %zu\n", a_capture.differing,
                b_capture.differing);
    check(a_capture.differing <= texels / 10000 && b_capture.differing <= texels / 10000,
          "SampleGI offline is unlike the capture's on more than 0.01% of the texels");
    const D3D12_GPU_DESCRIPTOR_HANDLE b_uav = sample.SlotHandle(sample.UavParam(1), sample.UavSlot(1));
    // The pixels SampleGI's groups cover, as the add-on gives them to our pass (its thread group size by reflection).
    uint32_t group[3] = {};
    check(dxc.ThreadGroupSize(sample.shader().data(), sample.shader().size(), group) && group[0] == 8 &&
              group[1] == 8 && group[2] == 1,
          "SampleGI's thread group size is not read as 8 x 8 x 1");
    std::vector<uint8_t> a_after;
    if (!sample.Run(sample.shader(), &a_after, &error, [&](ID3D12GraphicsCommandList* list) {
          ff7rt::gi::Record(list, ff7rt::gi::Mode::kMarker, b_uav, sample.groups()[0] * group[0],
                            sample.groups()[1] * group[1]);
        })) {
      std::printf("SampleGI and our pass: %s\n", error.c_str());
      return 1;
    }
    const std::vector<uint8_t> b_marked = sample.UavTexels(1);
    size_t colour_moved = 0, valid = 0, marked = 0, wrong_alpha = 0;
    for (size_t t = 0; t < texels; ++t) {
      colour_moved += memcmp(b_marked.data() + t * 8, b_game.data() + t * 8, 6) != 0;
      const float before = Channel(b_game, t, 3), after = Channel(b_marked, t, 3);
      valid += before != 0;
      marked += after == 2;
      wrong_alpha += before != 0 ? after != 2 : after != before;
    }
    const size_t a_moved = Compare(a_after, a_game).differing;
    std::printf(
        "our marker pass after SampleGI: B's colour unlike SampleGI's on %zu texels, its alpha marked on %zu "
        "(SampleGI's valid %zu), wrong on %zu; A unlike on %zu\n",
        colour_moved, marked, valid, wrong_alpha, a_moved);
    check(colour_moved == 0 && wrong_alpha == 0 && marked == valid && a_moved == 0,
          "the marker pass changed more than B's alpha where SampleGI found light");
    check(valid > texels / 2, "SampleGI found probe light on too few texels for a check");
    // The patched composite on that B: where the game's AO darkens the ambient, its diffuse comes out brighter (the
    // alpha adds the diffuse's luminance).
    if (!composite.SetTexture(b_id, b_marked, &error)) {
      std::printf("B: %s\n", error.c_str());
      return 1;
    }
    const std::vector<uint8_t> bake = run(ours, "ours, B the bake marked");
    const std::vector<uint8_t> ao = composite.TextureTexels(composite.TextureAt(0, 10));  // AmbientOcclusionTexture
    // At holes (common around sky and water) compare ALL channels to the
    // unpatched game, even if other sources gave those pixels a nonzero
    // diffuse term.
    const auto is_ours = [&](size_t t) { return Channel(b_marked, t, 3) == 2; };
    if (texels != game_texels || bake.size() != game.size() || b_marked.size() != b_game.size()) {
      std::printf("Incompatible SampleGI and composite sizes.\n");
      return 1;
    }
    size_t occluded = 0, brighter = 0, unmarked_count = 0, changed_holes = 0;
    for (size_t t = 0; t < texels; ++t) {
      if (!is_ours(t)) {
        ++unmarked_count;
        changed_holes += std::memcmp(bake.data() + t * 8, game.data() + t * 8, 8) != 0;
        continue;
      }
      // (Where the material's own AO is low, ours is as dark by that.)
      if (t >= ao.size() || ao[t] >= 128 || material_ao(t) < 0.5) continue;
      if (Channel(game, t, 3) <= Channel(composite.before(), t, 3)) continue;
      ++occluded;
      brighter += Channel(bake, t, 3) > Channel(game, t, 3);
    }
    std::printf("SampleGI unmarked pixels: %zu, changed %zu\n", unmarked_count, changed_holes);
    check(unmarked_count == texels - valid && !changed_holes, "a pixel without a marker lost game lighting");
    std::printf(
        "the composite with that B: where the game's AO is below one half and the material's is not (%zu texels with "
        "diffuse light), the diffuse brighter than the game's on %zu\n",
        occluded, brighter);
    check(occluded > 1000 && brighter * 10 > occluded * 9,
          "with the bake marked, the diffuse did not come out brighter where the game's AO darkened it");
    // Change only the screen-space AO texture: the game's light follows it, ours keeps the material's AO alone, on
    // eyes too, whose material's the game takes from the same texture (above). What the game then takes of its light is
    // the painted shade: the material's AO and what bounces about in it.
    std::vector<uint8_t> painted_product, painted_sum;
    {
      const auto ao_id = composite.TextureAt(0, 10);
      if (ao.size() != texels || !composite.SetTexture(ao_id, std::vector<uint8_t>(ao.size(), 255), &error)) return 1;
      const auto ours_open = run(ours, "marked irradiance without screen-space AO");
      if (!composite.SetTexture(b_id, sample_gi, &error)) return 1;
      const auto game_open = run(composite.shader(), "native bake without screen-space AO");
      painted_product = run(debug, "the game's product without screen-space AO");
      painted_sum = run(sum_code, "the sum of its light without screen-space AO");
      if (!composite.SetTexture(ao_id, ao, &error) || !composite.SetTexture(b_id, b_marked, &error)) return 1;
      if (game_open.size() != game.size() || ours_open.size() != game.size()) return 1;
      size_t responds = 0, unexpected = 0, weak_material = 0, other = 0;
      for (size_t t = 0; t < texels; ++t) {
        if (!is_ours(t)) continue;
        const auto alpha = [t](const auto& data) { return Channel(data, t, 3); };
        responds += alpha(game_open) != alpha(game);
        unexpected += alpha(ours_open) != alpha(bake);
        if (ao[t] >= 128 || alpha(game) <= alpha(composite.before()) || alpha(bake) > alpha(game)) continue;
        if (material_ao(t) < 0.5) ++weak_material;
        else ++other;
      }
      std::printf(
          "Isolated screen AO: %zu native changes, %zu of ours. Did not brighten: %zu with material AO < 0.5, %zu "
          "others\n",
          responds, unexpected, weak_material, other);
      check(responds > 1000 && !unexpected, "screen AO applied to our light");
    }
    // What session 35's key shows: the output's luminance against the game's where the game's AO is at least 0.95 (243
    // of 255) and where it is below one half, at texels with diffuse light. The marker also drops the composite's
    // steering toward B and AmbiguousLightB, so the open texels change too (by B against the game's sum, below).
    const auto luminance = [](const std::vector<uint8_t>& image, size_t t) {
      return 0.2126 * Channel(image, t, 0) + 0.7152 * Channel(image, t, 1) + 0.0722 * Channel(image, t, 2);
    };
    std::vector<double> open, shaded;
    for (size_t t = 0; t < texels && t < ao.size(); ++t) {
      const double g = luminance(game, t);
      if (g <= 0 || Channel(game, t, 3) <= Channel(composite.before(), t, 3)) continue;
      const double change = luminance(bake, t) / g - 1;
      if (ao[t] >= 243) open.push_back(change);
      if (ao[t] < 128) shaded.push_back(change);
    }
    const auto percentile = [](std::vector<double> v, double p) {
      if (v.empty()) return 0.0;
      const size_t i = std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size() - 1) + 0.5));
      std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i), v.end());
      return v[i];
    };
    size_t within = 0;
    for (const double c : open) within += std::fabs(c) <= 0.05;
    std::printf(
        "the picture with that B: where the game's AO is at least 0.95 (%zu texels with diffuse light), the "
        "output's luminance within 5%% of the game's on %zu (changes at the 5th, 50th, 95th percentiles %+.3f "
        "%+.3f %+.3f); where it is below one half, %+.3f %+.3f %+.3f\n",
        open.size(), within, percentile(open, 0.05), percentile(open, 0.5), percentile(open, 0.95),
        percentile(shaded, 0.05), percentile(shaded, 0.5), percentile(shaded, 0.95));
    check(open.size() > 1000 && shaded.size() > 1000, "too few open or shaded texels with diffuse light for a check");
    // The patch changes nothing else: per channel, ours's diffuse against the game's (each output less the one with B
    // zero, check 4: the reflections alone) is B times the painted shade against the game's product (check 3's debug
    // mode), within the outputs' rounding to half floats, where the diffuse is at least a quarter of the output.
    size_t compared = 0, unexplained = 0, darker = 0;
    double largest = 0, painted_mean = 0, material_mean = 0;
    for (size_t t = 0; t < texels; ++t)
      for (int c = 0; c < 3; ++c) {
        if (!is_ours(t)) continue;
        const double g = Channel(game, t, c), d = Channel(dark, t, c), o = Channel(bake, t, c);
        const double p = Channel(product, t, c), light = Channel(painted_sum, t, c);
        if (p <= 0 || light <= 0 || g - d < 0.25 * g) continue;
        const double painted = Channel(painted_product, t, c) / light, b = Channel(b_marked, t, c) * painted;
        ++compared;
        painted_mean += painted;
        material_mean += material_ao(t);
        darker += painted < material_ao(t) - 1.0 / 256;
        const double predicted = d + b / p * (g - d);
        const double off = std::fabs(o - predicted) / std::max(std::fabs(o), std::fabs(predicted));
        largest = std::max(largest, off);
        unexplained += off > 1.0 / 128;
      }
    std::printf(
        "  ours's diffuse against the game's, channel by channel where it is at least a quarter of the output "
        "(%zu): B times the painted shade against the game's product on all but %zu (largest relative "
        "difference %.2g); that shade is %.3f in the mean, the material's AO alone %.3f, above it on %zu\n",
        compared, unexplained, largest, painted_mean / double(std::max<size_t>(compared, 1)),
        material_mean / double(std::max<size_t>(compared, 1)), darker);
    check(compared > texels && unexplained <= compared / 10000,
          "with the bake marked, the picture changed by more than B against the game's diffuse");
    check(painted_mean > material_mean && darker == 0, "the painted shade has no bounce");
    if (!composite.SetTexture(b_id, sample_gi, &error)) std::printf("B: %s\n", error.c_str());
    // What makes the change, from the game's own diffuse (B as SampleGI left it): the sum before the AO and
    // multi-bounce factor (the debug mode kDebugSum) against B, the steering's and AmbiguousLightB's part, and the
    // product (the debug mode kDebugDiffuse, check 3) against the sum, the AO's and multi-bounce factor's.
    const std::vector<uint8_t> sum = run(sum_code, "the sum's debug mode");
    std::vector<double> steer_open, steer_shaded, ao_open, ao_shaded;
    for (size_t t = 0; t < texels && t < ao.size(); ++t) {
      const double s = luminance(sum, t), p = luminance(product, t), g = luminance(game, t);
      if (s <= 0 || p <= 0 || g <= 0 || Channel(game, t, 3) <= Channel(composite.before(), t, 3)) continue;
      if (ao[t] >= 243) {
        steer_open.push_back(luminance(sample_gi, t) / s);
        ao_open.push_back(p / s);
      }
      if (ao[t] < 128) {
        steer_shaded.push_back(luminance(sample_gi, t) / s);
        ao_shaded.push_back(p / s);
      }
    }
    std::printf(
        "  its parts: B against the game's sum before its AO (the steering's part) at the 5th, 50th, 95th "
        "percentiles %.3f %.3f %.3f where the AO is at least 0.95, %.3f %.3f %.3f below one half; the AO and "
        "multi-bounce factor %.3f %.3f %.3f and %.3f %.3f %.3f\n",
        percentile(steer_open, 0.05), percentile(steer_open, 0.5), percentile(steer_open, 0.95),
        percentile(steer_shaded, 0.05), percentile(steer_shaded, 0.5), percentile(steer_shaded, 0.95),
        percentile(ao_open, 0.05), percentile(ao_open, 0.5), percentile(ao_open, 0.95), percentile(ao_shaded, 0.05),
        percentile(ao_shaded, 0.5), percentile(ao_shaded, 0.95));
    ff7rt::gi::Shutdown();
  }

  // 7. With the original SSR the clone must give the game's exact result. For a ray colour C
  //    (marker 2), compare the increment over a black ray with the game's increment at SSR alpha 1.
  //    Retaining only the material cavity on rays cannot make the result dimmer. Where fully open
  //    both increments must agree (a close-up has no such place: opened for these runs). A half capture (black ray,
  //    marker 2.5) adds half the game's D with the game's full specular occlusion. Checks above cover the full capture.
  {
    std::vector<uint8_t> reflections;
    if (!ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kOurs, &reflections, &why,
                                 true)) {
      std::printf("the specular patch: %s\n", why.c_str());
      return 1;
    }
    const uint32_t ssr_id = composite.TextureAt(0, 9);  // ScreenSpaceReflectionsTexture, t9
    const std::vector<uint8_t> ssr = composite.TextureTexels(ssr_id);
    const std::vector<uint8_t> as_left = run(reflections, "the specular patch, SSR the game's");
    const Difference same = Compare(as_left, game);
    std::printf("the clone with the specular path, SSR as the game left it: %zu texels unlike the game's\n",
                same.differing);
    check(Same(as_left, game, same), "the specular path with SSR unmarked is not the game's composite");
    const uint32_t ao_id = composite.TextureAt(0, 10), c_id = composite.TextureAt(0, 5);  // AmbientOcclusionTexture
    const std::vector<uint8_t> captured_ao = composite.TextureTexels(ao_id);
    std::vector<uint8_t> ao = captured_ao, cavity = gbuffer_c;
    if (ao.size() != game_texels || cavity.size() != 4 * game_texels) {
      std::printf("the AO (t10) or G-buffer C (t5) is not in the dump\n");
      return 1;
    }
    size_t naturally = 0;
    for (size_t t = 0; t < game_texels; ++t) naturally += ao[t] == 255 && cavity[t * 4 + 3] == 255;
    const bool opened = naturally < 500;
    if (opened) {
      std::fill(ao.begin(), ao.end(), uint8_t{255});
      for (size_t i = 3; i < cavity.size(); i += 4) cavity[i] = 255;
      if (!composite.SetTexture(ao_id, ao, &error) || !composite.SetTexture(c_id, cavity, &error)) return 1;
    }
    const auto filled = [&](const float rgb[3], float alpha) {
      std::vector<uint8_t> texels(ssr.size(), 0);
      uint16_t h[4];
      for (int c = 0; c < 3; ++c) h[c] = FloatToHalf(rgb[c]);
      h[3] = FloatToHalf(alpha);
      for (size_t t = 0; t < texels.size() / 8; ++t) memcpy(texels.data() + t * 8, h, 8);
      return texels;
    };
    const float none[3] = {0, 0, 0};
    const float colour[3] = {2000 * pre_exposure, 1500 * pre_exposure, 1000 * pre_exposure};
    std::vector<uint8_t> outputs[6];
    const struct {
      const float* rgb;
      float alpha;
      bool patched;
    } runs[6] = {{colour, 2, true}, {none, 2, true},    {colour, 1, false},
                 {none, 1, false},  {none, 2.5f, true}, {none, 0, false}};
    for (int i = 0; i < 6; ++i) {
      if (!composite.SetTexture(ssr_id, filled(runs[i].rgb, runs[i].alpha), &error)) {
        std::printf("SSR: %s\n", error.c_str());
        return 1;
      }
      outputs[i] = run(runs[i].patched ? reflections : code, "the specular checks");
    }
    if (!composite.SetTexture(ssr_id, ssr, &error)) std::printf("SSR: %s\n", error.c_str());
    if (opened && (!composite.SetTexture(ao_id, captured_ao, &error) || !composite.SetTexture(c_id, gbuffer_c, &error)))
      return 1;
    const auto lum = [](const std::vector<uint8_t>& image, size_t t) {
      return 0.2126 * Channel(image, t, 0) + 0.7152 * Channel(image, t, 1) + 0.0722 * Channel(image, t, 2);
    };
    size_t specular_lit = 0, less = 0, open = 0, open_unlike = 0;
    double largest = 0;
    for (size_t t = 0; t < game_texels; ++t) {
      const double mine = lum(outputs[0], t) - lum(outputs[1], t), theirs = lum(outputs[2], t) - lum(outputs[3], t);
      const double tolerance = std::ldexp(std::max(lum(outputs[0], t), lum(outputs[2], t)), -9) + 1e-7;
      if (!(mine > tolerance)) continue;
      ++specular_lit;
      less += theirs > mine + tolerance;
      if (ao[t] == 255 && cavity[t * 4 + 3] == 255) {
        ++open;
        const double off = std::fabs(theirs - mine);
        largest = std::max(largest, off / mine);
        open_unlike += off > tolerance;
      }
    }
    std::printf(
        "  SSR ours (C, 2) against the game's (C, 1): specular on %zu texels, the game's above ours on %zu; "
        "where the occlusion is%s 1 (%zu) unlike on %zu (largest relative difference %.2g)\n",
        specular_lit, less, opened ? " made" : "", open, open_unlike, largest);
    check(specular_lit > game_texels / 2 && less == 0 && open >= 500 && open_unlike <= open / 10000,
          "the specular path is not the game's R without its occlusion");
    size_t sky_lit = 0, sky_less = 0, sky_open = 0, sky_open_unlike = 0;
    double sky_largest = 0;
    for (size_t t = 0; t < game_texels; ++t) {
      const double mine = lum(outputs[4], t) - lum(outputs[1], t),
                   theirs = 0.5 * (lum(outputs[5], t) - lum(outputs[3], t));
      const double tolerance = std::ldexp(std::max(lum(outputs[4], t), lum(outputs[5], t)), -9) + 1e-7;
      if (!(theirs > tolerance)) continue;
      ++sky_lit;
      sky_less += theirs > mine + tolerance;
      if (ao[t] == 255 && cavity[t * 4 + 3] == 255) {
        ++sky_open;
        const double off = std::fabs(theirs - mine);
        sky_largest = std::max(sky_largest, off / theirs);
        sky_open_unlike += off > tolerance;
      }
    }
    std::printf(
        "  SSR ours (0, 2.5) against half the game's captures (SSR alpha 0): on %zu texels, the game's above "
        "ours on %zu; where the occlusion is 1 (%zu) unlike on %zu (largest relative difference %.2g)\n",
        sky_lit, sky_less, sky_open, sky_open_unlike, sky_largest);
    check(sky_lit > game_texels / 2 && sky_less == 0 && sky_open >= 500 && sky_open_unlike <= sky_open / 10000,
          "the sky share did not retain the game's reflection capture");
  }

  return finish();
}
