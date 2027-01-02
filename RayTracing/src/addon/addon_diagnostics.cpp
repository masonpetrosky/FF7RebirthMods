// SPDX-License-Identifier: MIT
#include "addon/addon_counters.hpp"
#include "addon/addon_runtime.hpp"
#include "build_info.h"
#include "capture/native_leaf.hpp"
#include "common/links.hpp"
#include "geometry/scene_fit.hpp"
#include "gpu/file_writer.hpp"
#include "gpu/frame_clock.hpp"

namespace ff7rt::addon {

namespace {
struct Issue {
  std::mutex mutex;
  std::string text;
};
Issue issues[static_cast<size_t>(PassIssue::Count)];

std::string LastIssue(PassIssue issue) {
  auto& entry = issues[static_cast<size_t>(issue)];
  std::lock_guard lock(entry.mutex);
  if (issue == PassIssue::Mist && entry.text.empty()) return "its pass has not been seen";
  return entry.text;
}
}  // namespace

void NoteIssue(PassIssue issue, std::string reason) {
  auto& entry = issues[static_cast<size_t>(issue)];
  std::lock_guard lock(entry.mutex);
  entry.text = std::move(reason);
}

void ResetPassIssues() {
  for (auto& entry : issues) {
    std::lock_guard lock(entry.mutex);
    entry.text.clear();
  }
}

double Frequency() {
  LARGE_INTEGER value;
  QueryPerformanceFrequency(&value);
  return static_cast<double>(value.QuadPart);
}

namespace {
std::string VideoMemory(IDXGIAdapter3* adapter) {
  if (adapter == nullptr) return "video memory unknown";
  DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
  if (FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return "video memory unknown";
  char text[128];
  snprintf(text, sizeof(text), "video memory: budget %llu MB, in use %llu MB",
           static_cast<unsigned long long>(info.Budget >> 20),
           static_cast<unsigned long long>(info.CurrentUsage >> 20));
  return text;
}

}  // namespace

void RecordFrameSpikes(FrameSpikes& frame_spikes) {
  // Frame-time spikes (frame_spikes.hpp): this present's time since the one before, with what we did in that frame:
  // our callbacks' time by kind and the capture's builds and staging (the log's "Frame spikes" line a window).
  static_assert(kSpikeValues <= ff7rt::FrameSpikes::kValues, "a frame's values fit FrameSpikes' array");
  {
    static uint64_t last_present = 0, last_ticks[kCbKinds] = {};
    static ff7rt::capture::Manager::Stats last_stats;
    static const double ticks_a_second = Frequency();
    const uint64_t present_now = Now();
    ff7rt::FrameSpikes::Values v = {};
    for (int k = 0; k < kCbKinds; ++k) {
      const uint64_t ticks = g_callback_ticks[k].load(std::memory_order_relaxed);
      v[1 + k] = 1e3 * static_cast<double>(ticks - last_ticks[k]) / ticks_a_second;
      v[0] += v[1 + k];
      last_ticks[k] = ticks;
    }
    if (g_manager_ready) {
      const ff7rt::capture::Manager::Stats st = g_manager.stats();
      const auto d = [](uint64_t now, uint64_t before) { return static_cast<double>(now - before); };
      v[kSpikeBlas] = d(st.blas_built, last_stats.blas_built);
      v[kSpikeBlasTriangles] = d(st.blas_triangles, last_stats.blas_triangles);
      v[kSpikeSectionsBuilt] = d(st.sections_built, last_stats.sections_built);
      v[kSpikeSectionsRefit] = d(st.sections_refit, last_stats.sections_refit);
      v[kSpikeCharactersBuilt] = d(st.characters_built, last_stats.characters_built);
      v[kSpikeDrawsStaged] = d(st.draws_staged, last_stats.draws_staged);
      v[kSpikeStageBytes] = d(st.stage_bytes, last_stats.stage_bytes);
      v[kSpikeSwaps] = d(st.first_builds + st.rebuilds_done, last_stats.first_builds + last_stats.rebuilds_done);
      v[kSpikeDraws] = d(st.draws, last_stats.draws);
      using ff7rt::capture::Manager;
      const auto ms = [&](Manager::CpuKind k) { return d(st.cpu_ns[k], last_stats.cpu_ns[k]) / 1e6; };
      v[kSpikeSceneWait] = ms(Manager::kCpuLightWait);
      v[kSpikeSceneOwn] = ms(Manager::kCpuLightOwn);
      v[kSpikeSceneBatch] = ms(Manager::kCpuLightBatch);
      v[kSpikeSceneBuild] = ms(Manager::kCpuLightScene);
      last_stats = st;
    }
    {
      static uint64_t last_light[kLightParts] = {};
      for (int k = 0; k < kLightParts; ++k) {
        const uint64_t ticks = g_light_ticks[k].load(std::memory_order_relaxed);
        v[kSpikeLight + k] = 1e3 * static_cast<double>(ticks - last_light[k]) / ticks_a_second;
        last_light[k] = ticks;
      }
      static uint64_t last_step[kGiSteps] = {};
      for (int k = 0; k < kGiSteps; ++k) {
        const uint64_t ticks = g_gi_step_ticks[k].load(std::memory_order_relaxed);
        v[kSpikeGiStep + k] = 1e3 * static_cast<double>(ticks - last_step[k]) / ticks_a_second;
        last_step[k] = ticks;
      }
    }
    {
      static uint64_t last_made = 0;
      static ff7r::Dxc::Stats last_parse;
      static ff7r::NameStats last_names;
      const uint64_t made = ReadPipelineCounters().pipelines_made.load(std::memory_order_relaxed);
      const ff7r::Dxc::Stats parse = ff7r::Dxc::stats();
      const ff7r::NameStats names = ff7r::ContainsNameStats();
      v[kSpikePipelines] = static_cast<double>(made - last_made);
      v[kSpikeParses] = static_cast<double>(parse.parses - last_parse.parses);
      v[kSpikeParseMs] = static_cast<double>(parse.parse_ns - last_parse.parse_ns) / 1e6;
      v[kSpikeSearches] = static_cast<double>(names.searches - last_names.searches);
      v[kSpikeSearchMs] = static_cast<double>(names.search_ns - last_names.search_ns) / 1e6;
      last_made = made;
      last_parse = parse;
      last_names = names;
    }
    if (last_present != 0)
      frame_spikes.Add(1e3 * static_cast<double>(present_now - last_present) / ticks_a_second,
                       static_cast<double>(present_now) / ticks_a_second, v);
    last_present = present_now;
  }
}

namespace {
void TrackScene(const RuntimeSettings& settings, double frequency, uint32_t& fit_flips) {
  // Build 50: each time our scene stops or starts fitting the view (scene_fit.hpp; session 82's doors: the window's
  // counts alone did not say what failed), a line with that judgement's points, at most 20 a log window.
  static uint32_t fit_logged = 0;  // the verdict last logged
  {
    ff7rt::scene_fit::Counts fit;
    if (g_fit_ready && ff7rt::scene_fit::Read(&fit) && fit.verdict != fit_logged) {
      fit_logged = fit.verdict;
      if (++fit_flips <= 20) {
        char flip[320];
        snprintf(flip, sizeof(flip),
                 "Our scene %s fitting the view: of %u points nearer than 100 m, ours within 1%% %u, nearer %u, "
                 "farther %u, no hit %u; %u seen past what the game does not show.",
                 fit.verdict != 0 ? "stopped" : "started", fit.points, fit.within, fit.nearer, fit.farther, fit.no_hit,
                 fit.through);
        g_part.Log(reshade::log::level::info, flip);
      }
      // UnfitSnapshots (tests): what the game shows where ours stopped fitting: one frame of the swapchain into
      // DumpFolder's unfit folder and a depth check now (its picture comes with the window's, numbered in its own
      // line), at most one every kUnfitSnapshotSeconds and UnfitSnapshots a run. The judgement is a few frames old: a
      // stretch that lasts is caught, a single frame's is not. While a capture runs (a route's film) only the check
      // is started: the film has the frame.
      static int unfit_taken = 0;
      static uint64_t unfit_last = 0;
      constexpr double kUnfitSnapshotSeconds = 2.0;
      if (fit.verdict != 0 && unfit_taken < g_unfit_snapshots && !settings.dump_folder.empty() &&
          (unfit_last == 0 || (Now() - unfit_last) / frequency >= kUnfitSnapshotSeconds)) {
        unfit_last = Now();
        char step[32];
        snprintf(step, sizeof(step), "unfit%03d", ++unfit_taken);
        ff7rt::frame_capture::Callbacks cb;
        cb.snapshot = CaptureSnapshot;
        cb.get_toggle = CaptureGetToggle;
        cb.set_toggle = CaptureSetToggle;
        cb.log = [](bool is_error, const std::string& msg) {
          if (is_error) g_part.Log(reshade::log::level::warning, msg);
        };
        std::string err = "a capture is running, which has the frame";
        const bool started = !g_frame_capture.Active() &&
                             g_frame_capture.Start(settings.dump_folder / "unfit", std::string(step) + ":1:2",
                                                   FF7RT_COMMIT, std::move(cb), &err);
        if (g_manager_ready) g_manager.RequestCheck();
        g_part.Log(reshade::log::level::info, "Unfit snapshot " + std::to_string(unfit_taken) +
                                                  (started ? ": the swapchain's frame into the dump folder's unfit/" +
                                                                 std::string(step) + ".raw, and a depth check now."
                                                           : ": a depth check now; no frame (" + err + ")."));
      }
    }
  }
  // Build 61: the newest judgement done on the GPU, with the instances it named, to the capture manager: a group the
  // game shows only where ours do not fit leaves our scene once the game stops drawing it (Manager::NoteFit).
  if (g_fit_ready && g_manager_ready) {
    ff7rt::scene_fit::Named named;
    while (ff7rt::scene_fit::TakeNamed(&named))
      g_manager.NoteFit(
          {named.record, named.verdict, named.serial, named.frame, named.names, ff7rt::scene_fit::kGridY, named.met});
  }
  // Build 63: the game's camera cuts, as NPC Motion counts them (its FF7NM_CameraCuts: a run of DLSS evaluations with
  // the game's history reset, the pause menu's opening and its close one each), read at the present of a cut's first
  // frame: a cut out of a view ours did not fit takes the groups only that view showed out of our scene at once
  // (Manager::NoteCut), so the first frame after the menu is lit by ours. Without NPC Motion, build 61's rule alone.
  if (g_manager_ready) {
    static ff7r::links::CameraCutsFn cuts_of = nullptr;
    static ff7r::links::InCameraCutFn in_cut = nullptr;  // build 63b: the run goes on (NPC Motion 2026-12-06 and later)
    static bool looked = false;
    static unsigned long long cuts_seen = 0;
    if (!looked) {
      looked = true;
      auto& cuts = ff7r::links::CameraCuts();
      auto& going_on = ff7r::links::InCameraCut();
      if (cuts.Find() == ff7r::links::Found::kYes) cuts_of = cuts.fn;
      if (going_on.Find() == ff7r::links::Found::kYes) in_cut = going_on.fn;
      g_part.Log(reshade::log::level::info,
                 cuts_of != nullptr ? "The game's camera cuts from NPC Motion (FF7NM_CameraCuts)."
                                    : "No camera cuts from NPC Motion (not loaded, or a build before 2026-12-06).");
      if (cuts_of != nullptr) cuts_seen = cuts_of();
    }
    if (cuts_of != nullptr) {
      const unsigned long long cuts = cuts_of();
      if (cuts != cuts_seen) {
        cuts_seen = cuts;
        g_manager.NoteCut();
        // Our own count of the frames since a cut (FramesSinceCut) against this one: 0 when this frame was a cut's
        // first there too. The first 24 said.
        static int said = 0;
        if (said < 24) {
          ++said;
          const uint32_t since = CutAge();
          g_part.Log(reshade::log::level::info,
                     "A camera cut by NPC Motion's count (" + std::to_string(cuts) +
                         ", the game's reset of its DLSS); by our own (the View's flag, the camera's jump) a cut's " +
                         (since == 0 ? std::string("first frame was this one too.")
                                     : "first frame was " + std::to_string(since) + " before this one."));
        }
      } else if (in_cut != nullptr && in_cut()) {
        g_manager.NoteCutGoesOn();
      }
    }
  }
  // Build 59: with GlossyMotionLog, a line a frame of the glossy parts' own motion and form (8 frames late).
  if (g_glossy_motion_log) {
    static uint32_t motion_logged = 0xFFFFFFFFu;
    static ff7rt::reflections::LightSums light;  // the hold's light, a line every kLightLogFrames frames
    ff7rt::reflections::MotionCounts motion;
    if (ff7rt::reflections::ReadMotion(&motion) && motion.frame != motion_logged) {
      motion_logged = motion.frame;
      g_part.Log(reshade::log::level::info, ff7rt::reflections::DescribeMotion(motion));
      light.Add(motion);
      if (light.frames >= ff7rt::reflections::kLightLogFrames) {
        g_part.Log(reshade::log::level::info, light.Describe());
        light = {};
      }
    }
  }
}

void ReportTiming(FrameWindow::Counts count, double seconds, double frequency, IDXGIAdapter3* adapter) {
  const auto& pipelineStats = ReadPipelineCounters();
  static uint64_t last_callback_ticks = 0;
  static uint64_t last_runs[ff7rt::kPassKinds] = {}, last_draws[3] = {};
  static uint64_t last_kind_ticks[kCbKinds] = {};
  const double n = static_cast<double>(count.rendered);
  char line[2048];
  std::string text;
  snprintf(line, sizeof(line), "%.0f frames in %.1f s. Per frame:", n, seconds);
  text = line;
  for (int k = 1; k < ff7rt::kPassKinds; ++k) {
    const uint64_t runs = ReadEnvironmentCounters().runs[k].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", ff7rt::PassName(static_cast<ff7rt::PassKind>(k)),
             (runs - last_runs[k]) / n, pipelineStats.known_passes[k].load());
    text += line;
    last_runs[k] = runs;
  }
  const char* draw_names[] = {"", "skinned", "GPU scene"};
  for (int d = 1; d < 3; ++d) {
    const uint64_t draws = ReadDrawCounters().draws[d].load();
    snprintf(line, sizeof(line), " %s %.1f (%u)", draw_names[d], (draws - last_draws[d]) / n,
             pipelineStats.known_draws[d].load());
    text += line;
    last_draws[d] = draws;
  }
  uint64_t ticks = 0, kind_ticks[kCbKinds];
  for (int k = 0; k < kCbKinds; ++k) ticks += kind_ticks[k] = g_callback_ticks[k].load();
  const auto us = [&](int k) { return 1e6 * (kind_ticks[k] - last_kind_ticks[k]) / frequency / n; };
  snprintf(line, sizeof(line),
           ". This add-on's callbacks: %.1f us a frame (pipelines %.1f, culling chains %.1f, base pass and masked "
           "prepass %.1f, character and prop draws %.1f, light draws %.1f, list closes %.1f, submissions %.1f, "
           "presents %.1f). ",
           1e6 * (ticks - last_callback_ticks) / frequency / n, us(kCbPipeline), us(kCbChain), us(kCbEnvironment),
           us(kCbDraw), us(kCbLight), us(kCbClose), us(kCbSubmit), us(kCbPresent));
  for (int k = 0; k < kCbKinds; ++k) last_kind_ticks[k] = kind_ticks[k];
  text += line;
  text += VideoMemory(adapter) + ".";
  if (count.shown > count.rendered) text += " Shown: " + std::to_string(count.shown) + " frames (frame generation).";
  g_part.Log(reshade::log::level::info, text);
  last_callback_ticks = ticks;
}

void ReportSpikes(FrameSpikes& frame_spikes, double clock) {
  char line[2048];
  std::string text;
  {  // Frame-time spikes (frame_spikes.hpp): the window's, our work a present, and in the worst of them.
    const ff7rt::FrameSpikes::Window w = frame_spikes.TakeWindow();
    const auto work = [](const ff7rt::FrameSpikes::Values& v) {
      char part[1400];
      snprintf(part, sizeof(part),
               "callbacks %.2f ms (pipelines %.2f, chains %.2f, environment %.2f, draws %.2f, light draws %.2f, "
               "closes %.2f, submissions %.2f, presents %.2f), the game's pipelines made %.2f (of their shaders "
               "dxcompiler parsed %.2f in %.2f ms and %.2f names were searched in %.2f ms, for all our parts), "
               "environment BLAS builds %.1f (%.0f K triangles), "
               "generations put in use %.2f, sections drawn %.0f, built %.1f, refit %.0f, characters built %.1f, "
               "draws staged %.0f (%.2f MB); the light draws: SampleGI %.2f, composites %.2f, sun %.2f, local lights "
               "%.2f, AO reader %.2f; in them the capture's scene: waiting for its lock %.2f, own draws %.2f, the "
               "batch %.2f, the scene %.2f; SampleGI's steps: bindings and the game's dispatch %.2f, the scene %.2f, "
               "the fit %.2f, lamps %.2f, the sky and the probes %.2f, the pixels %.2f, the rest %.2f",
               v[0], v[1 + kCbPipeline], v[1 + kCbChain], v[1 + kCbEnvironment], v[1 + kCbDraw], v[1 + kCbLight],
               v[1 + kCbClose], v[1 + kCbSubmit], v[1 + kCbPresent], v[kSpikePipelines], v[kSpikeParses],
               v[kSpikeParseMs], v[kSpikeSearches], v[kSpikeSearchMs], v[kSpikeBlas], v[kSpikeBlasTriangles] / 1e3,
               v[kSpikeSwaps], v[kSpikeDraws], v[kSpikeSectionsBuilt], v[kSpikeSectionsRefit], v[kSpikeCharactersBuilt],
               v[kSpikeDrawsStaged], v[kSpikeStageBytes] / 1048576.0,
               v[static_cast<size_t>(kSpikeLight) + kLightSampleGi],
               v[static_cast<size_t>(kSpikeLight) + kLightComposite], v[static_cast<size_t>(kSpikeLight) + kLightSun],
               v[static_cast<size_t>(kSpikeLight) + kLightLocal], v[static_cast<size_t>(kSpikeLight) + kLightAo],
               v[kSpikeSceneWait], v[kSpikeSceneOwn], v[kSpikeSceneBatch], v[kSpikeSceneBuild],
               v[static_cast<size_t>(kSpikeGiStep) + kGiSetup], v[static_cast<size_t>(kSpikeGiStep) + kGiScene],
               v[static_cast<size_t>(kSpikeGiStep) + kGiFit], v[static_cast<size_t>(kSpikeGiStep) + kGiLamps],
               v[static_cast<size_t>(kSpikeGiStep) + kGiProbes], v[static_cast<size_t>(kSpikeGiStep) + kGiPixels],
               v[static_cast<size_t>(kSpikeGiStep) + kGiRest]);
      return std::string(part);
    };
    snprintf(line, sizeof(line),
             "Frame spikes: %zu of %zu presents came later than %.1fx the median of the %zu before them and %.0f ms "
             "more (their time over those medians %.0f ms in all; the slowest present %.1f ms, the mean %.2f). A "
             "present's work, the mean: ",
             w.spikes, w.presents, ff7rt::FrameSpikes::kFactor, ff7rt::FrameSpikes::kRecent,
             ff7rt::FrameSpikes::kFloorMs, w.excess, w.slowest, w.ms);
    text = line + work(w.mean) + ".";
    snprintf(line, sizeof(line),
             " The most in one present: our callbacks %.2f ms, of them the pipelines' %.2f ms; the game's pipelines "
             "made %.0f, their shaders parsed by dxcompiler %.2f ms, names searched %.2f ms.",
             w.most[0], w.most[1 + kCbPipeline], w.most[kSpikePipelines], w.most[kSpikeParseMs],
             w.most[kSpikeSearchMs]);
    text += line;
    for (const ff7rt::FrameSpikes::Spike& s : w.worst) {
      snprintf(line, sizeof(line), " A spike of %.1f ms (median %.1f) %.1f s ago: ", s.ms, s.median, clock - s.at);
      text += line + work(s.values) + ".";
    }
    if (w.presents != 0 && !w.slowest_late) {
      const ff7rt::FrameSpikes::Spike& s = w.slowest_present;
      snprintf(line, sizeof(line), " The slowest present, no spike: %.1f ms (median %.1f) %.1f s ago: ", s.ms, s.median,
               clock - s.at);
      text += line + work(s.values) + ".";
    }
    g_part.Log(reshade::log::level::info, text);
  }
}

void ReportSurveys() {
  const auto& environmentStats = ReadEnvironmentCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  std::string text;
  static uint64_t last_restores = 0, last_skip_restore = 0, last_skip_bindings = 0;
  const std::string skip_why = environmentStats.skip_reason.Read();
  snprintf(line, sizeof(line),
           "Chain surveys with the game's state put back: %llu; skipped, state not restorable: %llu, bindings not "
           "found: %llu%s%s. Pipelines with an environment pass's names but other declarations: %u",
           static_cast<unsigned long long>(environmentStats.restores.load() - last_restores),
           static_cast<unsigned long long>(environmentStats.skipped_restore.load() - last_skip_restore),
           static_cast<unsigned long long>(environmentStats.skipped_bindings.load() - last_skip_bindings),
           skip_why.empty() ? "" : " (last: ", skip_why.empty() ? "" : (skip_why + ")").c_str(),
           pipelineStats.unmatched.load());
  text = line;
  {
    const auto reason = pipelineStats.unmatched_reason.Read();
    if (!reason.empty()) text += " (last: " + reason + ")";
  }
  g_part.Log(reshade::log::level::info, text + ".");
  {
    // The kept mesh pass surveys that ran before a compute dispatch of the game's instead of at their list's close
    // (ReplayKept), only in windows that had any.
    static uint64_t last_replays = 0, last_early = 0, last_dropped = 0;
    const ff7rt::capture::Manager::Stats st = g_manager.stats();
    const uint64_t replays = environmentStats.replays.load();
    if (replays != last_replays || st.replays_early != last_early || st.replays_dropped != last_dropped) {
      snprintf(line, sizeof(line),
               "Mesh pass surveys and captures run before a compute dispatch of the game's: %llu, in %llu replays "
               "with its state put back; kept dispatches dropped there (another descriptor heap, or state not "
               "restorable): %llu.",
               static_cast<unsigned long long>(st.replays_early - last_early),
               static_cast<unsigned long long>(replays - last_replays),
               static_cast<unsigned long long>(st.replays_dropped - last_dropped));
      g_part.Log(reshade::log::level::info, line);
    }
    last_replays = replays;
    last_early = st.replays_early;
    last_dropped = st.replays_dropped;
  }
  {
    static uint64_t last_held = 0, last_drawn = 0;
    const uint64_t held = environmentStats.batches_held.load(), drawn = environmentStats.batches_drawn.load();
    snprintf(line, sizeof(line),
             "The level at once: batches surveyed with all the groups they hold, drawn or not: %llu; whose count was "
             "not read, with the drawn ones alone: %llu (the last: pass %u, step %u, number %u).",
             static_cast<unsigned long long>(held - last_held), static_cast<unsigned long long>(drawn - last_drawn),
             static_cast<uint32_t>(environmentStats.batch_unread.load() >> 8 & 0xFF),
             static_cast<uint32_t>(environmentStats.batch_unread.load() & 0xFF),
             static_cast<uint32_t>(environmentStats.batch_unread.load() >> 32));
    if (held != last_held || drawn != last_drawn) g_part.Log(reshade::log::level::info, line);
    last_held = held;
    last_drawn = drawn;
  }
  last_restores = environmentStats.restores.load();
  last_skip_restore = environmentStats.skipped_restore.load();
  last_skip_bindings = environmentStats.skipped_bindings.load();
}

void ReportGeometry() {
  const auto& drawStats = ReadDrawCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  static uint64_t last_recorded = 0, last_skipped = 0, last_not_casting = 0, last_caster_draws = 0, last_masked = 0,
                  last_shadow = 0, last_left_out = 0, last_shadow_other = 0;
  const std::string draw_why = drawStats.draw_skip_reason.Read();
  const uint64_t recorded = drawStats.draws_recorded.load(), skipped = drawStats.draws_skipped.load(),
                 not_casting = drawStats.draws_not_casting.load(), caster_draws = drawStats.caster_draws.load(),
                 masked = drawStats.draws_masked.load(), shadow = drawStats.draws_shadow.load(),
                 left_out = drawStats.draws_noncasting_left_out.load(),
                 shadow_other = drawStats.shadow_draws_other.load();
  const size_t casters = CasterCount();
  snprintf(
      line, sizeof(line),
      "Character and prop draws recorded: %llu (of the shadow passes %llu; casting no shadow in the game, "
      "for a check %llu, left out with none wanted %llu; with their mask %llu); skipped %llu%s%s. Skinned "
      "and GPU scene pipelines whose inputs are not the known ones: %u. Shadow depth draws %llu (no "
      "character's or prop's %llu), pipelines %u; sections that cast %zu.",
      static_cast<unsigned long long>(recorded - last_recorded), static_cast<unsigned long long>(shadow - last_shadow),
      static_cast<unsigned long long>(not_casting - last_not_casting),
      static_cast<unsigned long long>(left_out - last_left_out), static_cast<unsigned long long>(masked - last_masked),
      static_cast<unsigned long long>(skipped - last_skipped),
      draw_why.empty() ? "" : " (last: ", draw_why.empty() ? "" : (draw_why + ")").c_str(),
      pipelineStats.draw_layouts_unknown.load(), static_cast<unsigned long long>(caster_draws - last_caster_draws),
      static_cast<unsigned long long>(shadow_other - last_shadow_other), pipelineStats.known_shadow_depth.load(),
      casters);
  g_part.Log(reshade::log::level::info, line);
  last_shadow_other = shadow_other;
  last_recorded = recorded;
  last_skipped = skipped;
  last_not_casting = not_casting;
  last_caster_draws = caster_draws;
  last_masked = masked;
  last_shadow = shadow;
  last_left_out = left_out;
}

void ReportSun() {
  const auto& lightingStats = ReadLightingCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  static uint64_t last_projections = 0, last_sun_draws = 0, last_passes = 0, last_skipped = 0;
  const std::string sun_why = lightingStats.sun_skip_reason.Read();
  const uint64_t projections = lightingStats.sun_projection_draws.load(), sun_draws = lightingStats.sun_draws.load(),
                 passes = lightingStats.sun_passes.load(), skipped = lightingStats.sun_skipped.load();
  snprintf(line, sizeof(line),
           "Sun shadows %s: sun draws %llu, our passes %llu, skipped %llu%s%s; shadow projection draws %llu. "
           "Pipelines: sun light %u, sun projections %u, sun light layouts not understood %u. Views whose frame "
           "index could not be read %llu.",
           !g_screen.Ready() ? "not available"
           : SunOn()         ? "ours"
                             : "the game's",
           static_cast<unsigned long long>(sun_draws - last_sun_draws),
           static_cast<unsigned long long>(passes - last_passes),
           static_cast<unsigned long long>(skipped - last_skipped),
           sun_why.empty() ? "" : " (last: ", sun_why.empty() ? "" : (sun_why + ")").c_str(),
           static_cast<unsigned long long>(projections - last_projections), pipelineStats.known_sun_lights.load(),
           pipelineStats.known_sun_projections.load(), pipelineStats.sun_layouts_unknown.load(),
           static_cast<unsigned long long>(ReadEnvironmentCounters().view_frames_unread.load()));
  std::string sun_line = line;
  static uint64_t last_whole_suns = 0;
  if (const uint64_t suns = lightingStats.whole_suns.load(); suns != last_whole_suns)
    sun_line += " Drawn whole on the cast that the artists take it off: " +
                std::to_string(suns - std::exchange(last_whole_suns, suns)) + ".";
  static uint64_t last_copies = 0, last_whole = 0, last_uncopied = 0;
  const uint64_t copies = lightingStats.level_shadow_copies.load(), whole = lightingStats.level_shadow_whole.load(),
                 uncopied = lightingStats.level_shadow_skipped.load();
  if (copies != last_copies || uncopied != last_uncopied) {
    const float from = g_level_shadow_from.load() * 0.01f;
    snprintf(line, sizeof(line),
             " The level's shadow map copied in %llu frames, the whole of it in %llu; it counts from %.1f m on, "
             "wholly from %.1f m.",
             static_cast<unsigned long long>(copies - last_copies), static_cast<unsigned long long>(whole - last_whole),
             from, from + g_level_shadow_over.load() * 0.01f);
    sun_line += line;
    // Whose map it is: one of another light than the sun is asked by nothing (sun_map.hlsli).
    const auto sun = g_activity.Sun();
    const auto shadow = ReadShadowReport();
    if (sun.seen) {
      const auto& to_sun = sun.to_sun;
      const auto& along = shadow.along;
      const float with = -(along[0] * to_sun[0] + along[1] * to_sun[1] + along[2] * to_sun[2]);
      snprintf(line, sizeof(line), " Its light is %.2f degrees from the sun.",
               std::acos(std::clamp(with, -1.0f, 1.0f)) * 57.29578f);
      sun_line += line;
    }
    if (uncopied != last_uncopied) {
      sun_line += " Not copied in " + std::to_string(uncopied - last_uncopied) + ": " + shadow.why + ".";
    }
  }
  last_copies = copies;
  last_whole = whole;
  last_uncopied = uncopied;
  g_part.Log(reshade::log::level::info, sun_line);
  last_projections = projections;
  last_sun_draws = sun_draws;
  last_passes = passes;
  last_skipped = skipped;
}

void ReportLocalShadows() {
  const auto& lightingStats = ReadLightingCounters();
  char line[2048];
  static uint64_t last_local_proj = 0, last_local_shad = 0, last_local_passes = 0, last_local_unsh = 0,
                  last_local_skip = 0;
  const std::string local_why = ReadLocalLightCounters().local_skip_reason.Read();
  const uint64_t lproj = lightingStats.local_projection_draws.load(),
                 lshad = ReadLocalLightCounters().local_shadowed_draws.load(),
                 lpass = ReadLocalLightCounters().local_passes.load(),
                 lunsh = ReadLocalLightCounters().local_unshadowed_passes.load(),
                 lskip = ReadLocalLightCounters().local_skipped.load();
  snprintf(line, sizeof(line),
           "Local shadows %s (unshadowed %s): shadowed draws %llu, Tier 1 passes %llu, Tier 2 passes %llu, "
           "skipped %llu%s%s; local projection draws %llu. Pipelines: local projections %u.",
           !g_screen.Ready() ? "not available"
           : LocalOn()       ? "ours"
                             : "the game's",
           g_local_unshadowed || BouncedOn() ? "on" : "off", static_cast<unsigned long long>(lshad - last_local_shad),
           static_cast<unsigned long long>(lpass - last_local_passes),
           static_cast<unsigned long long>(lunsh - last_local_unsh),
           static_cast<unsigned long long>(lskip - last_local_skip),
           local_why.empty() ? "" : " (last: ", local_why.empty() ? "" : (local_why + ")").c_str(),
           static_cast<unsigned long long>(lproj - last_local_proj),
           ReadPipelineCounters().known_local_projections.load());
  g_part.Log(reshade::log::level::info, line);
  last_local_proj = lproj;
  last_local_shad = lshad;
  last_local_passes = lpass;
  last_local_unsh = lunsh;
  last_local_skip = lskip;
}

void ReportAmbientOcclusion() {
  const auto& lightingStats = ReadLightingCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  static uint64_t last_resolves = 0, last_readers = 0, last_passes = 0, last_skipped = 0;
  const std::string ao_why = lightingStats.ao_skip_reason.Read();
  char spacing_text[48];
  snprintf(spacing_text, sizeof(spacing_text), "%.2f x the probes' spacing", g_probes_ao_spacing);
  const std::string ao_radius_now =
      ProbesLight() ? std::string(spacing_text)
                    : std::to_string(static_cast<int>(g_ao_radius.load(std::memory_order_relaxed))) + " cm";
  const uint64_t resolves = lightingStats.ao_resolves.load(), readers = lightingStats.ao_first_readers.load(),
                 passes = lightingStats.ao_passes.load(), skipped = lightingStats.ao_skipped.load();
  snprintf(line, sizeof(line),
           "AO %s (%u rays a pixel, radius now %s, strength %.2f, power %.2f): the game's resolves %llu, "
           "first readers after them %llu, our passes %llu, skipped %llu%s%s. Pipelines: AO resolves %u, AO "
           "readers %u, their layouts not understood %u.",
           !g_screen.Ready() ? "not available"
           : AoOn()          ? "ours"
           : AmbientTraced() ? "the game's beside our bounced light and reflections"
                             : "the game's",
           AoRayCount(),
           ao_radius_now.c_str(),  // as the AO's pass takes it (addon_passes.cpp)
           g_ao_strength.load(std::memory_order_relaxed), g_ao_power,
           static_cast<unsigned long long>(resolves - last_resolves),
           static_cast<unsigned long long>(readers - last_readers),
           static_cast<unsigned long long>(passes - last_passes),
           static_cast<unsigned long long>(skipped - last_skipped),
           ao_why.empty() ? "" : " (last: ", ao_why.empty() ? "" : (ao_why + ")").c_str(),
           pipelineStats.known_ao_resolves.load(), pipelineStats.known_ao_readers.load(),
           pipelineStats.ao_layouts_unknown.load());
  g_part.Log(reshade::log::level::info, line);
  last_resolves = resolves;
  last_readers = readers;
  last_passes = passes;
  last_skipped = skipped;
}

void ReportGuides() {
  const auto& indirectStats = ReadIndirectCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  if (auto& runs = ff7r::links::RayReconstructionRuns(); runs.fn != nullptr) {
    static unsigned long long last_dlss = 0, last_rr = 0;
    unsigned long long dlss = 0;
    bool wanted = false;
    const unsigned long long rr = runs.fn(&dlss, &wanted);
    snprintf(line, sizeof(line), "DLSS this window: %llu evaluations, %llu by Ray Reconstruction (%s).",
             dlss - last_dlss, rr - last_rr, wanted ? "on" : "off");
    g_part.Log(reshade::log::level::info, line);
    last_dlss = dlss;
    last_rr = rr;
  }
  if (pipelineStats.known_subsurface.load() > 0) {
    static uint64_t last_sdraws = 0, last_spasses = 0, last_sskip = 0, last_cuts[4] = {};
    const auto s_why = LastIssue(PassIssue::Subsurface);
    const uint64_t sd = SubsurfaceDraws(), sp = ReadGuideCounters().sss_passes.load(),
                   ss = ReadGuideCounters().sss_skipped.load();
    const uint64_t cuts[4] = {indirectStats.view_cut_frames.load(), indirectStats.jump_cut_frames.load(),
                              indirectStats.late_cut_frames.load(), indirectStats.updates_at_once.load()};
    const bool said = ss != last_sskip && !s_why.empty();
    snprintf(line, sizeof(line),
             "Subsurface guide for Ray Reconstruction: the game's recombine draws %llu, guides made %llu, skipped "
             "%llu%s%s. Camera cuts' first frames: %llu by the View's flag, %llu by the camera's jump, %llu known a "
             "frame late (the game's reset of its DLSS); the probes updated at once in %llu.",
             static_cast<unsigned long long>(sd - last_sdraws), static_cast<unsigned long long>(sp - last_spasses),
             static_cast<unsigned long long>(ss - last_sskip), said ? " (last: " : "",
             said ? (s_why + ")").c_str() : "", static_cast<unsigned long long>(cuts[0] - last_cuts[0]),
             static_cast<unsigned long long>(cuts[1] - last_cuts[1]),
             static_cast<unsigned long long>(cuts[2] - last_cuts[2]),
             static_cast<unsigned long long>(cuts[3] - last_cuts[3]));
    g_part.Log(reshade::log::level::info, line);
    last_sdraws = sd;
    last_spasses = sp;
    last_sskip = ss;
    for (int k = 0; k < 4; ++k) last_cuts[k] = cuts[k];
  }
  if (pipelineStats.known_blurs[0].load() + pipelineStats.known_blurs[1].load() > 0) {
    static uint64_t last_blurs[5] = {};
    const auto b_why = LastIssue(PassIssue::Blur);
    const uint64_t blurs[5] = {ReadGuideCounters().blurs_kept[0].load(), ReadGuideCounters().blurs_kept[1].load(),
                               g_blur_guides.load(), g_blur_skipped.load(), g_motion_blurs.load()};
    snprintf(line, sizeof(line),
             "Blur guide for Ray Reconstruction: made %llu; the motion blur after it: %llu; the colour kept before "
             "the depth of field %llu, before the motion blur %llu, skipped %llu",
             static_cast<unsigned long long>(blurs[2] - last_blurs[2]),
             static_cast<unsigned long long>(blurs[4] - last_blurs[4]),
             static_cast<unsigned long long>(blurs[0] - last_blurs[0]),
             static_cast<unsigned long long>(blurs[1] - last_blurs[1]),
             static_cast<unsigned long long>(blurs[3] - last_blurs[3]));
    g_part.Log(reshade::log::level::info,
               line + (blurs[3] != last_blurs[3] && !b_why.empty() ? " (last: " + b_why + ")." : std::string(".")));
    std::copy(blurs, blurs + 5, last_blurs);
    static uint64_t last_glare = 0, last_replaced = 0;
    const uint64_t draws = ReadGuideCounters().glare_draws.load();
    const uint64_t replaced = ReadGuideCounters().glare_replaced.load();
    if (draws != last_glare) {
      g_part.Log(reshade::log::level::info,
                 "Glare from Ray Reconstruction: " + std::to_string(replaced - last_replaced) + " of " +
                     std::to_string(draws - last_glare) + " expansion draws.");
      last_glare = draws;
      last_replaced = replaced;
    }
  }
}

void ReportWater() {
  const auto& environmentStats = ReadEnvironmentCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  if (pipelineStats.known_water.load() > 0) {
    static uint64_t last_wdraws = 0, last_wpasses = 0, last_wskip = 0;
    auto w_why = LastIssue(PassIssue::WaterPipeline);
    auto w_skip_why = LastIssue(PassIssue::WaterDraw);
    const uint64_t wd = environmentStats.water_draws.load(), wp = environmentStats.water_passes.load(),
                   ws = environmentStats.water_skipped.load();
    if (ws == last_wskip) w_skip_why.clear();
    snprintf(line, sizeof(line),
             "Water reflections: draws %llu, passes %llu, skipped %llu%s%s. Pipelines: known %u, clones %u, "
             "refused %u%s%s. Binds before the clones were ready: %llu.",
             static_cast<unsigned long long>(wd - last_wdraws), static_cast<unsigned long long>(wp - last_wpasses),
             static_cast<unsigned long long>(ws - last_wskip),
             w_skip_why.empty() ? "" : " (last: ", w_skip_why.empty() ? "" : (w_skip_why + ")").c_str(),
             pipelineStats.known_water.load(), pipelineStats.water_clones.load(), pipelineStats.water_refused.load(),
             w_why.empty() ? "" : " (last: ", w_why.empty() ? "" : (w_why + ")").c_str(),
             static_cast<unsigned long long>(ReadCommandListCounters().water_early_binds.load()));
    g_part.Log(reshade::log::level::info, line);
    last_wdraws = wd;
    last_wpasses = wp;
    last_wskip = ws;
  }
}

void ReportSceneFit() {
  char line[2048];
  // Whether our scene fits the views (scene_fit.hpp): the window's judgements (as of a few frames ago) and the
  // last one's points.
  static uint32_t last_fitted = 0, last_unfitted = 0, last_inside = 0;
  ff7rt::scene_fit::Counts fit;
  if (g_fit_ready && ff7rt::scene_fit::Read(&fit)) {
    snprintf(line, sizeof(line),
             "Our scene %s the view: judged to fit %u times this window, not to %u; the last judgement's %u points "
             "nearer than 100 m: ours within 1%% %u, nearer %u, farther %u, no hit %u; %u seen past what the game "
             "does not show (the camera inside a mesh in %u of the window's judgements); the rays of %u pixels "
             "started over our older copy of their surface.",
             fit.verdict == 0 ? "fits" : "does not fit", fit.fitted - last_fitted, fit.unfitted - last_unfitted,
             fit.points, fit.within, fit.nearer, fit.farther, fit.no_hit, fit.through, fit.inside - last_inside,
             fit.lifted);
    g_part.Log(reshade::log::level::info, line);
    last_fitted = fit.fitted;
    last_unfitted = fit.unfitted;
    last_inside = fit.inside;
  }
}

void ReportIndirectLight() {
  const auto& indirectStats = ReadIndirectCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  static uint64_t last_dispatches = 0, last_passes = 0, last_skipped = 0, last_binds = 0;
  auto gi_why = LastIssue(PassIssue::Indirect);
  auto refused_why = LastIssue(PassIssue::Composite);
  const uint64_t dispatches = g_sample_gi_dispatches.load(), passes = indirectStats.gi_passes.load(),
                 skipped = indirectStats.gi_skipped.load(), binds = ReadCommandListCounters().clone_binds.load();
  if (skipped == last_skipped) gi_why.clear();
  snprintf(line, sizeof(line),
           "Ambient light %s (%s): SampleGI's dispatches %llu, our passes %llu, skipped %llu%s%s; "
           "the composite's clone bound %llu times. Pipelines: composites %u (patched %u, refused %u%s%s), "
           "SampleGI %u.",
           !g_gi_ready ? "not available"
           : GiOn()    ? "ours"
                       : "the game's",
           AmbientEngineName(ActiveAmbientEngine()), static_cast<unsigned long long>(dispatches - last_dispatches),
           static_cast<unsigned long long>(passes - last_passes),
           static_cast<unsigned long long>(skipped - last_skipped),
           gi_why.empty() ? "" : " (last: ", gi_why.empty() ? "" : (gi_why + ")").c_str(),
           static_cast<unsigned long long>(binds - last_binds), pipelineStats.known_composites.load(),
           g_composite_clones.load(), pipelineStats.composite_refused.load(), refused_why.empty() ? "" : ": ",
           refused_why.c_str(), pipelineStats.known_sample_gi.load());
  std::string gi_line = line;
  // The sky our rays find (sky.hpp), and the view.
  if (g_gi_ready && g_sky_known.load(std::memory_order_relaxed)) {
    const auto by = static_cast<ff7rt::Sky::By>(g_sky_by.load(std::memory_order_relaxed));
    snprintf(line, sizeof(line),
             " The sky %.3g %.3g %.3g nits (%s), the picture's %.3g (if clear %.3g); pre-exposure %.3g.",
             g_sky_nits[0].load(std::memory_order_relaxed), g_sky_nits[1].load(std::memory_order_relaxed),
             g_sky_nits[2].load(std::memory_order_relaxed),
             by == ff7rt::Sky::By::kSun       ? "by the sun"
             : by == ff7rt::Sky::By::kClouds  ? "by the clouds before the sun"
             : by == ff7rt::Sky::By::kPicture ? "as the picture shows it"
                                              : "no sun, and none seen yet",
             g_sky_shown[0].load(std::memory_order_relaxed), g_sky_shown[1].load(std::memory_order_relaxed),
             g_view_exposure.load(std::memory_order_relaxed));
    gi_line += line;
    const auto camera = LatestCamera();
    constexpr float kDegrees = 57.29578f;
    snprintf(line, sizeof(line), " Camera at %.0f %.0f %.0f, heading %.1f, pitch %.1f.", camera.position[0],
             camera.position[1], camera.position[2], std::atan2(camera.forward[1], camera.forward[0]) * kDegrees,
             std::atan2(camera.forward[2], std::hypot(camera.forward[0], camera.forward[1])) * kDegrees);
    gi_line += line;
    if (const uint32_t misty = g_mist_fills.exchange(0, std::memory_order_relaxed); misty > 0) {
      snprintf(line, sizeof(line), " The game's mist in our mirrors (%u frames).", misty);
      gi_line += line;
    } else {
      gi_line += " No mist in our mirrors: " + LastIssue(PassIssue::Mist) + ".";
    }
  }
  // The sun it shines, as read at the sun's light draw (DeferredLightUniforms' Color and Direction).
  const auto sun = g_activity.Sun();
  const uint64_t now_present = g_presents.load(std::memory_order_relaxed);
  if (NeedsProbes() && sun.seen && now_present - sun.last_present <= lighting::kPresentsLately) {
    snprintf(line, sizeof(line), " The sun %.0f %.0f %.0f lux, toward %.3f %.3f %.3f.", sun.color[0], sun.color[1],
             sun.color[2], sun.to_sun[0], sun.to_sun[1], sun.to_sun[2]);
    gi_line += line;
    gi_line += " " + SunScaleLine(sun.scale);
  } else if (NeedsProbes()) {
    gi_line += " No active sun in this view.";
  }
  g_part.Log(reshade::log::level::info, gi_line);
  last_dispatches = dispatches;
  last_passes = passes;
  last_skipped = skipped;
  last_binds = binds;
}

void ReportDirectLight() {
  const auto& lightingStats = ReadLightingCounters();
  const auto& environmentStats = ReadEnvironmentCounters();
  const auto& indirectStats = ReadIndirectCounters();
  char line[2048];
  if (Profile().Path() || indirectStats.direct_passes.load(std::memory_order_relaxed) > 0 ||
      indirectStats.direct_skipped.load(std::memory_order_relaxed) > 0) {
    static uint64_t last_dir_p = 0, last_dir_s = 0, last_sk_ll = 0, last_sk_lp = 0, last_sk_sl = 0;
    const uint64_t dp = indirectStats.direct_passes.load(), ds = indirectStats.direct_skipped.load(),
                   sll = lightingStats.skipped_local_lights.load(),
                   slp = lightingStats.skipped_local_projections.load(), ssl = lightingStats.skipped_sun_lights.load();
    static uint64_t last_late = 0;
    const uint64_t late = lightingStats.direct_judged_late.load();
    std::string dir_why, late_why;
    {
      dir_why = LastIssue(PassIssue::Direct);
      if (late != last_late) late_why = " (last: " + LastIssue(PassIssue::Judgement) + ")";
    }
    if (ds == last_dir_s) dir_why.clear();
    snprintf(line, sizeof(line),
             "Direct light in one pass %s: our passes %llu, skipped %llu%s%s; game draws skipped: local "
             "lights %llu, local projections %llu, sun %llu; our scene judged after them %llu times%s, before them "
             "%llu in all; %llu of %llu views marked with their base colour.",
             g_direct_failed.load()       ? "not available"
             : PathTracedActive()         ? "on"
             : DirectLightsWanted() == 0u ? "off"
             : DirectLightsWanted() == 1u ? "on for ray tracing's lamps"
                                          : "on for ray tracing's lamps and sun",
             dp - last_dir_p, ds - last_dir_s, dir_why.empty() ? "" : " — ", dir_why.c_str(), sll - last_sk_ll,
             slp - last_sk_lp, ssl - last_sk_sl, late - last_late, late_why.c_str(),
             lightingStats.direct_judged_first.load(), environmentStats.marks_coloured.load(),
             environmentStats.marks.load());
    g_part.Log(reshade::log::level::info, line);
    last_late = late;
    last_dir_p = dp;
    last_dir_s = ds;
    last_sk_ll = sll;
    last_sk_lp = slp;
    last_sk_sl = ssl;
  }
}

void ReportReflections() {
  const auto& indirectStats = ReadIndirectCounters();
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  // Stage 6's reflections: the game's SSR draws, our rays at SampleGI and the rest at the composite, those skipped.
  static uint64_t last_ssr = 0, last_rays = 0, last_joint = 0, last_resolves = 0, last_skipped = 0, last_emissive = 0;
  auto reflect_why = LastIssue(PassIssue::Reflections);
  auto specular_why = LastIssue(PassIssue::Specular);
  const uint64_t joint = indirectStats.joint_passes.load();
  const uint64_t ssr = ReadLightingCounters().ssr_draws.load(), rays = indirectStats.reflection_rays.load(),
                 resolves = indirectStats.reflection_resolves.load(),
                 skipped = indirectStats.reflections_skipped.load(), emissive_p = g_emissive_passes.load();
  if (skipped == last_skipped) reflect_why.clear();
  snprintf(
      line, sizeof(line),
      "Reflections (stage 6) %s (emissive %s, %llu passes): the game's SSR draws %llu, our rays %llu, ours "
      "into its SSR texture %llu, skipped %llu%s%s. Pipelines: the game's SSR %u; composite clones with the "
      "specular path %u, refused it %u%s%s. RT GI and reflections sampled together %llu times. SSR draws that read "
      "no motion vectors: %llu.",
      g_reflections_failed.load() ? "not available"
      : ReflectionsOn()           ? "ours"
                                  : "the game's",
      g_emissive_reflections.load(std::memory_order_relaxed) ? "on" : "off",
      static_cast<unsigned long long>(emissive_p - last_emissive), static_cast<unsigned long long>(ssr - last_ssr),
      static_cast<unsigned long long>(rays - last_rays), static_cast<unsigned long long>(resolves - last_resolves),
      static_cast<unsigned long long>(skipped - last_skipped),
      reflect_why.empty() ? "" : " (last: ", reflect_why.empty() ? "" : (reflect_why + ")").c_str(),
      pipelineStats.known_ssr.load(), g_specular_clones.load(), pipelineStats.specular_refused.load(),
      specular_why.empty() ? "" : ": ", specular_why.c_str(), static_cast<unsigned long long>(joint - last_joint),
      static_cast<unsigned long long>(g_ssr_unmoved.exchange(0)));
  g_part.Log(reshade::log::level::info, line);
  last_ssr = ssr;
  last_joint = joint;
  last_rays = rays;
  last_resolves = resolves;
  last_skipped = skipped;
  last_emissive = emissive_p;
}

void ReportReplacedPasses() {
  const auto& lightingStats = ReadLightingCounters();
  char line[2048];
  // The game's passes ours replace (docs/plan.md, "The game's passes ours replace" and "..., as the default"): the
  // draws recorded under our scene's fit predicate (skipped where it fits), and the shadow maps' test.
  static uint64_t last[6] = {};
  const uint64_t skips[6] = {lightingStats.skipped_ssr.load(),
                             lightingStats.skipped_ao_draws.load(),
                             lightingStats.skipped_ao_resolves.load(),
                             lightingStats.skipped_sun_projections.load(),
                             ReadDrawCounters().skipped_shadow_draws.load(),
                             ReadEnvironmentCounters().skipped_shadow_dispatches.load()};
  bool moved = false;
  for (int i = 0; i < 6; ++i) moved = moved || skips[i] != last[i];
  const uint32_t shadows = g_skip_shadows.load(std::memory_order_relaxed);
  const bool on = g_skip_ssr || g_skip_ao || g_skip_sun_projection || shadows != 0;
  if (on || moved) {
    const char* shadow_maps[4] = {"none", "every map", "the sun's atlas", "the lamps' maps"};
    snprintf(line, sizeof(line),
             "The game's passes ours replace (SSR %s, AO %s, the sun's projection %s), under our scene's fit "
             "predicate: SSR draws %llu, AO main draws and blurs %llu, AO resolves %llu, sun projections %llu. "
             "Shadow maps skipped (a test: %s): shadow draws %llu, shadow mesh dispatches %llu. Pipelines: AO main "
             "draws %u.",
             g_skip_ssr ? "on" : "off", g_skip_ao ? "on" : "off", g_skip_sun_projection ? "on" : "off",
             static_cast<unsigned long long>(skips[0] - last[0]), static_cast<unsigned long long>(skips[1] - last[1]),
             static_cast<unsigned long long>(skips[2] - last[2]), static_cast<unsigned long long>(skips[3] - last[3]),
             shadow_maps[std::min(shadows, 3u)], static_cast<unsigned long long>(skips[4] - last[4]),
             static_cast<unsigned long long>(skips[5] - last[5]), ReadPipelineCounters().known_ao_mains.load());
    g_part.Log(reshade::log::level::info, line);
  }
  for (int i = 0; i < 6; ++i) last[i] = skips[i];
}

void ReportLamps() {
  const auto& pipelineStats = ReadPipelineCounters();
  char line[2048];
  // Stage 5's lamps: the window's most drawn and kept, the drops, the draws and reads.
  static uint64_t last_lamp_draws = 0, last_failed = 0;
  size_t logged = 0;
  const auto w = TakeLampWindow(logged);
  const uint64_t patterns = g_patterns_saved.exchange(0), missed = g_patterns_failed.exchange(0);
  if (patterns || missed) {
    snprintf(line, sizeof(line), "Lamp patterns this window: %llu captured, %llu left with the game.",
             static_cast<unsigned long long>(patterns), static_cast<unsigned long long>(missed));
    g_part.Log(reshade::log::level::info, line);
  }
  const uint64_t draws = ReadLampCounters().lamp_draws.load(), failed = ReadLampCounters().lamp_reads_failed.load();
  if (draws != last_lamp_draws || w.updates != 0) {
    snprintf(
        line, sizeof(line),
        "Lamps (%s): local light draws %llu (uniforms not read %llu), at %u SampleGIs at most %u drawn and "
        "%u kept, %u of them marked, %u gone still given; at most %u fading in and %u fading out; %u came, "
        "%u of them at once with the view (%u new views), %u moved; dropped in "
        "view %u, with their shot %u, beyond the reach %u, after %.0f s %u, past the most %u; no frustum %u; "
        "%zu lamps seen. At most %u given light beside their own, the strongest %.0f cd with it, at a white of "
        "%.4g nits. Found in the picture: at most %u (%u of them unseen copies), by %u scans (at most %u cells "
        "that glow); "
        "%u asked for copies: %u the environment's, %u props, %u of them with copies. "
        "Their grid: at most %u entries, %u lamps in a "
        "cell (%u by their own light, %u by the light beside it), cells up to %.0f cm; the finer one round the "
        "camera at most %u entries, %u lamps in a cell by the light beside it, at least %d cells a side; coarsened "
        "to fit at %u "
        "updates, none at %u (every lamp tested). "
        "Pipelines: local lights %u, their layouts not understood %u.",
        g_probes_lamps ? "at the probes' hits" : "logged only",
        static_cast<unsigned long long>(draws - last_lamp_draws), static_cast<unsigned long long>(failed - last_failed),
        w.updates, w.most_drawn, w.most_kept, w.most_marked, w.most_gone, w.most_fading_in, w.most_fading_out, w.came,
        w.came_at_once, w.new_views, w.moved, w.dropped_in_view, w.dropped_shot, w.dropped_far,
        ff7rt::lamps::Settings{}.keep_seconds, w.dropped_old, w.over, w.no_frustum, logged, w.most_lifted, w.strongest,
        w.white, w.most_found, w.most_copies, w.scans, w.most_cells, w.asked, w.environments, w.props, w.with_copies,
        w.grid_entries, w.grid_most, w.grid_most_own, w.grid_most_lifted, w.grid_cell, w.grid_near, w.grid_near_lifted,
        static_cast<int>(w.grid_near_side), w.grid_coarsened, w.grid_none, pipelineStats.known_local_lights.load(),
        pipelineStats.local_light_layouts_unknown.load());
    g_part.Log(reshade::log::level::info, line);
  }
  last_lamp_draws = draws;
  last_failed = failed;
}

void ReportProbeHealth() {
  char line[2048];
  // The bounce cache's health (probes::Health): the window's frames the GPU finished.
  const auto hw = TakeHealthWindow();
  if (hw.frames != 0) {
    snprintf(line, sizeof(line), "Bounce point proposals peak %u of %u, incomplete chains %u.", hw.peak_points,
             ff7rt::probes::kPointCapacity, hw.point_limit);
    g_part.Log(reshade::log::level::info, line);
    static uint32_t all_told = 0;
    const double px = hw.pixels > 0 ? static_cast<double>(hw.pixels) : 1.0;
    snprintf(
        line, sizeof(line),
        "Health: %u frames; at the sampled pixels ours %.2f a pixel, %.3fx the white (a frame's most %.2fx); past "
        "16x the white %llu of %llu; the brightest %.0f; cells %.0f a frame, told of a change of light %.1f%% (all "
        "of them "
        "in %u frames), finding one %.1f%%; past 8x their last %llu, not finite %llu, the "
        "brightest %.0f (an update's own %.0f: lamps %.0f; its ray's %.0f); emission past 80 %llu, the brightest "
        "read %.0f; runs of lines %u. The eye: bounced light shown x%.2f (%.2f to %.2f), the place %.2f stops from "
        "the "
        "white, open %.2f.",
        hw.frames, hw.pixel_sum / px, hw.white_sum > 0 ? hw.pixel_sum / hw.white_sum : 0.0, hw.ratio_most,
        static_cast<unsigned long long>(hw.pixels_bright), static_cast<unsigned long long>(hw.pixels), hw.pixel_most,
        static_cast<double>(hw.cells) / hw.frames,
        100.0 * static_cast<double>(hw.told) / std::max<double>(1.0, static_cast<double>(hw.cells)),
        ff7rt::probes::CellsToldFrames() - std::exchange(all_told, ff7rt::probes::CellsToldFrames()),
        100.0 * static_cast<double>(hw.found) / std::max<double>(1.0, static_cast<double>(hw.cells)),
        static_cast<unsigned long long>(hw.cells_jumped), static_cast<unsigned long long>(hw.unfinite), hw.cell_most,
        hw.direct_most, hw.lamps_most, hw.bounced_most, static_cast<unsigned long long>(hw.injected_capped),
        hw.emission_most, hw.runs, hw.eye, std::min(hw.eye_least, hw.eye_most), hw.eye_most, hw.eye_sees, hw.eye_open);
    g_part.Log(reshade::log::level::info, line);
  }
}

void WriteDiagnostics(const RuntimeSettings& settings, FileWriter& files, bool scene_needed) {
  char line[2048];
  {
    auto& c = leaf::cache;
    if (settings.capture.native_vegetation) {
      char summary[384]{};
      snprintf(summary, sizeof(summary),
               "Native vegetation: fit %u/%u, direct %u/%u, sun %u/%u (bound/fallback). Levels %08x, uploads %u, "
               "immutable views %u, pending %u, rejected %u, full %u, stale graphics tables dropped %u.",
               c.used[0].load(), c.missed[0].load(), c.used[1].load(), c.missed[1].load(), c.used[2].load(),
               c.missed[2].load(), c.available.load(), c.transfers.load(), c.visible.used.load(), c.pending.load(),
               c.failed.load(), c.full.load(), c.dropped_graphics.load());
      g_part.Log(reshade::log::level::info, summary);
    }
  }
  for (const std::string& report : g_manager.Report()) g_part.Log(reshade::log::level::info, report);
  if (g_trace_transfers && !settings.dump_folder.empty()) {
    std::vector<mesh_views::Event> events;
    const auto window = g_mesh_registry.Drain(events);
    std::vector<uint8_t> bytes(sizeof(window) + events.size() * sizeof(mesh_views::Event));
    memcpy(bytes.data(), &window, sizeof(window));
    if (!events.empty()) memcpy(bytes.data() + sizeof(window), events.data(), bytes.size() - sizeof(window));
    g_part.Log(reshade::log::level::info, "Mesh transfer window " + std::to_string(window.number) + " events " +
                                              std::to_string(window.count) + " dropped " +
                                              std::to_string(window.dropped));
    files.Write(settings.dump_folder / ("transfers-" + std::to_string(window.number) + ".muv"), std::move(bytes));
  }
  if (g_lamp_log > 2 && !settings.dump_folder.empty()) {
    static int lamps_number = 0;
    auto bytes = TakeRecordedLamps();
    if (!bytes.empty()) {
      snprintf(line, sizeof(line), "%05d.lamps", ++lamps_number);
      files.Write(settings.dump_folder / line, std::move(bytes));
    }
  }
  // The check's distances, for an image (tools/check_image.py), when a dump folder is set: written by
  // the file writer's thread, not this one.
  static int dump_number = 0;
  for (const ff7rt::capture::CheckResult& c : g_manager.TakeChecks()) {
    if (settings.dump_folder.empty() || c.image.empty()) continue;
    static_assert(sizeof(c.image[0]) == 4, "the check image's values are 4 bytes");
    const uint32_t header[2] = {c.samples_x, c.samples_y};
    std::vector<uint8_t> bytes(sizeof(header) + 4 * c.image.size());
    memcpy(bytes.data(), header, sizeof(header));
    memcpy(bytes.data() + sizeof(header), c.image.data(), 4 * c.image.size());
    const std::string prefix = settings.capture.caster_image       ? "caster_"
                               : settings.capture.vegetation_image ? "leaf_"
                                                                   : "check_";
    files.Write(settings.dump_folder / (prefix + std::to_string(++dump_number) + ".bin"), std::move(bytes));
    g_part.Log(reshade::log::level::info, "Check picture " + prefix + std::to_string(dump_number) +
                                              ".bin: the check of capture frame " + std::to_string(c.frame) + " (" +
                                              std::to_string(c.within) + " within 1%, " + std::to_string(c.farther) +
                                              " farther, " + std::to_string(c.nearer) + " nearer, " +
                                              std::to_string(c.game_hit_ours_missed) + " no hit).");
  }
  if (const uint64_t dropped = files.dropped(); dropped != 0) {
    static uint64_t last_dropped = 0;
    if (dropped != last_dropped)
      g_part.Log(reshade::log::level::warning, "Check images dropped (the disk did not keep up): " +
                                                   std::to_string(dropped - last_dropped) + " this window.");
    last_dropped = dropped;
  }
  if (!settings.capture.pause_when_off || scene_needed) g_manager.RequestCheck();  // one per active window
}

}  // namespace

void ReportFrame(uint64_t shown, FrameSpikes& frame_spikes, const RuntimeSettings& settings, FileWriter& files,
                 IDXGIAdapter3* adapter, bool scene_needed) {
  static uint64_t window_start = Now();
  static FrameWindow frames;
  static uint32_t fit_flips = 0;
  static const double frequency = Frequency();
  frames.Add(shown);
  TrackScene(settings, frequency, fit_flips);
  const uint64_t now = Now();
  const double seconds = (now - window_start) / frequency;
  if (seconds < settings.log_seconds) return;
  ReportTiming(frames.Take(), seconds, frequency, adapter);
  ReportSpikes(frame_spikes, static_cast<double>(now) / frequency);
  if (g_manager_ready) {
    ReportSurveys();
    ReportGeometry();
    ReportSun();
    ReportLocalShadows();
    ReportAmbientOcclusion();
    ReportGuides();
    ReportWater();
    ReportSceneFit();
    ReportIndirectLight();
    ReportDirectLight();
    ReportReflections();
    ReportReplacedPasses();
    ReportLamps();
    ReportProbeHealth();
    WriteDiagnostics(settings, files, scene_needed);
  }
  window_start = now;
  fit_flips = 0;
}

}  // namespace ff7rt::addon
