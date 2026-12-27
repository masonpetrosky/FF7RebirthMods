# Installs the Combined add-on (FF7RebirthMods.addon64) into the game's Win64 folder with automatic backup and logging.
# Never overwrites a running game unless -StopGame is passed; never touches FF7RebirthMods.ini.
# -Lighting takes the build with the Ray Tracing part (FF7RebirthModsLighting); without it, the release's five parts.
# Examples:
#   .\tools\install.ps1 -Build -Tag veg-fix     # build FF7RebirthMods, back up current DLL, and install
#   .\tools\install.ps1 -Build -Lighting -Tag rt-fix  # the same with the lighting
#   .\tools\install.ps1 -StopGame               # stop ff7rebirth_.exe first, back up, and install
#   .\tools\install.ps1 -WhatIf                 # dry-run without touching the game folder
[CmdletBinding(SupportsShouldProcess)]
param(
  [switch]$Build,
  [switch]$Lighting,
  [ValidateSet('Release', 'Debug', 'RelWithDebInfo', 'MinSizeRel')][string]$Config = 'Release',
  [string]$Tag = '',
  [switch]$StopGame,
  [switch]$WithDxc,
  [string]$GameDir = 'C:\Program Files (x86)\Steam\steamapps\common\FINAL FANTASY VII REBIRTH\End\Binaries\Win64',
  [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$TestedAddonSha256
)
$ErrorActionPreference = 'Stop'

# A command after a pipe that stops early (Select-Object -First, Select-String -Quiet) ends this script where it
# stands: the build's lines fill its quota and the copy never runs, with nothing said (2026-12-08). Refused outright;
# a file takes the output instead.
if ($MyInvocation.PipelinePosition -lt $MyInvocation.PipelineLength) {
  throw 'install.ps1 must not be piped into another command (one that stops early would end the install halfway). Redirect instead: .\tools\install.ps1 ... *> build\install.log, then read the file''s tail.'
}

$repoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $repoRoot
try {
  $target = if ($Lighting) { 'FF7RebirthModsLighting' } else { 'FF7RebirthMods' }
  $folder = if ($Lighting) { 'CombinedLighting' } else { 'Combined' }
  if ($Build) {
    & "$repoRoot\build.ps1" -Config $Config $target
    if ($LASTEXITCODE -ne 0) { throw 'Build failed.' }
  }

  $srcDll = Join-Path $repoRoot "build\$folder\FF7RebirthMods.addon64"
  if (-not (Test-Path $srcDll)) {
    throw "Built add-on not found: $srcDll (run .\build.ps1 $target or pass -Build)"
  }
  $sourceHash = (Get-FileHash -LiteralPath $srcDll -Algorithm SHA256).Hash
  if ($TestedAddonSha256 -and $sourceHash -ne $TestedAddonSha256) {
    throw 'The built FF7RebirthMods.addon64 differs from the measured build.'
  }
  if (-not (Test-Path $GameDir)) {
    throw "Game Win64 directory not found: $GameDir"
  }
  $loader = Join-Path $GameDir 'dxgi.dll'
  $runtime = (Get-Item -LiteralPath $loader -ErrorAction SilentlyContinue).VersionInfo
  if ($runtime.ProductName -ne 'ReShade' -or $runtime.FileVersionRaw -lt [version]'6.9.1.0') {
    throw "Install ReShade 6.9.1 or newer with full add-on support as $loader before deploying."
  }

  $gameProcs = @(Get-Process -Name 'ff7rebirth_' -ErrorAction SilentlyContinue)
  if ($gameProcs.Count -gt 0) {
    if (-not $StopGame) {
      throw 'ff7rebirth_.exe is running (game locks loaded add-ons). Close it first or pass -StopGame.'
    }
    if ($PSCmdlet.ShouldProcess('ff7rebirth_.exe', 'Stop game process')) {
      $gameProcs | Stop-Process -Force
      $deadline = (Get-Date).AddSeconds(15)
      while ((Get-Process -Name 'ff7rebirth_' -ErrorAction SilentlyContinue) -and (Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 250
      }
      if (Get-Process -Name 'ff7rebirth_' -ErrorAction SilentlyContinue) {
        throw 'ff7rebirth_.exe did not exit within 15 seconds.'
      }
    }
  }

  $gitSha = (& git rev-parse --short HEAD 2>$null)
  if (-not $gitSha) { $gitSha = 'unknown' }
  $dirty = if (& git status --porcelain 2>$null) { '+' } else { '' }
  $stamp = Get-Date -Format 'yyyy-MM-dd-HHmmss'
  $safeTag = if ($Tag) { ($Tag -replace '[^A-Za-z0-9._-]', '-') } else { $gitSha }

  $backupRoot = [IO.Path]::GetFullPath((Join-Path $repoRoot '..\..\Backups\FF7Rebirth'))
  $backupDir = Join-Path $backupRoot "$stamp-before-$safeTag"
  $dstDll = Join-Path $GameDir 'FF7RebirthMods.addon64'
  $dstDxc = Join-Path $GameDir 'FF7RebirthMods\dxcompiler.dll'
  $srcDxc = Join-Path $repoRoot 'third_party\dxc\release\bin\x64\dxcompiler.dll'

  if ($WithDxc -and -not (Test-Path $srcDxc)) {
    throw "DXC not found: $srcDxc (run .\tools\fetch_dxc.ps1 first)"
  }

  if (Test-Path $dstDll) {
    if ($PSCmdlet.ShouldProcess($backupDir, "Back up existing FF7RebirthMods.addon64")) {
      New-Item -ItemType Directory -Force -Path $backupDir | Out-Null
      Copy-Item $dstDll (Join-Path $backupDir 'FF7RebirthMods.addon64')
      if ($WithDxc -and (Test-Path $dstDxc)) {
        Copy-Item $dstDxc (Join-Path $backupDir 'dxcompiler.dll')
      }
    }
  }

  if ($PSCmdlet.ShouldProcess($dstDll, "Install FF7RebirthMods.addon64 ($sourceHash)")) {
    Copy-Item $srcDll $dstDll -Force
    if ((Get-FileHash -LiteralPath $dstDll -Algorithm SHA256).Hash -ne $sourceHash) {
      throw 'Installed FF7RebirthMods.addon64 differs from the selected build. Check the backup before starting the game.'
    }
    if ($WithDxc) {
      New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstDxc) | Out-Null
      Copy-Item $srcDxc $dstDxc -Force
    }
    New-Item -ItemType Directory -Force -Path $backupRoot | Out-Null
    $size = (Get-Item $dstDll).Length
    # The checkout may have moved since the build, for example when committing measurements.
    $logLine = "{0}`t{1}{2}`t{3} bytes`tsha256={4}`tbackup={5}`t{6}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $gitSha, $dirty, $size, $sourceHash, $backupDir, $target
    Add-Content -Path (Join-Path $backupRoot 'install-log.txt') -Value $logLine -Encoding UTF8
    Write-Host "Installed $target as $dstDll ($size bytes, SHA-256 $sourceHash, checkout $gitSha$dirty)" -ForegroundColor Green
    Write-Host "Backup: $backupDir"
  }
} finally {
  Pop-Location
}
