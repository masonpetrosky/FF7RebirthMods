# Builds the add-ons and assembles one mod's release zip in dist\, e.g. .\package.ps1 NpcMotion. .\package.ps1 Combined
# makes FF7RebirthMods-v<version>.zip, the combined add-on (docs/one-addon.md, step 4), whose FF7RebirthMods.ini is
# its five parts' shipped inis, all loaded, with automatic migration of old experimental settings disabled.
# Combined -Lighting -Version 0.1.0-local packages all six as FF7RebirthModsLighting-v0.1.0-local.zip.
# Explicit local versions are allowed. Release tags must match CMake and the staged binary.
# For a measured build supply -TestedAddonSha256 with the digest recorded before the tests. This packages
# the same binary even when documentation changed since the tests. Normal builds still compile from source.
param(
  [Parameter(Mandatory)][string]$Mod,
  [string]$Version = '',
  [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$TestedAddonSha256,
  [switch]$Lighting,
  [switch]$ReleaseTag)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot

if ($ReleaseTag -and ($Lighting -or -not $Version)) {
  throw 'Release tags require a version and a regular package.'
}
$combined = $Mod -eq 'Combined'
if ($Lighting -and (-not $combined -or -not $Version)) {
  throw 'Use Combined -Lighting with a separate lighting version, e.g. -Version 0.1.0-local.'
}
$parts = @(& "$PSScriptRoot/tools/package_parts.ps1" -Mod $Mod -Lighting:$Lighting)
$Mod = if ($combined) { 'Combined' } else { $parts[0].Name }
$name = if ($combined) { 'FF7RebirthMods' } else { "FF7Rebirth$Mod" }
$target = if ($Lighting) { 'FF7RebirthModsLighting' } else { $name }
$buildDir = if ($Lighting) { 'CombinedLighting' } else { $Mod }
$projectVersion = (Select-String -Path "$Mod\CMakeLists.txt" -Pattern 'project\(\S+ VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$checkEmbedded = $ReleaseTag -or -not $Version
if (-not $Version) { $Version = $projectVersion }
if ($Version -notmatch '^[0-9]+(?:\.[0-9]+){1,3}(?:-[a-z0-9.-]+)?$') { throw 'Invalid release version.' }
# A prerelease suffix labels the ZIP. Windows embeds the numeric version only.
if ($ReleaseTag -and $Version.Split('-')[0] -cne $projectVersion) {
  throw "Release tag version $Version disagrees with $Mod project version $projectVersion."
}
# Add-ons that read shader reflection or compile shaders at run time ship dxcompiler.dll; the ones built with
# common/dxc.cpp also carry DxilHash from the DirectX Shader Compiler's sources.
$shipsDxc = $parts.Dxc -contains '1'
$shipsDlss = $parts.Dlss -contains '1'

$binary = "build\$buildDir\$name.addon64"
if (-not $TestedAddonSha256) {
  & "$PSScriptRoot\build.ps1" -Target $target | Out-Null
  $TestedAddonSha256 = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash
} elseif ((Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash -ne $TestedAddonSha256) {
  throw "The built $name.addon64 differs from the measured build."
}

if ($shipsDxc) {
  # The pinned DirectX Shader Compiler release; only dxcompiler.dll and its licences are shipped.
  & "$PSScriptRoot\tools\fetch_dxc.ps1" | Out-Null
  $dxcDir = Join-Path $PSScriptRoot 'third_party\dxc\release'
}

$stageRoot = Join-Path $PSScriptRoot 'build\stage'
$dist = Join-Path $PSScriptRoot 'dist'
foreach ($dir in @((Join-Path $PSScriptRoot 'build'), $stageRoot, $dist)) {
  New-Item -ItemType Directory -Force -Path $dir | Out-Null
  if ((Get-Item -LiteralPath $dir).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Check path $dir" }
}
$token = [guid]::NewGuid().ToString('N')
$stage = Join-Path $stageRoot $token
$pending = Join-Path $dist "$token.zip"
New-Item -ItemType Directory -Path $stage | Out-Null
try {
  $licenses = "$stage\$name\licenses"
  New-Item -ItemType Directory -Force $licenses | Out-Null
  Copy-Item -LiteralPath $binary -Destination $stage
  if ((Get-FileHash -LiteralPath "$stage\$name.addon64" -Algorithm SHA256).Hash -ne $TestedAddonSha256) {
    throw "The staged $name.addon64 differs from the selected build."
  }
  if ($checkEmbedded) {
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo((Get-Item -LiteralPath "$stage\$name.addon64").FullName)
    if ($info.FileVersion -cne $projectVersion -or $info.ProductVersion -cne $projectVersion) {
      throw "$name.addon64 must embed $projectVersion. Found file $($info.FileVersion), product $($info.ProductVersion)."
    }
  }
  if ($combined) {
    # FF7RebirthMods.ini: its own section, then each part's shipped ini as it is, with Load=1 after the section's name.
    $text = @(
      '; FF7 Rebirth Mods. Set Load=0 in a section to leave that part out at the next start.'
      '; This profile ignores old standalone settings. Copy any personal choices here manually.'
      '[FF7RebirthMods]'
      'ImportedOldInis=1'
      '')
    foreach ($part in $parts) {
      $lines = [IO.File]::ReadAllLines((Join-Path $PSScriptRoot $part.Ini))
      if ($lines[0] -notmatch '^\[.+\]$') { throw "$($part.Ini) does not start with its section." }
      $text += $lines[0]
      $text += 'Load=1'
      if ($part.Name -eq 'VegetationAndHairFix') { $text += 'ImportedOldSettings=1' }
      $text += $lines[1..($lines.Count - 1)]
      $text += ''
    }
    $guide = if ($Lighting) { 'RayTracing\docs\setup.txt' } else { 'Combined\INSTALL.txt' }
    Copy-Item -LiteralPath $guide -Destination "$stage\$name\INSTALL.txt"
    [IO.File]::WriteAllText("$stage\$name.ini", ($text -join "`r`n"), [Text.Encoding]::ASCII)
  } else {
    Copy-Item -LiteralPath $parts[0].Ini -Destination $stage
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
  if ($shipsDlss) {
    # NPC Motion's Ray Reconstruction is built with NVIDIA's DLSS SDK headers (tools\fetch_dlss_sdk.ps1): the portions
    # compiled in stay under NVIDIA's license, which goes with them.
    if (-not (Test-Path third_party\dlss\LICENSE.txt)) { throw 'third_party\dlss\LICENSE.txt is missing: run tools\fetch_dlss_sdk.ps1' }
    Copy-Item third_party\dlss\LICENSE.txt "$licenses\dlss-sdk-LICENSE.txt"
  }

  $zip = Join-Path $dist "$target-v$Version.zip"
  [IO.Compression.ZipFile]::CreateFromDirectory($stage, $pending)
  if ($combined) {
    $guideHash = (Get-FileHash -LiteralPath $guide -Algorithm SHA256).Hash
    & "$PSScriptRoot\tools\check_combined_package.ps1" -Archive $pending -AddonSha256 $TestedAddonSha256 -GuideSha256 $guideHash -Lighting:$Lighting
  } else {
    & "$PSScriptRoot/tools/check_standalone_package.ps1" -Archive $pending -Mod $Mod -AddonSha256 $TestedAddonSha256
  }
  [IO.File]::Move($pending, $zip, $true)
  Get-Item -LiteralPath $zip
} finally {
  if (Test-Path -LiteralPath $pending -PathType Leaf) { Remove-Item -LiteralPath $pending -Force }
  $actual = (Resolve-Path -LiteralPath $stage).Path
  if ($actual -ne $stage -or (Split-Path $actual -Parent) -ne $stageRoot -or
      (Split-Path $actual -Leaf) -ne $token -or
      ((Get-Item -LiteralPath $actual).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw 'Unexpected staging directory. Inspect before cleanup.'
  }
  Remove-Item -LiteralPath $actual -Recurse -Force
}
