# Builds the add-on and tests with the newest installed Visual Studio (x64, Release) into build\
# (build\FF7RebirthRayTracing.addon64).
# -Log <file>: the compiler's output into that file instead, and on the console only its error lines and one last
# line, "build ok" or "BUILD FAILED" (a build hidden behind a redirect and a catch failed unseen twice in December).
# -Target <name>...: build only specific CMake target(s), e.g. .\build.ps1 -Target direct_light_test -Log build\compile.log.
param([ValidateSet('Release', 'Debug', 'RelWithDebInfo', 'MinSizeRel')][string]$Config = 'Release',
      [string]$Log = '',
      [string[]]$Target = @())
$ErrorActionPreference = 'Stop'

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio with the C++ x64 toolset was not found.' }

$env:PATH = "$(Split-Path $vswhere);$env:PATH"
Import-Module (Join-Path $vs 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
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
  Get-ChildItem build\*.addon64 -ErrorAction SilentlyContinue
} finally {
  Pop-Location
}
