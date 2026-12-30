# Fast CPU-only pre-flight check (~10 s, safe to run while the game is open).
# Runs static lint/contracts, TextureUpscaler format tests, pure-CPU C++ tests, load_trace lifecycle contracts,
# and static DXIL shader checks. Compact by default (1 line per passing stage; full output on failure).
# Examples:
#   .\tools\check_fast.ps1            # run checks against existing build\ binaries
#   .\tools\check_fast.ps1 -Build     # build required CPU test/add-on targets first
#   .\tools\check_fast.ps1 -ShowOutput # stream full per-step output even on pass
param(
  [switch]$Build,
  [switch]$ShowOutput
)
$ErrorActionPreference = 'Stop'

function Invoke-Step([string]$Label, [scriptblock]$Body) {
  if ($ShowOutput) {
    Write-Host "=== $Label ===" -ForegroundColor Cyan
    & $Body
    if ($LASTEXITCODE -ne 0) { throw "$Label failed (exit $LASTEXITCODE)" }
    return
  }
  $prevEap = $ErrorActionPreference
  $ErrorActionPreference = 'Continue'
  $global:LASTEXITCODE = 0
  $err = $null
  $out = @()
  try {
    $out = & $Body *>&1
  } catch {
    $err = $_
  } finally {
    $ErrorActionPreference = $prevEap
  }
  $code = $LASTEXITCODE
  if ($err -or $code -ne 0) {
    Write-Host "[FAIL] $Label (exit $code)" -ForegroundColor Red
    $out | ForEach-Object { Write-Host "$_" }
    if ($err) { Write-Host "$err" -ForegroundColor Red }
    throw "$Label failed (exit $code)"
  }
  $last = ($out | ForEach-Object { "$_" } | Where-Object { $_.Trim() -ne '' } | Select-Object -Last 1)
  if ($last) {
    Write-Host ("[ok]   {0}: {1}" -f $Label, $last) -ForegroundColor Green
  } else {
    Write-Host ("[ok]   {0}" -f $Label) -ForegroundColor Green
  }
}

$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
  if ($Build) {
    $targets = @('command_list_test', 'rr_preset_test', 'bias_routine_test', 'heap_views_test', 'flat_table_test', 'lighting_profile_test', 'pass_times_test', 'background_test', 'closing_fault_test', 'pipeline_recipe_test', 'recent_test', 'method_hook_test',
                 'shader_memory_test', 'log_file_test', 'frame_limit_test', 'streaming_fix_test', 'resolution_menu_test', 'load_trace', 'FF7RebirthMods', 'FF7RebirthModsLighting',
                 'FF7RebirthAnisotropic', 'dynamic_fg_test')
    if ($ShowOutput) {
      Invoke-Step 'build CPU test & Combined targets' { & "$root\build.ps1" @targets }
    } else {
      Invoke-Step 'build CPU test & Combined targets' { & "$root\build.ps1" @targets -Log build\check_fast_build.log }
    }
  }

  Invoke-Step 'Python lint (-Changed)' { & "$root\lint.ps1" -Changed -PythonOnly }
  Invoke-Step 'contract checks' { & python tools\check_contracts.py }

  $utArgs = @('-m', 'unittest', 'discover', '-s', 'TextureUpscaler\tests')
  if ($ShowOutput) { $utArgs += '-v' }
  Invoke-Step 'TextureUpscaler format tests' { & python @utArgs }

  $cpuTests = @(
    'build\command_list_test.exe',
    'build\NpcMotion\rr_preset_test.exe',
    'build\NpcMotion\dynamic_fg_test.exe',
    'build\NpcMotion\bias_routine_test.exe',
    'build\NpcMotion\heap_views_test.exe',
    'build\RayTracing\flat_table_test.exe',
    'build\RayTracing\lighting_profile_test.exe',
    'build\RayTracing\pass_times_test.exe',
    'build\common\background_test.exe',
    'build\common\closing_fault_test.exe',
    'build\common\pipeline_recipe_test.exe',
    'build\common\recent_test.exe',
    'build\common\method_hook_test.exe',
    'build\StreamingFix\log_file_test.exe'
  )
  foreach ($exe in $cpuTests) {
    if (-not (Test-Path $exe)) {
      throw "Missing $exe (re-run with -Build)"
    }
    Invoke-Step (Split-Path -Leaf $exe) { & $exe }
  }

  # What a shader container answered, remembered (common/dxc.hpp): the name search always; the reflection's questions
  # too where dxcompiler and captured shader containers are (git-ignored, so not in CI).
  $memoryTest = 'build\common\shader_memory_test.exe'
  if (-not (Test-Path $memoryTest)) { throw "Missing $memoryTest (re-run with -Build)" }
  $memoryArgs = @()
  $dxcLine = Select-String -Path 'build\CMakeCache.txt' -Pattern '^DXC_EXE:FILEPATH=(.+)$' -ErrorAction SilentlyContinue
  if ($dxcLine) {
    # A street's draw pipelines, dumped by RayTracing\tools\rdc\rdc_draw_pipelines.py.
    $shaders = 'captures\guided-rt\street-pipelines'
    if (Test-Path "$shaders\pipelines.txt") {
      $memoryArgs = @((Split-Path $dxcLine.Matches[0].Groups[1].Value), $shaders)
    } else {
      Write-Host '[skip] shader reflection on game captures (no shader dumps). Running the synthetic tests.'
    }
  }
  Invoke-Step 'shader_memory_test.exe' { & $memoryTest @memoryArgs }

  # The searches in the game's executable (FrameLimit's and StreamingFix's game_code.hpp), where the game is installed
  # (so not in CI): after a patch of the game they say at once which add-on no longer finds its place. The executable
  # is only mapped and read.
  $gameExe = 'C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ff7rebirth_.exe'
  if (Test-Path $gameExe) {
    foreach ($exe in 'build\FrameLimit\frame_limit_test.exe', 'build\StreamingFix\streaming_fix_test.exe',
                      'build\NpcMotion\resolution_menu_test.exe') {
      if (-not (Test-Path $exe)) { throw "Missing $exe (re-run with -Build)" }
      Invoke-Step (Split-Path -Leaf $exe) { & $exe $gameExe }
    }
  }

  Invoke-Step 'load_trace add-on contract tests' { & python tools\test_load_trace.py --build-dir build }
  # The session tools' own decisions (whose game game.py may close, route_ab.py's swap of the installed add-on): no
  # game and no Steam needed, but the packages the session tools import (numpy, Pillow, scipy, OpenCV): the shared analysis
  # Python in the Tools folder beside the Projects folder that holds this repository, as launch_rdc.ps1 finds it
  # (FF7REBIRTH_PYTHON overrides it). Not in CI, and skipped where that Python is not there.
  $sessionPython = $env:FF7REBIRTH_PYTHON ?? (Join-Path $root '..\..\Tools\Python\analysis\Scripts\python.exe')
  if (Test-Path $sessionPython) {
    Invoke-Step 'session tool tests' { & $sessionPython tools\test_session_tools.py }
    Invoke-Step 'wind, caster and mask analysis tests' { & $sessionPython -u -m unittest discover -s RayTracing\tools\rdc }
    Invoke-Step 'vegetation capture tests' { & $sessionPython tools\test_vegetation.py }
    Invoke-Step 'river contact tests' { & $sessionPython tools\test_shoreline.py }
    Invoke-Step 'pickup switch capture tests' { & $sessionPython NpcMotion\tools\test_pickup_switch.py }
  }

  $shaderDirs = @(
    @{ Dir = 'build\RayTracing\shaders'; Extra = @() },
    @{ Dir = 'build\NpcMotion\shaders'; Extra = @('--all') },
    @{ Dir = 'build\VegetationAndHairFix\shaders'; Extra = @('--all') }
  )
  foreach ($s in $shaderDirs) {
    if (Test-Path $s.Dir) {
      $shaderArgs = @('RayTracing\tools\check_shaders.py', '--shader-dir', $s.Dir, '--fail-on-f64') + $s.Extra
      if (-not $ShowOutput) { $shaderArgs += '--quiet' }
      Invoke-Step ("DXIL checks ({0})" -f $s.Dir) { & python @shaderArgs }
    }
  }

  # The last finished CI run on main, where GitHub answers. A warning only: it says what the pushed tree did there,
  # not this one (its lint job was red for three commits in December 2026 before anybody looked).
  if (Get-Command gh -ErrorAction SilentlyContinue) {
    $ci = $null
    try {
      $ci = & gh run list --branch main --status completed --limit 1 --json headSha,conclusion 2>$null | ConvertFrom-Json
    } catch { $ci = $null }
    $global:LASTEXITCODE = 0
    if ($ci -and $ci[0].conclusion -eq 'success') {
      Write-Host ("[ok]   CI: the last finished run on main ({0}) passed" -f $ci[0].headSha.Substring(0, 7)) -ForegroundColor Green
    } elseif ($ci) {
      Write-Host ("[warn] CI: the last finished run on main ({0}) ended in {1}: gh run view --log-failed" -f $ci[0].headSha.Substring(0, 7), $ci[0].conclusion) -ForegroundColor Yellow
    }
  }

  Write-Host 'check_fast ok' -ForegroundColor Green
} finally {
  Pop-Location
}
