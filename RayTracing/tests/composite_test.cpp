// Offline test of stage 5's way into the game's ambient composite (docs/plan.md, stage 5, "Step 1, our diffuse through
// the composite"), on Kalm's composite 14568 run from its dumped inputs (tests/dispatch_harness.hpp;
// tools/export_dispatch_reference.py writes the manifest) and patched as the add-on patches it (src/composite_patch.cpp).
// composite_test <dxc folder> <manifest> [--gbv]
//   1. The game's composite on its inputs: two runs alike bit for bit; every slot the dispatch did not read filled with
//      a view instead of null changes no texel (the dump holds everything the shader reads); and the output is the
//      capture's (RenderDoc's replay of the dispatch) bit for bit on all but at most 0.01% of the texels. (25 of
//      2,073,600 when written, isolated distant pixels at the top of the frame: the shader picks its probes by bounds
//      tests on the position it rebuilds from the depth, and a last bit two compilations of the same DXIL round
//      differently moves that choice there; the replay's compilation is not ours. The checks after this compare runs
//      of ours, which agree bit for bit.)
//   2. Patched (both modes assembled, signed and, with the folder's dxil.dll, validated), with B as SampleGI left it
//      (alpha 1): the output bit for bit the game's.
//   3. B the game's own diffuse irradiance product (the debug mode's output) with our marker: the output the game's
//      within B's rounding to half floats (every channel within 2^-9 of the larger, relatively, or 2^-20 absolutely).
//   4. B zero with our marker: no diffuse left, so the output's alpha (the diffuse's luminance added to what it held)
//      bit for bit as before the dispatch, its colour nowhere above the game's, and below it where the game had diffuse.
//   5. Other shaders the composite is not (SampleGI 14538, the base pass 11450) not taken for it and refused by the
//      patch; the composite's text without its AmbiguousLightB load refused too, with the reason.
// Exit code 0 when all of it holds and the debug layer reports no errors.
// SPDX-License-Identifier: MIT

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "composite_patch.hpp"
#include "dispatch_harness.hpp"
#include "gpu.hpp"
#include "shader_reflection.hpp"

namespace {

float HalfToFloat(uint16_t h) {
  const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 31, mantissa = h & 1023;
  float value;
  if (exponent == 0)
    value = std::ldexp(static_cast<float>(mantissa), -24);
  else if (exponent == 31)
    value = mantissa == 0 ? INFINITY : NAN;
  else
    value = std::ldexp(static_cast<float>(mantissa | 1024), static_cast<int>(exponent) - 25);
  return sign != 0 ? -value : value;
}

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
    std::printf("usage: composite_test <dxc folder> <manifest> [--gbv]\n");
    return 2;
  }
  const std::filesystem::path manifest = argv[2];
  const bool gbv = argc > 3 && std::string(argv[3]) == "--gbv";
  ff7rt::test::Gpu gpu;
  if (!gpu.Init(gbv)) return 2;
  std::string error;
  ff7rt::ShaderReflection dxc;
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

  // 1. The game's composite, as it is.
  const std::vector<uint8_t> game = run(composite.shader(), "the game's composite");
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
  std::printf("the game's composite offline: %zu texels, %zu unlike the capture's (largest difference %.3g, relative "
              "%.3g); the dispatch changed %zu of them\n",
              against_capture.texels, against_capture.differing, against_capture.max_absolute,
              against_capture.max_relative, added.differing);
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
  std::vector<uint8_t> ours, debug;
  std::string why;
  const auto started = std::chrono::steady_clock::now();
  const bool ours_made =
      ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kOurs, &ours, &why);
  const double patch_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
  if (!ours_made ||
      !ff7rt::composite::Patch(dxc, code.data(), code.size(), ff7rt::composite::Mode::kDebugDiffuse, &debug, &why)) {
    std::printf("the patch: %s\n", why.c_str());
    return 1;
  }
  std::printf("patched in %.1f ms: ours %zu bytes, the debug mode %zu (the game's %zu); validated by dxil.dll: %s\n",
              patch_ms, ours.size(), debug.size(), code.size(), dxc.validating() ? "yes" : "no (signed only)");
  const Difference untouched = Compare(run(ours, "ours, B the game's"), game);
  std::printf("ours with B as SampleGI left it: %zu texels unlike the game's (largest difference %.3g)\n",
              untouched.differing, untouched.max_absolute);
  check(untouched.differing == 0, "ours with B unmarked is not the game's composite bit for bit");

  // 3. B the game's own diffuse irradiance product, marked.
  const uint32_t b_id = composite.TextureAt(0, 14);  // EnvironmentIrradianceBTexture, t14
  const std::vector<uint8_t> sample_gi = composite.TextureTexels(b_id);
  check(b_id != 0 && sample_gi.size() == game.size(), "B (t14) is not in the dump");
  const std::vector<uint8_t> product = run(debug, "the debug mode");
  size_t lit = 0;
  for (size_t t = 0; t < product.size() / 8; ++t) lit += Channel(product, t, 0) + Channel(product, t, 1) > 0;
  if (!composite.SetTexture(b_id, Marked(&product, product.size() / 8), &error)) {
    std::printf("B: %s\n", error.c_str());
    return 1;
  }
  const Difference same_light = Compare(run(ours, "ours, B the game's product"), game, 1.0 / 512, 1.0 / (1 << 20));
  std::printf("ours with B the game's own diffuse irradiance (%zu texels with some), marked: %zu texels unlike the "
              "game's, %zu beyond B's rounding (largest difference %.3g, relative %.3g)\n",
              lit, same_light.differing, same_light.beyond, same_light.max_absolute, same_light.max_relative);
  check(lit > product.size() / 8 / 2, "the debug mode gave diffuse light on too few texels for a check");
  check(same_light.beyond == 0, "ours with the game's own diffuse irradiance is not the game's composite");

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
  std::printf("ours with B zero, marked: alpha unlike before the dispatch on %zu texels; colour above the game's on "
              "%zu, below it on %zu\n",
              alpha_moved, above, below);
  check(alpha_moved == 0, "with B zero the composite still added diffuse light (alpha)");
  check(above == 0, "with B zero the composite's colour went above the game's");
  check(below > game.size() / 8 / 4, "with B zero too few texels lost their diffuse light");
  if (!composite.SetTexture(b_id, sample_gi, &error)) std::printf("B: %s\n", error.c_str());

  // 5. What is not the composite is refused.
  const std::filesystem::path captures = manifest.parent_path().parent_path().parent_path();
  for (const std::filesystem::path& other :
       {manifest.parent_path().parent_path() / "eid_14538" / "shader_Compute.bin",
        captures / "meshdispatch_f8775_11450" / "eid_11450" / "shader_Mesh.bin"}) {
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
    const bool patched = load != std::string::npos &&
                         ff7rt::composite::PatchText(text, ff7rt::composite::Mode::kOurs, &reason);
    std::printf("the composite without its AmbiguousLightB load: the patch %s (%s)\n", patched ? "applied" : "refused",
                reason.c_str());
    check(load != std::string::npos && !patched, "a composite of another shape was patched");
  }

  const UINT64 errors = gpu.DebugErrors();
  check(errors == 0, std::to_string(errors) + " debug layer errors");
  std::printf("%s\n", wrong == 0 ? "PASS" : "FAIL");
  return wrong == 0 ? 0 : 1;
}
