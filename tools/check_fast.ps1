# Fast CPU-only pre-flight check (~10 s, safe to run while the game is open).
# Runs static lint/contracts, TextureUpscaler format tests, pure-CPU C++ tests, load_trace lifecycle contracts,
# and static DXIL shader checks.
# Examples:
#   .\tools\check_fast.ps1            # run checks against existing build\ binaries
#   .\tools\check_fast.ps1 -Build     # build required CPU test/add-on targets first
param(
  [switch]$Build
)
$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
  if ($Build) {
    Write-Host '=== build CPU test & Combined targets ===' -ForegroundColor Cyan
    & "$root\build.ps1" rr_preset_test bias_routine_test flat_table_test pass_times_test load_trace FF7RebirthMods FF7RebirthAnisotropic
    if ($LASTEXITCODE -ne 0) { throw 'build failed' }
  }

  Write-Host '=== Python lint (-Changed) + contracts ===' -ForegroundColor Cyan
  & "$root\lint.ps1" -Changed -PythonOnly
  if ($LASTEXITCODE -ne 0) { throw 'Python lint failed' }
  & python tools\check_contracts.py
  if ($LASTEXITCODE -ne 0) { throw 'contract check failed' }

  Write-Host '=== TextureUpscaler format tests ===' -ForegroundColor Cyan
  & python -m unittest discover -s TextureUpscaler\tests -v
  if ($LASTEXITCODE -ne 0) { throw 'TextureUpscaler tests failed' }

  $cpuTests = @(
    'build\NpcMotion\rr_preset_test.exe',
    'build\NpcMotion\bias_routine_test.exe',
    'build\RayTracing\flat_table_test.exe',
    'build\RayTracing\pass_times_test.exe'
  )
  Write-Host '=== CPU C++ tests ===' -ForegroundColor Cyan
  foreach ($exe in $cpuTests) {
    if (-not (Test-Path $exe)) {
      throw "Missing $exe (re-run with -Build)"
    }
    Write-Host "--- $exe ---"
    & $exe
    if ($LASTEXITCODE -ne 0) { throw "$exe failed (exit $LASTEXITCODE)" }
  }

  Write-Host '=== load_trace add-on contract tests ===' -ForegroundColor Cyan
  & python tools\test_load_trace.py --build-dir build
  if ($LASTEXITCODE -ne 0) { throw 'load_trace contract tests failed' }

  Write-Host '=== static DXIL shader checks ===' -ForegroundColor Cyan
  $shaderDirs = @(
    @{ Dir = 'build\RayTracing\shaders'; Extra = @() },
    @{ Dir = 'build\NpcMotion\shaders'; Extra = @('--all') },
    @{ Dir = 'build\VegetationAndHairFix\shaders'; Extra = @('--all') }
  )
  foreach ($s in $shaderDirs) {
    if (Test-Path $s.Dir) {
      Write-Host ("--- {0} ---" -f $s.Dir)
      & python RayTracing\tools\check_shaders.py --shader-dir $s.Dir --fail-on-f64 @($s.Extra)
      if ($LASTEXITCODE -ne 0) { throw "check_shaders failed for $($s.Dir)" }
    }
  }

  Write-Host 'check_fast ok' -ForegroundColor Green
} finally {
  Pop-Location
}
