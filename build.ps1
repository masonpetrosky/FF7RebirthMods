# Builds every add-on (or only the given CMake targets) with the newest installed Visual Studio (x64, Release).
# Output: build\<Mod>\FF7Rebirth<Mod>.addon64, e.g. .\build.ps1 or .\build.ps1 FF7RebirthNpcMotion frame_limit_test.
# Options must be passed by name (-Config Debug, -Log build\compile.log): every positional argument is a target.
# -Log <file>: redirect compiler output to <file>, printing only error lines and "build ok" / "BUILD FAILED".
[CmdletBinding(PositionalBinding = $false)]
param([Parameter(Position = 0, ValueFromRemainingArguments = $true)][string[]]$Target = @(),
      [ValidateSet('Release', 'Debug', 'RelWithDebInfo', 'MinSizeRel')][string]$Config = 'Release',
      [string]$Log = '')
$ErrorActionPreference = 'Stop'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with the C++ x64 toolset was not found.' }

$env:PATH = "$(Split-Path $vswhere);$env:PATH"
$devShell = Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll'
Import-Module $devShell
Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null

Push-Location $PSScriptRoot
try {
  if ($Log) {
    $logDir = Split-Path -Parent $Log
    if ($logDir -and -not (Test-Path $logDir)) { New-Item -ItemType Directory -Path $logDir -Force | Out-Null }
    $failed = $false
    cmake -S . -B build -G Ninja "-DCMAKE_BUILD_TYPE=$Config" *> $Log
    if ($LASTEXITCODE) { $failed = $true } else {
      if ($Target) { cmake --build build --target @Target *>> $Log } else { cmake --build build *>> $Log }
      if ($LASTEXITCODE) { $failed = $true }
    }
    Select-String -Path $Log -Pattern ' error |error:|FAILED:|fatal error' |
      Select-Object -First 20 | ForEach-Object { $_.Line.Substring(0, [Math]::Min(300, $_.Line.Length)) }
    if ($failed) { 'BUILD FAILED (the log: ' + $Log + ')'; exit 1 }
    'build ok'
    return
  }
  cmake -S . -B build -G Ninja "-DCMAKE_BUILD_TYPE=$Config"
  if ($LASTEXITCODE) { throw 'CMake configure failed.' }
  if ($Target) { cmake --build build --target @Target } else { cmake --build build }
  if ($LASTEXITCODE) { throw 'Build failed.' }
  Get-ChildItem build\*\*.addon64
} finally {
  Pop-Location
}
