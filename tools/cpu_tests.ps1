# Shared by local preflight and Windows CI. Return executable paths relative to the repo.
# Tests requiring game files stay in check_fast.ps1.
@(
  'build\Anisotropic\sampler_stats_test.exe',
  'build\VegetationAndHairFix\patch_worker_test.exe',
  'build\command_list_test.exe',
  'build\NpcMotion\rr_completion_test.exe',
  'build\NpcMotion\rr_camera_test.exe',
  'build\NpcMotion\rr_preset_test.exe',
  'build\NpcMotion\dynamic_fg_test.exe',
  'build\NpcMotion\bias_routine_test.exe',
  'build\NpcMotion\bone_history_test.exe',
  'build\NpcMotion\heap_views_test.exe',
  'build\RayTracing\flat_table_test.exe',
  'build\RayTracing\lighting_profile_test.exe',
  'build\RayTracing\pass_times_test.exe',
  'build\RayTracing\capture_state_test.exe',
  'build\RayTracing\device_startup_test.exe',
  'build\RayTracing\wind_views_test.exe',
  'build\common\ini_float_test.exe',
  'build\common\background_test.exe',
  'build\common\closing_fault_test.exe',
  'build\common\pipeline_recipe_test.exe',
  'build\common\recent_test.exe',
  'build\common\method_hook_test.exe',
  'build\common\shader_memory_test.exe',
  'build\StreamingFix\log_file_test.exe'
)
