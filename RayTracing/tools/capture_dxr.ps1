# Capture the same offline cut-out workload twice, then verify the GPU command order.
# SPDX-License-Identifier: MIT
param(
    [Parameter(Mandatory)][ValidatePattern('^[a-zA-Z0-9_-]+$')][string]$Name,
    [ValidateSet('22745','19959')][string]$Frame = '22745',
    [string]$PixDir = "$env:ProgramFiles\Microsoft PIX\2612.15",
    [string]$NsightDir = "$env:ProgramFiles\NVIDIA Corporation\Nsight Graphics 2026.4.1"
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$exe = (Resolve-Path "$root\RayTracing\build\prop_masks_test.exe").Path
$build = Split-Path $exe
$fixture = "..\..\captures\guided-rt\props-f$Frame"
$pix = (Resolve-Path "$PixDir\pixtool.exe").Path
$tools = "$NsightDir\host\windows-desktop-nomad-x64"
$capture = (Resolve-Path "$tools\ngfx-capture.exe").Path
$replay = (Resolve-Path "$tools\ngfx-replay.exe").Path
if (Get-Process ff7rebirth* -ErrorAction SilentlyContinue) { throw 'Game running' }
if (!(Test-Path "$build\$fixture")) { throw "Missing fixture $fixture" }
if (!( & $capture --help | Select-String -SimpleMatch '--no-block-on-interfering-application')) {
    throw 'This version cannot suppress the prompt to close unrelated applications'
}
$dir = (New-Item -ItemType Directory "$root\captures\$Name").FullName
$options = "$fixture --capture-frame"
Push-Location $build
try {
    & $exe $fixture --capture-frame *> "$dir\rays.log"
    if ($LASTEXITCODE) { throw "DXR scene check failed. See $dir\rays.log" }
    # PIX parses the raw Windows command line. The quotes must start after the equals sign.
    $cmd = 'launch "' + $exe + '" --command-line="' + $options + '" take-capture --open save-capture "' + $dir + '\props.wpix"'
    $p = Start-Process $pix -ArgumentList $cmd -PassThru -Wait -WindowStyle Hidden -RedirectStandardOutput "$dir\pix.log" -RedirectStandardError "$dir\pix-errors.log"
    if ($p.ExitCode -or !(Test-Path "$dir\props.wpix")) { throw "PIX capture failed. See $dir\pix.log" }
    & $pix open-capture "$dir\props.wpix" save-event-list "$dir\pix.csv" run-debug-layer *> "$dir\pix-replay.log"
    if ($LASTEXITCODE) { throw "PIX analysis failed. See $dir\pix-replay.log" }
    # This launch is a disposable copy of the offline test. The uninstrumented check ran above.
    'n' | & $capture --no-block-on-interfering-application --no-hud --no-bundle-replayer --terminate-after-capture --exe $exe --working-dir $build --capture-frame 1 --output-dir $dir -o props --args $options *> "$dir\nsight.log"
    if ($LASTEXITCODE) { throw "Nsight capture failed. See $dir\nsight.log" }
    & $replay "$dir\props.ngfx-capture" --present-hidden --loop-count 1 *> "$dir\nsight-replay.log"
    if ($LASTEXITCODE) { throw "Nsight replay failed. See $dir\nsight-replay.log" }
    & $replay "$dir\props.ngfx-capture" --metadata-functions > "$dir\functions.json"
    if ($LASTEXITCODE) { throw 'Nsight event export failed' }
    $ops = 'BuildRaytracingAccelerationStructure', 'Dispatch', 'Present'
    $a = @(Import-Csv "$dir\pix.csv" | ForEach-Object { $_.Name.Trim() } | Where-Object { $_ -in $ops })
    $b = @((Get-Content "$dir\functions.json" -Raw | ConvertFrom-Json).function_name |
        ForEach-Object { ($_ -split '_')[-1] } | Where-Object { $_ -in $ops })
    if (($a -join ',') -ne ($b -join ',') -or ($ops | Where-Object { $_ -notin $a })) {
        throw 'Incomplete or different build, dispatch and present sequences. Inspect both event lists.'
    }
    Get-Content "$dir\rays.log"
    $a | Group-Object | Format-Table Name,Count
    Write-Output "PIX and Nsight agree on the command sequence for fixture $Frame. Captures in $dir"
} finally {
    Pop-Location
}
