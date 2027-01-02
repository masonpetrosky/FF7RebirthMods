// Each recording unit owns its counters. Diagnostics reads cumulative totals
// independently, with no device or command-list lock on the hot path.
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "capture/game_passes.hpp"

namespace ff7rt::addon {

class LastReason {
 public:
  void Set(const std::string& reason) {
    std::lock_guard lock(mutex_);
    reason_ = reason;
  }
  std::string Read() const {
    std::lock_guard lock(mutex_);
    return reason_;
  }

 private:
  mutable std::mutex mutex_;
  std::string reason_;
};

struct PipelineCounters {
  std::atomic<uint32_t> known_composites{0};
  std::atomic<uint32_t> composite_refused{0};
  std::atomic<uint32_t> known_sample_gi{0};
  std::atomic<uint32_t> known_ssr{0};
  std::atomic<uint32_t> specular_refused{0};
  std::atomic<uint64_t> pipelines_made{0};
  std::atomic<uint32_t> known_passes[ff7rt::kPassKinds];
  std::atomic<uint32_t> known_draws[3];
  std::atomic<uint32_t> known_shadow_depth{0};
  std::atomic<uint32_t> known_sun_projections{0};
  std::atomic<uint32_t> known_sun_lights{0};
  std::atomic<uint32_t> sun_layouts_unknown{0};
  std::atomic<uint32_t> known_ao_resolves{0};
  std::atomic<uint32_t> known_ao_readers{0};
  std::atomic<uint32_t> ao_layouts_unknown{0};
  std::atomic<uint32_t> known_ao_mains{0};  // the game's AO main draw's pipelines (skip_ao)
  std::atomic<uint32_t> unmatched{0};       // shaders with an environment pass's names whose declarations differ
  std::atomic<uint32_t> draw_layouts_unknown{0};
  std::atomic<uint32_t> known_local_projections{0};
  std::atomic<uint32_t> known_local_lights{0};
  std::atomic<uint32_t> local_light_layouts_unknown{0};
  std::atomic<uint32_t> known_water{0};
  std::atomic<uint32_t> water_clones{0};
  std::atomic<uint32_t> water_refused{0};
  std::atomic<uint32_t> known_subsurface{0};
  std::atomic<uint32_t> known_blurs[2];  // the depth of field's and the motion blur's pipelines
  LastReason unmatched_reason;
};
const PipelineCounters& ReadPipelineCounters();

struct IndirectCounters {
  std::atomic<uint64_t> joint_passes{0};
  std::atomic<uint64_t> reflection_rays{0};
  std::atomic<uint64_t> reflection_resolves{0};
  std::atomic<uint64_t> reflections_skipped{0};
  std::atomic<uint64_t> direct_passes{0};
  std::atomic<uint64_t> direct_skipped{0};
  std::atomic<uint64_t> view_cut_frames{0};
  std::atomic<uint64_t> jump_cut_frames{0};
  std::atomic<uint64_t> late_cut_frames{0};
  std::atomic<uint64_t> updates_at_once{0};  // the cuts' frames that updated the probes at once
  std::atomic<uint64_t> gi_passes{0};
  std::atomic<uint64_t> gi_skipped{0};
};
const IndirectCounters& ReadIndirectCounters();

struct GuideCounters {
  std::atomic<uint64_t> sss_passes{0};
  std::atomic<uint64_t> sss_skipped{0};
  std::atomic<uint64_t> blurs_kept[2];
  std::atomic<uint64_t> glare_draws{0}, glare_replaced{0};
};
const GuideCounters& ReadGuideCounters();

struct LampCounters {
  std::atomic<uint64_t> lamp_draws{0};
  std::atomic<uint64_t> lamp_reads_failed{0};
};
const LampCounters& ReadLampCounters();

struct LocalLightCounters {
  std::atomic<uint64_t> local_shadowed_draws{0};
  std::atomic<uint64_t> local_passes{0};
  std::atomic<uint64_t> local_unshadowed_passes{0};
  std::atomic<uint64_t> local_skipped{0};
  LastReason local_skip_reason;
};
const LocalLightCounters& ReadLocalLightCounters();

struct LightingCounters {
  std::atomic<uint64_t> ssr_draws{0};
  std::atomic<uint64_t> skipped_ssr{0};
  std::atomic<uint64_t> skipped_ao_draws{0};
  std::atomic<uint64_t> skipped_ao_resolves{0};
  std::atomic<uint64_t> skipped_sun_projections{0};
  std::atomic<uint64_t> skipped_local_lights{0};
  std::atomic<uint64_t> skipped_local_projections{0};
  std::atomic<uint64_t> skipped_sun_lights{0};
  // Path tracing's views judged before the first light it takes from the game, and those judged only after (the reason
  // recorded with PassIssue::Judgement).
  std::atomic<uint64_t> direct_judged_first{0};
  std::atomic<uint64_t> direct_judged_late{0};
  std::atomic<uint64_t> whole_suns{0};  // the game's sun draws without the artists' dimmer (DrawWholeSun)
  std::atomic<uint64_t> sun_projection_draws{0};
  std::atomic<uint64_t> sun_draws{0};
  std::atomic<uint64_t> sun_passes{0};
  std::atomic<uint64_t> sun_skipped{0};
  std::atomic<uint64_t> local_projection_draws{0};
  // Stage 3: the game's AO resolves, the first readers after them (our passes run there), our passes, and those
  // skipped.
  std::atomic<uint64_t> ao_resolves{0};
  std::atomic<uint64_t> ao_first_readers{0};
  std::atomic<uint64_t> ao_passes{0};
  std::atomic<uint64_t> ao_skipped{0};
  std::atomic<uint64_t> level_shadow_copies{0};
  std::atomic<uint64_t> level_shadow_whole{0};
  std::atomic<uint64_t> level_shadow_skipped{0};
  LastReason sun_skip_reason;
  LastReason ao_skip_reason;
};
const LightingCounters& ReadLightingCounters();

struct DrawCounters {
  std::atomic<uint64_t> skipped_shadow_draws{0};
  std::atomic<uint64_t> draws[3];
  std::atomic<uint64_t> draws_recorded{0};
  std::atomic<uint64_t> draws_skipped{0};
  std::atomic<uint64_t> draws_not_casting{0};          // recorded draws whose section no shadow pass draws
  std::atomic<uint64_t> draws_shadow{0};               // recorded draws of the shadow passes (casters, in view or not)
  std::atomic<uint64_t> draws_noncasting_left_out{0};  // base pass draws of non-casters with no check wanted
  std::atomic<uint64_t> caster_draws{0};
  // Shadow depth draws whose pipeline is no character's or prop's (draw_pipelines.hpp), so not taken: in the log, to
  // show a kind of caster we do not take (session 16: every character's, until their shaders were known by
  // BoneMatrices).
  std::atomic<uint64_t> shadow_draws_other{0};
  std::atomic<uint64_t> draws_masked{0};  // recorded draws given their mask
  LastReason draw_skip_reason;
};
const DrawCounters& ReadDrawCounters();

struct EnvironmentCounters {
  std::atomic<uint64_t> skipped_shadow_dispatches{0};
  std::atomic<uint64_t> marks{0};
  std::atomic<uint64_t> marks_coloured{0};
  std::atomic<uint64_t> runs[ff7rt::kPassKinds];
  std::atomic<uint64_t> restores{0};
  // Replays of kept mesh pass surveys before a compute dispatch of the game's (ReplayKept, addon_passes_env.cpp) that
  // recorded work and put the game's compute state back.
  // Surveyed batches whose count of groups was read (all of them are taken), and those it was not (the drawn ones
  // alone). The last batch whose count was not read (HeldGroups): the pass and the step that failed, its number.
  std::atomic<uint64_t> replays{0};
  std::atomic<uint64_t> batches_held{0};
  std::atomic<uint64_t> batches_drawn{0};
  std::atomic<uint64_t> batch_unread{0};
  std::atomic<uint64_t> skipped_restore{0};
  std::atomic<uint64_t> skipped_bindings{0};
  std::atomic<uint64_t> view_frames_unread{0};  // Views not CPU-readable (ViewIdentityOf, addon_passes.cpp)
  std::atomic<uint64_t> water_draws{0};
  std::atomic<uint64_t> water_passes{0};
  std::atomic<uint64_t> water_skipped{0};
  LastReason skip_reason;
};
const EnvironmentCounters& ReadEnvironmentCounters();

struct CommandListCounters {
  std::atomic<uint64_t> clone_binds{0};
  std::atomic<uint64_t> water_early_binds{0};
};
const CommandListCounters& ReadCommandListCounters();

}  // namespace ff7rt::addon
