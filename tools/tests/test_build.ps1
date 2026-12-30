# Run in the repository root on the same build tree that will be packaged.
$ErrorActionPreference = 'Stop'
$tests = & "$PSScriptRoot/../cpu_tests.ps1"
foreach ($exe in $tests) {
  Write-Host "=== $exe ==="
  & $exe
  if ($LASTEXITCODE) { throw "$exe failed" }
}

python RayTracing/tools/check_shaders.py --shader-dir build/RayTracing/shaders --fail-on-f64
if ($LASTEXITCODE) { throw 'RayTracing check_shaders failed' }
python RayTracing/tools/check_shaders.py --all --shader-dir build/NpcMotion/shaders --fail-on-f64
if ($LASTEXITCODE) { throw 'NpcMotion check_shaders failed' }
python RayTracing/tools/check_shaders.py --all --shader-dir build/VegetationAndHairFix/shaders --fail-on-f64
if ($LASTEXITCODE) { throw 'VegetationAndHairFix check_shaders failed' }

python tools/tests/test_load_trace.py --build-dir build
if ($LASTEXITCODE) { throw 'Add-on load tests failed' }
