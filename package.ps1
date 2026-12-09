# Builds the add-ons and assembles one mod's release zip in dist\, e.g. .\package.ps1 NpcMotion. .\package.ps1 Combined
# makes FF7RebirthMods-v<version>.zip, the combined add-on (docs/one-addon.md, step 4), whose FF7RebirthMods.ini is
# every part's shipped ini, each section with Load=1 added (Load=0 for a part not released yet: Ray Tracing).
# The version defaults to the one in <Mod>\CMakeLists.txt.
param(
  [Parameter(Mandatory)][ValidateSet('Anisotropic', 'FrameLimit', 'NpcMotion', 'StreamingFix', 'VegetationAndHairFix', 'Combined')]
  [string]$Mod,
  [string]$Version = '')
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

$combined = $Mod -eq 'Combined'
$name = if ($combined) { 'FF7RebirthMods' } else { "FF7Rebirth$Mod" }
if (-not $Version) {
  $Version = (Select-String -Path "$Mod\CMakeLists.txt" -Pattern 'project\(\S+ VERSION ([0-9.]+)').Matches[0].Groups[1].Value
}
# Add-ons that read shader reflection or compile shaders at run time ship dxcompiler.dll; the ones built with
# common/dxc.cpp also carry DxilHash from the DirectX Shader Compiler's sources.
$shipsDxc = $Mod -in 'NpcMotion', 'VegetationAndHairFix', 'Combined'

& "$PSScriptRoot\build.ps1" -Target $name | Out-Null

if ($shipsDxc) {
  # The pinned DirectX Shader Compiler release; only dxcompiler.dll and its licences are shipped.
  & "$PSScriptRoot\tools\fetch_dxc.ps1" | Out-Null
  $dxcDir = Join-Path $PSScriptRoot 'third_party\dxc\release'
}

$stage = Join-Path $PSScriptRoot "build\stage\$Mod"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
$licenses = "$stage\$name\licenses"
New-Item -ItemType Directory -Force $licenses | Out-Null
Copy-Item "build\$Mod\$name.addon64" $stage
if ($combined) {
  # FF7RebirthMods.ini: its own section, then each part's shipped ini as it is, with Load=1 after the section's name.
  $text = @(
    '; FF7 Rebirth Mods (FF7RebirthMods.addon64): our FINAL FANTASY VII REBIRTH add-ons as one. Each part has its own'
    '; section below, with the keys of its separate add-on''s ini. Load=0 in a part''s section leaves the part out from'
    '; the next start. At its first start the add-on takes over the settings in the separate add-ons'' inis next to it'
    '; (FF7RebirthNpcMotion.ini and the others) and writes ImportedOldInis=1 here, so that happens once.'
    '[FF7RebirthMods]'
    '')
  $parts = [ordered]@{
    Anisotropic = 'Anisotropic\config\FF7RebirthAnisotropic.ini'
    FrameLimit = 'FrameLimit\config\FF7RebirthFrameLimit.ini'
    NpcMotion = 'NpcMotion\config\FF7RebirthNpcMotion.ini'
    RayTracing = 'RayTracing\FF7RebirthRayTracing.ini'
    StreamingFix = 'StreamingFix\config\FF7RebirthStreamingFix.ini'
    VegetationAndHairFix = 'VegetationAndHairFix\config\FF7RebirthVegetationAndHairFix.ini'
  }
  # Parts in the add-on but off in the shipped ini (Load=0), and why: Ray Tracing until it is released
  # (docs/one-addon.md). Its section must be there: a part with no Load key is loaded.
  $off = @{
    RayTracing = 'Ray Tracing is not released yet: a work in progress, left out (Load=0). Load=1 loads it from the next start, for testing only.'
  }
  foreach ($part in $parts.Keys) {
    $lines = [IO.File]::ReadAllLines((Join-Path $PSScriptRoot $parts[$part]))
    if ($lines[0] -notmatch '^\[.+\]$') { throw "$($parts[$part]) does not start with its section." }
    $text += $lines[0]
    if ($off.Contains($part)) {
      $text += "; $($off[$part])"
      $text += 'Load=0'
    } else {
      $text += '; 1 = this part is loaded, 0 = left out (from the next start).'
      $text += 'Load=1'
    }
    $text += $lines[1..($lines.Count - 1)]
    $text += ''
  }
  [IO.File]::WriteAllText("$stage\$name.ini", ($text -join "`r`n"), [Text.Encoding]::ASCII)
} else {
  Copy-Item "$Mod\config\$name.ini" $stage
}
if ($shipsDxc) {
  Copy-Item "$dxcDir\bin\x64\dxcompiler.dll" "$stage\$name\"
  Copy-Item "$dxcDir\LICENSE-LLVM.txt" "$licenses\dxcompiler-LICENSE-LLVM.txt"
  Copy-Item "$dxcDir\LICENCE-MIT.txt" "$licenses\dxcompiler-LICENSE-MIT.txt"
  Copy-Item third_party\dxc\LICENSE.TXT "$licenses\dxc-LICENSE.txt"
}
Copy-Item LICENSE "$licenses\LICENSE.txt"
Copy-Item "$Mod\THIRD_PARTY_NOTICES.md" $licenses
Copy-Item third_party\reshade\LICENSE.md "$licenses\reshade-LICENSE.md"
Copy-Item third_party\imgui\LICENSE.txt "$licenses\imgui-LICENSE.txt"
if ($Mod -in 'NpcMotion', 'Combined') {
  # NPC Motion's Ray Reconstruction is built with NVIDIA's DLSS SDK headers (tools\fetch_dlss_sdk.ps1): the portions
  # compiled in stay under NVIDIA's license, which goes with them.
  if (-not (Test-Path third_party\dlss\LICENSE.txt)) { throw 'third_party\dlss\LICENSE.txt is missing: run tools\fetch_dlss_sdk.ps1' }
  Copy-Item third_party\dlss\LICENSE.txt "$licenses\dlss-sdk-LICENSE.txt"
}

New-Item -ItemType Directory -Force dist | Out-Null
$zip = Join-Path $PSScriptRoot "dist\$name-v$Version.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path "$stage\*" -DestinationPath $zip
Get-Item $zip
