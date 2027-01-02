# Fast CPU-only pre-flight check (~10 s, safe to run while the game is open).
# Runs static lint/contracts, TextureUpscaler format tests, pure-CPU C++ tests, load_trace lifecycle contracts,
# and static DXIL shader checks. Compact by default (1 line per passing stage; full output on failure).
# Examples:
#   .\tools\check_fast.ps1            # run checks against existing build\ binaries
#   .\tools\check_fast.ps1 -Build     # build test and add-on targets first, including the offline hair test
#   .\tools\check_fast.ps1 -ShowOutput # stream full per-step output even on pass
param(
  [switch]$Build,
  [string]$GameExe = $env:FF7REBIRTH_EXE,
  [switch]$ShowOutput
)
$ErrorActionPreference = 'Stop'
if ($GameExe) {
  if (-not (Test-Path -LiteralPath $GameExe -PathType Leaf)) { throw "Configured game executable missing: $GameExe" }
  $GameExe = (Resolve-Path -LiteralPath $GameExe).Path
}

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
  $cpuTests = & "$root\tools\cpu_tests.ps1"
  $targets = @($cpuTests | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_) })
  $targets += @('frame_limit_test', 'streaming_fix_test', 'resolution_menu_test')
  if ($Build) {
    # The combined add-on and softedges_test embed separate copies of the same shaders.
    # Keep both up to date. Running the GPU test still needs a separate, idle session.
    $targets += 'softedges_test'
    if (Test-Path -LiteralPath 'third_party/dlss/lib/nvsdk_ngx_s.lib') {
      $targets += @('rr_test', 'rr_frames')
    }
    $targets += @(python tools/tests/test_load_trace.py --targets)
    if ($LASTEXITCODE) { throw 'Cannot read load test targets' }
    if ($ShowOutput) {
      Invoke-Step 'build CPU test & Combined targets' { & "$root\build.ps1" @targets }
    } else {
      Invoke-Step 'build CPU test & Combined targets' { & "$root\build.ps1" @targets -Log build\check_fast_build.log }
    }
  } else {
    $ninja = (Select-String -Path build/CMakeCache.txt -Pattern '^CMAKE_MAKE_PROGRAM:[^=]+=(.+)$').Matches.Groups[1].Value
    if (-not $ninja) { throw 'Missing Ninja configuration. Run check_fast.ps1 -Build.' }
    $plan = & $ninja -C build -n @targets
    if ($LASTEXITCODE -or $plan[-1] -ne 'ninja: no work to do.') {
      throw 'CPU test inputs changed. Run check_fast.ps1 -Build.'
    }
  }

  Invoke-Step 'Python lint (-Changed)' { & "$root\lint.ps1" -Changed -PythonOnly }
  Invoke-Step 'contract checks' { & python tools\check_contracts.py }

  $utArgs = @('-m', 'unittest', 'discover', '-s', 'TextureUpscaler\tests')
  if ($ShowOutput) { $utArgs += '-v' }
  Invoke-Step 'TextureUpscaler format tests' { & python @utArgs }

  # What a shader container answered, remembered (common/dxc.hpp): the name search always; the reflection's questions
  # too where dxcompiler and captured shader containers are (git-ignored, so not in CI).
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
  foreach ($exe in $cpuTests) {
    if (-not (Test-Path $exe)) { throw "Missing $exe (re-run with -Build)" }
    $testArgs = @()
    if ((Split-Path -Leaf $exe) -eq 'shader_memory_test.exe') { $testArgs = $memoryArgs }
    Invoke-Step (Split-Path -Leaf $exe) { & $exe @testArgs }
  }

  # The searches in the game's executable (FrameLimit's and StreamingFix's game_code.hpp), where the game is installed
  # (so not in CI): after a patch of the game they say at once which add-on no longer finds its place. The executable
  # is only mapped and read.
  if (-not $GameExe) { $GameExe = 'C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64\ff7rebirth_.exe' }
  if (Test-Path -LiteralPath $GameExe -PathType Leaf) {
    foreach ($exe in 'build\FrameLimit\frame_limit_test.exe', 'build\StreamingFix\streaming_fix_test.exe',
                      'build\NpcMotion\resolution_menu_test.exe') {
      if (-not (Test-Path $exe)) { throw "Missing $exe (re-run with -Build)" }
      Invoke-Step (Split-Path -Leaf $exe) { & $exe $GameExe }
    }
  } else {
    Write-Host '[skip] Game executable missing. Skipped FrameLimit, StreamingFix and resolution menu checks. Supply -GameExe or FF7REBIRTH_EXE.' -ForegroundColor Yellow
  }

  Invoke-Step 'ZIP validation' { & ./tools/tests/test_package.ps1 }
  Invoke-Step 'save recovery tests' { & python tools\tests\test_save_recovery.py }
  Invoke-Step 'installer rollback tests' { & ./tools/tests/test_install.ps1 }
  Invoke-Step 'load_trace add-on contract tests' { & python tools\tests\test_load_trace.py --build-dir build }
  # The session tools' own decisions (whose game game.py may close, route_ab.py's swap of the installed add-on): no
  # game and no Steam needed, but the packages the session tools import (numpy, Pillow, scipy, OpenCV): the shared analysis
  # Python in the Tools folder beside the Projects folder that holds this repository, as launch_rdc.ps1 finds it
  # (FF7REBIRTH_PYTHON overrides it). Windows CI runs the same inventory in an isolated environment.
  $sessionPython = $env:FF7REBIRTH_PYTHON ?? (Join-Path $root '..\..\Tools\Python\analysis\Scripts\python.exe')
  if (Test-Path $sessionPython) {
    Invoke-Step 'session and image analysis tests' { & $sessionPython tools\tests\test_analysis.py }
  } else {
    Write-Host '[skip] Session and image analysis tests require FF7REBIRTH_PYTHON or the shared analysis environment.'
  }

  $shaderDirs = @(
    @{ Dir = 'build\RayTracing\shaders'; Extra = @() },
    @{ Dir = 'build\NpcMotion\shaders'; Extra = @('--all') },
    @{ Dir = 'build\VegetationAndHairFix\shaders'; Extra = @('--all') }
  )
  foreach ($s in $shaderDirs) {
    if ($Build -and -not (Test-Path $s.Dir)) { throw "Missing shader output: $($s.Dir)" }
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
