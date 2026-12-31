// SPDX-License-Identifier: MIT
#include "addon/addon_runtime.hpp"
#include "common/links.hpp"

namespace ff7rt::addon {

// The sequence language uses integer percentages. Preserve the actual floats across edits.
std::function<bool()> CaptureSnapshot(const std::string& name) {
  auto save = [](auto& setting) {
    return [&setting, original = setting.load()] {
      setting = original;
      return true;
    };
  };
  if (name == "hair_lets") return save(g_hair_lets);
  if (name == "hair_start") return save(g_hair_bias);
  if (name == "ao_cm") return save(g_ao_radius);
  if (name == "ao_percent") return save(g_ao_strength);
  if (name == "bounced") return save(g_bounced_light);
  return {};
}
bool CaptureGetToggle(const std::string& name, int* out) {
  const auto p = g_profiles.Requested();
  if (name == "lighting" || name == "enabled") {
    *out = p.enabled ? 1 : 0;
  } else if (name == "quality_mask") {
    *out = p.quality;
  } else if (name == "capture_test") {
    *out = g_capture_test.load(std::memory_order_relaxed);
  } else if (name == "sun") {
    *out = p.Checked(lighting::kSun) ? 1 : 0;
  } else if (name == "local") {
    *out = p.Checked(lighting::kLocal) ? 1 : 0;
  } else if (name == "faces") {
    *out = g_face_shadows.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "local_unsh") {
    *out = g_local_unshadowed.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "hair_lets") {
    *out = static_cast<int>(g_hair_lets.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "hair_start") {
    *out = static_cast<int>(g_hair_bias.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "hair_pairs") {
    *out = g_hair_pairs.load(std::memory_order_relaxed);
  } else if (name == "sun_scaled") {
    *out = g_sun_scaled.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "ray_lift") {
    *out = g_ray_lifts.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "sizes") {
    *out = g_least_size.load(std::memory_order_relaxed);
  } else if (name == "sun_map") {
    *out = g_show_level_shadow.load(std::memory_order_relaxed) ? 3 : g_level_shadow.load(std::memory_order_relaxed);
  } else if (name == "local_soft") {
    *out = g_local_soft_override.load(std::memory_order_relaxed);
  } else if (name == "ao") {
    *out = p.Checked(lighting::kAo) ? 1 : 0;
  } else if (name == "ao_cm") {
    *out = static_cast<int>(g_ao_radius.load(std::memory_order_relaxed) + 0.5f);
  } else if (name == "ao_percent") {
    *out = static_cast<int>(g_ao_strength.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "bounced") {
    *out = static_cast<int>(g_bounced_light.load(std::memory_order_relaxed) * 100.0f + 0.5f);
  } else if (name == "day") {
    *out = g_day.load(std::memory_order_relaxed);
  } else if (name == "eye") {
    *out = g_eye.load(std::memory_order_relaxed);
  } else if (name == "eye_lamps") {
    *out = g_eye_lamps.load(std::memory_order_relaxed);
  } else if (name == "sky_clouds") {
    *out = g_sky_clouds.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "lamp_times") {
    *out = g_lamp_times.load(std::memory_order_relaxed);
  } else if (name == "lamp_most") {
    *out = g_lamp_most.load(std::memory_order_relaxed);
  } else if (name == "lamp_nit") {
    *out = g_lamp_nit.load(std::memory_order_relaxed);
  } else if (name == "lamp_gleam") {
    *out = g_lamp_gleam.load(std::memory_order_relaxed);
  } else if (name == "found_times") {
    *out = g_found_times.load(std::memory_order_relaxed);
  } else if (name == "found_copies") {
    *out = g_found_copies.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "fire_times") {
    *out = g_fire_times.load(std::memory_order_relaxed);
  } else if (name == "candle_share") {
    *out = g_candle_share.load(std::memory_order_relaxed);
  } else if (name == "mist") {
    *out = g_mist.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "gi") {
    *out = p.Checked(lighting::kGi) ? 1 : 0;
  } else if (name == "reflections") {
    *out = p.Checked(lighting::kReflections) ? 1 : 0;
  } else if (name == "rr_form") {
    *out = g_rr_form.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_character") {
    *out = g_rr_character_on.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "contact") {
    *out = static_cast<int>(g_rr_contact.load(std::memory_order_relaxed));
  } else if (name == "detail") {
    *out = g_rr_detail.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "detail_view") {
    *out = g_rr_detail_view.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_hits") {
    *out = static_cast<int>(g_rr_hits.load(std::memory_order_relaxed));
  } else if (name == "bounce_test") {
    *out = static_cast<int>(g_bounce_test.load(std::memory_order_relaxed));
  } else if (name == "path_rays") {
    *out = static_cast<int>(g_path_rays.load(std::memory_order_relaxed));
  } else if (name == "pairs") {
    *out = static_cast<int>(g_scenery_pairs.load(std::memory_order_relaxed));
  } else if (name == "rr_fresh") {
    *out = g_rr_fresh.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "bounce") {
    *out = g_bounce_cache.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "chr_hits") {
    *out = static_cast<int>(g_rr_character_hits.load(std::memory_order_relaxed));
  } else if (name == "props_env") {
    *out = g_props_as_environment.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "albedo_off") {
    *out = g_albedo_off.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "glossy_form") {
    *out = g_rr_glossy_form.load(std::memory_order_relaxed);
  } else if (name == "skip_ssr") {
    *out = g_skip_ssr.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "skip_ao") {
    *out = g_skip_ao.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "skip_sunproj") {
    *out = g_skip_sun_projection.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "skip_shadows") {
    *out = static_cast<int>(g_skip_shadows.load(std::memory_order_relaxed));
  } else if (name == "detail_rays") {
    *out = static_cast<int>(g_rr_detail_rays.load(std::memory_order_relaxed));
  } else if (name == "rough_one_hit") {
    *out = g_rr_rough_one_hit.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "ao_rays") {
    *out = static_cast<int>(g_rr_ao_rays.load(std::memory_order_relaxed));
  } else if (name == "emissive") {
    *out = g_emissive_reflections.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "emissive_k") {
    *out = static_cast<int>(g_emissive_k.load(std::memory_order_relaxed));
  } else if (name == "rr_diag") {
    *out = static_cast<int>(g_rr_diag.load(std::memory_order_relaxed));
  } else if (name == "diag_pass") {
    *out = static_cast<int>(g_rr_diag_pass.load(std::memory_order_relaxed));
  } else if (name == "hair_kind") {
    *out = g_rr_hair_kind.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_white") {
    *out = g_rr_white.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "rr_far") {
    *out = static_cast<int>(g_rr_far_lookups.load(std::memory_order_relaxed));
  } else if (name == "open_tests") {
    *out = static_cast<int>(g_rr_open_tests.load(std::memory_order_relaxed));
  } else if (name == "quality") {
    *out = static_cast<int>(g_ambient_quality.load(std::memory_order_relaxed));
  } else if (name == "path_traced") {
    *out = p.Path() ? 1 : 0;
  } else if (name == "path_indirect") {
    *out = g_path_indirect.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "pt_debug") {
    *out = static_cast<int>(g_pt_debug.load(std::memory_order_relaxed));
  } else if (name == "blockers") {
    *out = static_cast<int>(g_show_blockers.load(std::memory_order_relaxed));
  } else if (name == "skin_rays") {
    *out = ff7rt::probes::SubsurfaceRaysSet();
  } else if (name == "sss_guide") {
    *out = g_sss_guide.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "blur_guide") {
    *out = g_blur_guide.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "blur_after") {
    *out = g_blur_after.load(std::memory_order_relaxed) ? 1 : 0;
  } else if (name == "cut") {
    *out = 0;  // one frame's: nothing to put back
  } else {
    return false;
  }
  return true;
}

bool CaptureSetToggle(const std::string& name, int value) {
  const auto before = g_profiles.Requested();
  auto p = before;
  if (name == "lighting" || name == "enabled") {
    p.enabled = value != 0;
  } else if (name == "quality_mask") {
    p.quality = static_cast<uint8_t>(value & 63);
  } else if (name == "capture_test") {
    g_capture_test = static_cast<uint32_t>(value) & 0xffffu;
  } else if (name == "sun") {
    p.Check(lighting::kSun, value != 0);
  } else if (name == "local") {
    p.Check(lighting::kLocal, value != 0);
  } else if (name == "faces") {
    g_face_shadows = value != 0;
    g_manager.SetNonCasterSkinnedCast(value != 0);
  } else if (name == "local_unsh") {
    g_local_unshadowed = value != 0;
  } else if (name == "hair_lets") {
    g_hair_lets = std::clamp(value, 0, 100) * 0.01f;
  } else if (name == "hair_start") {
    g_hair_bias = std::clamp(value * 0.01f, 0.0f, ff7rt::kHairMost);
  } else if (name == "hair_pairs") {
    g_hair_pairs = std::clamp(value, -1, 2);
  } else if (name == "sun_scaled") {
    g_sun_scaled = value != 0;
  } else if (name == "ray_lift") {
    g_ray_lifts = value != 0;
  } else if (name == "sizes") {
    g_least_size = std::clamp(value, 0, 10000);
    g_manager.SetLeastSize(static_cast<uint32_t>(g_least_size.load(std::memory_order_relaxed)));
  } else if (name == "sun_map") {
    g_level_shadow = std::clamp(value, 0, 2);
    g_show_level_shadow = value == 3;
  } else if (name == "local_soft") {
    g_local_soft_override = std::clamp(value, -1, 1);
  } else if (name == "ao") {
    p.Check(lighting::kAo, value != 0);
  } else if (name == "ao_cm") {
    g_ao_radius = static_cast<float>(std::clamp(value, 10, 5000));
  } else if (name == "ao_percent") {
    g_ao_strength = std::clamp(value, 0, 100) * 0.01f;
  } else if (name == "bounced") {
    g_bounced_light = std::clamp(value * 0.01f, kLeastBounced, kMostBounced);
  } else if (name == "day") {
    g_day = std::clamp(value, -1, 3);
  } else if (name == "eye") {
    g_eye = std::clamp(value, -1, 10000);
  } else if (name == "eye_lamps") {
    g_eye_lamps = std::clamp(value, -1, 100);
  } else if (name == "sky_clouds") {
    g_sky_clouds = value != 0;
  } else if (name == "lamp_times") {
    g_lamp_times = std::clamp(value, -1, 100000);
  } else if (name == "lamp_most") {
    g_lamp_most = std::clamp(value, -1, 1000000);
  } else if (name == "lamp_nit") {
    g_lamp_nit = std::clamp(value, -1, 100000);
  } else if (name == "lamp_gleam") {
    g_lamp_gleam = std::clamp(value, -1, 1000);
  } else if (name == "found_times") {
    g_found_times = std::clamp(value, -1, 100000);
  } else if (name == "found_copies") {
    g_found_copies = value != 0;
  } else if (name == "fire_times") {
    g_fire_times = std::clamp(value, -1, 100000);
  } else if (name == "candle_share") {
    g_candle_share = std::clamp(value, -1, 1000);
  } else if (name == "mist") {
    g_mist = value != 0;
  } else if (name == "gi") {
    p.Check(lighting::kGi, value != 0);
  } else if (name == "reflections") {
    p.Check(lighting::kReflections, value != 0);
  } else if (name == "rr_form") {
    g_rr_form = value != 0;
  } else if (name == "rr_character") {
    g_rr_character_on = value != 0;
  } else if (name == "contact") {
    g_rr_contact = static_cast<uint32_t>(value) & 3u;
  } else if (name == "detail") {
    g_rr_detail = value != 0;
  } else if (name == "detail_view") {
    g_rr_detail_view = value != 0;
  } else if (name == "rr_hits") {
    g_rr_hits = static_cast<uint32_t>(std::clamp(value, 1, 2));
  } else if (name == "bounce_test") {
    g_bounce_test = static_cast<uint32_t>(value) & kBounceTestBits;  // probes::SetBounceTest's, kKeepLastShot
  } else if (name == "path_rays") {
    g_path_rays = static_cast<uint32_t>(std::clamp(value, 0, 8));
  } else if (name == "pairs") {
    g_scenery_pairs = static_cast<uint32_t>(std::clamp(value, 0, 2));
  } else if (name == "rr_fresh") {
    g_rr_fresh = value != 0;
  } else if (name == "bounce") {
    g_bounce_cache = value != 0;
  } else if (name == "chr_hits") {
    g_rr_character_hits = static_cast<uint32_t>(std::clamp(value, 1, 2));
  } else if (name == "props_env") {
    g_props_as_environment = value != 0;
  } else if (name == "albedo_off") {
    g_albedo_off = value != 0;
  } else if (name == "glossy_form") {
    g_rr_glossy_form = std::clamp(value, 0, 3);
  } else if (name == "path_traced") {
    p.mode = value ? lighting::Mode::kPath : lighting::Mode::kRay;
  } else if (name == "path_indirect") {
    g_path_indirect = value != 0;
  } else if (name == "pt_debug") {
    g_pt_debug = static_cast<uint32_t>(std::clamp(value, 0, 268435455));
  } else if (name == "blockers") {
    g_show_blockers = static_cast<uint32_t>(std::clamp(value, 0, 3));
  } else if (name == "skin_rays") {
    ff7rt::probes::SetSubsurfaceRays(value);
  } else if (name == "sss_guide") {
    g_sss_guide = value != 0;
  } else if (name == "blur_guide") {
    g_blur_guide = value != 0;
  } else if (name == "blur_after") {
    g_blur_after = value != 0;
  } else if (name == "cut") {
    if (value > 0) g_test_cut_in = value;
  } else if (name == "skip_ssr") {
    g_skip_ssr = value != 0;
  } else if (name == "skip_ao") {
    g_skip_ao = value != 0;
  } else if (name == "skip_sunproj") {
    g_skip_sun_projection = value != 0;
  } else if (name == "skip_shadows") {
    g_skip_shadows = static_cast<uint32_t>(std::clamp(value, 0, 3));
  } else if (name == "detail_rays") {
    g_rr_detail_rays = static_cast<uint32_t>(std::clamp(value, 0, 15));
  } else if (name == "rough_one_hit") {
    g_rr_rough_one_hit = value != 0;
  } else if (name == "ao_rays") {
    g_rr_ao_rays = static_cast<uint32_t>(std::clamp(value, 0, 16));
  } else if (name == "emissive") {
    g_emissive_reflections = value != 0;
    SceneOnForOurs();
  } else if (name == "emissive_k") {
    g_emissive_k = static_cast<uint32_t>(std::clamp(value, 0, 255));
  } else if (name == "rr_diag") {
    g_rr_diag = static_cast<uint32_t>(std::clamp(value, 0, 63));
  } else if (name == "diag_pass") {
    g_rr_diag_pass = static_cast<uint32_t>(std::clamp(value, 0, 2));
  } else if (name == "hair_kind") {
    g_rr_hair_kind = value != 0;
  } else if (name == "rr_white") {
    g_rr_white = value != 0;
  } else if (name == "rr_far") {
    g_rr_far_lookups = static_cast<uint32_t>(std::clamp(value, 0, 60) / 4 * 4);
  } else if (name == "open_tests") {
    g_rr_open_tests = static_cast<uint32_t>(std::clamp(value, 0, 60) / 4 * 4);
  } else if (name == "quality") {
    g_ambient_quality = static_cast<uint32_t>(std::clamp(value, 0, static_cast<int>(kQualities)));
  } else {
    return false;
  }
  return p == before || g_profiles.Request(before, p);
}

}  // namespace ff7rt::addon
