// Subsurface and motion-blur inputs for Ray Reconstruction.
// SPDX-License-Identifier: MIT

#include <bit>
#include <cmath>

#include "addon/addon_counters.hpp"
#include "addon/light_pass_internal.hpp"
#include "addon/pass_history.hpp"
#include "gpu/compute.hpp"
#include "reconstruction/blur_guide.hpp"
#include "reconstruction/glare.hpp"
#include "reconstruction/motion_blur.hpp"
#include "reconstruction/sss_guide.hpp"

namespace ff7rt::addon {

using ff7rt::gpu_crash::Mark;
using ff7rt::gpu_crash::Marker;

namespace {
GuideCounters counters;
}  // namespace
const GuideCounters& ReadGuideCounters() {
  return counters;
}

namespace {
GuideDemand subsurface;
}  // namespace
void RequestSubsurface() {
  subsurface.Request();
}
uint64_t SubsurfaceDraws() {
  return subsurface.Draws();
}

bool AtGlare(command_list* cmd_list, CommandListData& data) {
  if (!GiOn() || !g_gi_ready || !data.usable || data.in_render_pass || data.rtv_count != 1 ||
      data.viewport_count != 1 || data.scissor_count != 1)
    return false;
  ++counters.glare_draws;
  device* dev = cmd_list->get_device();
  auto* target = PlainTarget(dev, data.rtvs[0]);
  if (!target) return false;
  const auto d = target->GetDesc();
  const auto& v = data.viewports[0];
  const auto& s = data.scissors[0];
  if (v.TopLeftX || v.TopLeftY || v.Width != d.Width || v.Height != d.Height || s.left || s.top ||
      s.right != static_cast<LONG>(d.Width) || s.bottom != static_cast<LONG>(d.Height))
    return false;

  // The shader uses the destination's inverse size. The unused forward size can contain unrelated data.
  const auto* globals = PixelConstants(data, ff7r::Layouts::Of(dev), data.current.glare_globals);
  float cb[glare::kScale / 4 + 1] = {};
  if (!globals || (globals->size && globals->size < sizeof(cb)) || !ReadUploaded(data, *globals, sizeof(cb), cb))
    return false;
  for (unsigned axis = 0; axis < 2; ++axis) {
    const float size = axis ? v.Height : v.Width;
    if (std::bit_cast<uint32_t>(cb[glare::kSourceMin / 4 + axis]) != 0 ||
        std::bit_cast<uint32_t>(cb[glare::kDestinationMin / 4 + axis]) != 0 ||
        !(std::abs(cb[glare::kDestinationInverse / 4 + axis] * size - 1) < 1e-5f))
      return false;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  const glare::SourceSize source{cb[glare::kSourceSize / 4], cb[glare::kSourceSize / 4 + 1]};
  if (!glare::Expand(list, target, source, cb[glare::kScale / 4], g_presents.load(std::memory_order_relaxed)))
    return false;
  ++counters.glare_replaced;
  return true;
}

void ResetReconstructionGuides() {
  subsurface.Reset();
}
bool AtSubsurfaceDrawImpl(command_list* cmd_list, CommandListData& data, void (*issue_draw)(void*), void* ctx) {
  if (!subsurface.NextDraw() || !g_sss_ready.load(std::memory_order_relaxed) ||
      !g_sss_guide.load(std::memory_order_relaxed))
    return false;
  const auto skip = [&](std::string why) {
    ++counters.sss_skipped;
    NoteIssue(PassIssue::Subsurface, std::move(why));
    return false;
  };
  if (!data.usable || data.in_render_pass || data.rtv_count == 0)
    return skip("no render target known, or drawn inside a render pass");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no descriptor tracking");
  // Our pass is a compute pass: the game's compute state, when it set one in this list (its blurs' dispatches come
  // right before this draw), goes back after it.
  std::string why;
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, &why)) return skip(why);
  const PipelineInfo& p = data.current;
  ff7rt::sss_guide::Inputs in;
  if (!BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.subsurface_before, false, &in.before) ||
      !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.subsurface_gbuffer_b, false, &in.gbuffer_b) ||
      !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.subsurface_gbuffer_c, false, &in.gbuffer_c))
    return skip("the recombine's textures are in no bound table (" + layouts->Describe(data.graphics.layout) + ")");
  in.after = PlainTarget(dev, data.rtvs[0]);
  if (in.after == nullptr) return skip("the recombine's render target is not a plain 2D texture");
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  issue_draw(ctx);
  Mark(list, Marker::kSubsurfaceGuide);
  if (ff7rt::sss_guide::Record(list, in, &why)) {
    if (compute_set) RestoreCompute(list, data.compute);
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
    ++counters.sss_passes;
  } else {
    skip(why);  // (nothing of ours was recorded)
  }
  Mark(list, Marker::kBackToGame);
  return true;
}

void AtBlur(command_list* cmd_list, CommandListData& data) {
  const uint64_t present = g_presents.load(std::memory_order_relaxed);
  const PipelineInfo& p = data.current;
  const bool draw = p.blur == Blur::motion;
  // The motion blur comes after Ray Reconstruction where it can: its colour is then not one that a blur has touched.
  const bool after = draw && g_motion_blur_ready.load(std::memory_order_relaxed) &&
                     g_blur_after.load(std::memory_order_relaxed) && p.blur_globals.reg != 0xFF &&
                     ff7rt::motion_blur::Asked(present);
  if (after) {
    ff7rt::motion_blur::DrawnInto(data.rtv_count == 0 ? nullptr : PlainTarget(cmd_list->get_device(), data.rtvs[0]));
    if (!ff7rt::motion_blur::Wanted(present)) return;
  } else if (!g_blur_ready.load(std::memory_order_relaxed) || !g_blur_guide.load(std::memory_order_relaxed) ||
             !ff7rt::blur_guide::Wanted(present)) {
    return;
  }
  const auto skip = [&](std::string why) {
    ++g_blur_skipped;
    NoteIssue(PassIssue::Blur, std::move(why));
  };
  if (!data.usable || data.in_render_pass) return skip("its list's state is not known");
  device* dev = cmd_list->get_device();
  const auto* layouts = ff7r::Layouts::Of(dev);
  if (layouts == nullptr) return skip("no descriptor tracking");
  std::string why;
  const bool compute_set = data.compute.layout != 0;
  if (compute_set && !CanRestore(*layouts, data.compute, &why)) return skip(why);
  D3D12_GPU_DESCRIPTOR_HANDLE sharp = {};
  if (!BoundEntry(dev, *layouts, draw ? data.graphics : data.compute,
                  draw ? shader_stage::pixel : shader_stage::compute, p.blur_reads, false, &sharp))
    return skip("its colour is in no bound table (" +
                layouts->Describe(draw ? data.graphics.layout : data.compute.layout) + ")");
  ff7rt::motion_blur::Inputs in;
  if (after) {
    in.color = sharp;
    const buffer_range* globals = PixelConstants(data, layouts, p.blur_globals);
    if (globals == nullptr ||
        !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.blur_flat, false, &in.velocity_flat) ||
        !BoundEntry(dev, *layouts, data.graphics, shader_stage::pixel, p.blur_tile, false, &in.velocity_tile))
      return skip("the motion blur's velocities or constants are not bound as expected (" +
                  layouts->Describe(data.graphics.layout) + ")");
    in.globals = reinterpret_cast<ID3D12Resource*>(globals->buffer.handle)->GetGPUVirtualAddress() + globals->offset;
  }
  auto* list = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
  Mark(list, after ? Marker::kMotionBlur : Marker::kBlurGuide);
  if (after ? ff7rt::motion_blur::Keep(list, in, present, &why) : ff7rt::blur_guide::Keep(list, sharp, present, &why)) {
    if (compute_set) RestoreCompute(list, data.compute);
    list->SetPipelineState(reinterpret_cast<ID3D12PipelineState*>(data.current_pipeline));
    ++counters.blurs_kept[draw ? 1 : 0];
  } else {
    skip(why);  // (nothing of ours was recorded)
  }
  Mark(list, Marker::kBackToGame);
}

}  // namespace ff7rt::addon
