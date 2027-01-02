# Exercise the validator on real compressed streams without building a mod.
$ErrorActionPreference = 'Stop'
function Test-ZipInventory([string[]]$Names, [string]$ExpectedFailure) {
  $buffer = [IO.MemoryStream]::new()
  try {
    $zip = [IO.Compression.ZipArchive]::new($buffer, 'Create', $true)
    try {
      foreach ($name in $Names) {
        $entry = $zip.CreateEntry($name).Open()
        try { if ($name -ne 'empty') { $entry.WriteByte(97) } } finally { $entry.Dispose() }
      }
    } finally { $zip.Dispose() }
    $zip = [IO.Compression.ZipArchive]::new($buffer, 'Read')
    try {
      $hashes = @{ file = 'CA978112CA1BBDCAFAC231B39A23DC4DA786EFF8147C4E72B9807785AFEE48BB' }
      if ($Names -contains 'mod/dxcompiler.dll') { $hashes['mod/dxcompiler.dll'] = $null }
      elseif ($ExpectedFailure -eq 'Unexpected SHA') { $hashes.file = '0' * 64 }
      if ($ExpectedFailure -eq 'Empty') { $hashes.empty = $null }
      & "$PSScriptRoot/../check_package_files.ps1" -Zip $zip -Hashes $hashes
    } catch {
      if ($ExpectedFailure -and $_.Exception.Message.StartsWith($ExpectedFailure)) { return }
      throw
    } finally { $zip.Dispose() }
    if ($ExpectedFailure) { throw "Accepted invalid ZIP ($ExpectedFailure)" }
  } finally { $buffer.Dispose() }
}
Test-ZipInventory @('file') ''
Test-ZipInventory @() 'Missing'
Test-ZipInventory @('File') 'Unexpected or duplicate'
Test-ZipInventory @('file','file') 'Unexpected or duplicate'
Test-ZipInventory @('file','extra') 'Unexpected or duplicate'
Test-ZipInventory @('file','empty') 'Empty'
Test-ZipInventory @('file') 'Unexpected SHA'
Test-ZipInventory @('file','mod/dxcompiler.dll') 'Unexpected SHA'

# A correct filename with the other dependency's nonempty notice must fail.
$notices = & "$PSScriptRoot/../package_notice_hashes.ps1" -Name Combined -Mod Combined -Dlss -Dxc
if ($notices.Count -ne 8) { throw 'Missing Combined notice digests' }
$buffer = [IO.MemoryStream]::new()
try {
  $zip = [IO.Compression.ZipArchive]::new($buffer, 'Create', $true)
  try {
    foreach ($pair in @(@('reshade-LICENSE.md','imgui/LICENSE.txt'), @('imgui-LICENSE.txt','reshade/LICENSE.md'))) {
      $entry = $zip.CreateEntry("Combined/licenses/$($pair[0])").Open()
      try {
        $bytes = [IO.File]::ReadAllBytes("$PSScriptRoot/../../third_party/$($pair[1])")
        $entry.Write($bytes, 0, $bytes.Length)
      } finally { $entry.Dispose() }
    }
  } finally { $zip.Dispose() }
  $zip = [IO.Compression.ZipArchive]::new($buffer, 'Read')
  try {
    & "$PSScriptRoot/../check_package_files.ps1" -Zip $zip -Hashes $notices
    throw 'Accepted swapped notices'
  } catch {
    if ($_.Exception.Message -notlike 'Unexpected SHA-256 for ZIP entry Combined/licenses/*') { throw }
  } finally { $zip.Dispose() }
} finally { $buffer.Dispose() }

$resolve = "$PSScriptRoot/../package_parts.ps1"
foreach ($invalid in 'RayTracing','../NpcMotion','Combined','*') {
  try { & $resolve -Mod $invalid -Standalone } catch {
    if ($_.Exception.Message -like 'Unknown or unavailable package*') { continue }
    throw
  }
  throw "Unexpected standalone package $invalid"
}
$regular = @(& $resolve -Mod Combined)
$lighting = @(& $resolve -Mod Combined -Lighting)
if ($regular.Name -contains 'RayTracing' -or $lighting.Name -notcontains 'RayTracing' -or
    ($regular | Where-Object Dxc -eq '1').Name -join ',' -ne 'NpcMotion,VegetationAndHairFix' -or
    ($regular | Where-Object Dlss -eq '1').Name -join ',' -ne 'NpcMotion') { throw 'Unexpected package inputs.' }

# A profile with the right hotkeys and mode can still contain settings left behind by a test session.
$check = "$PSScriptRoot/../check_combined_defaults.ps1"
$settings = @{ FF7RebirthMods = @{ ImportedOldInis = '1' } }
foreach ($part in $lighting) {
  $header, $body = Get-Content -LiteralPath "$PSScriptRoot/../../$($part.Ini)"
  $values = ConvertFrom-StringData (($body | Where-Object { $_ -match '^\s*\w+\s*=' }) -join [Environment]::NewLine)
  $values.Add('Load', '1')
  if ($part.Name -eq 'VegetationAndHairFix') { $values.Add('ImportedOldSettings', '1') }
  $settings.Add($header.Trim('[]'), $values)
}
& $check -Settings $settings -Lighting
function Test-ChangedProfile([string]$Section, [string]$Key, [string]$Value, [switch]$Missing) {
  $values = $settings[$Section]
  $had = $values.ContainsKey($Key)
  $old = $values[$Key]
  if ($Missing) { $values.Remove($Key) } else { $values[$Key] = $Value }
  try {
    & $check -Settings $settings -Lighting
    throw "Accepted a contaminated profile at $Section/$Key."
  } catch {
    if ($_.Exception.Message -notlike "Unexpected *$Section/$Key.") { throw }
  } finally {
    if ($had) { $values[$Key] = $old } else { $values.Remove($Key) }
  }
}
Test-ChangedProfile FF7RebirthRayTracing DumpFolder captures
Test-ChangedProfile VegetationAndHairFix SoftEdgesShader test.dxil
Test-ChangedProfile FF7RebirthRayTracing LogSeconds 1
Test-ChangedProfile FF7RebirthRayTracing SkipGamePasses -Missing
Test-ChangedProfile VegetationAndHairFix Threshold 0.50
$settings.Remove('FF7RebirthRayTracing')
& $check -Settings $settings

# Invalid tags must fail before starting a build or changing dist.
foreach ($tag in '9999.1.0', '9999.1.0-rc1') {
  Push-Location
  try {
    & "$PSScriptRoot/../../package.ps1" -Mod Combined -ReleaseTag -Version $tag -TestedAddonSha256 ('0' * 64)
    throw 'Unexpected release tag accepted.'
  } catch {
    if ($_.Exception.Message -notlike 'Release tag version * disagrees with Combined project version *') { throw }
  } finally { Pop-Location }
}
# The lighting series shares a file name with Combined. Only its tag selects the lighting ZIP.
$prepare = "$PSScriptRoot/../lighting_release.ps1"
$series = (Get-Content -LiteralPath "$PSScriptRoot/../../Combined/lighting-version.txt" -Raw).Trim()
foreach ($version in $series, "$series-rc.12") {
  $plan = & $prepare -Plan -Tag "CombinedLighting-v$version"
  if ($plan.Version -cne $version -or $plan.Binary -cne 'build/CombinedLighting/FF7RebirthMods.addon64' -or
      $plan.Guide -cne 'RayTracing/docs/setup.txt' -or $plan.Archive -cne "dist/FF7RebirthModsLighting-v$version.zip" -or
      $plan.Notes -cne "dist/FF7RebirthModsLighting-v$version.md") { throw 'Wrong lighting release inputs.' }
}
foreach ($tag in "Combined-v$series", "RayTracing-v$series", 'CombinedLighting-v9999.0.0',
    "CombinedLighting-v$series-exp1", "CombinedLighting-v$series-rc.0", "CombinedLighting-v$series/extra",
    "combinedlighting-v$series", ("CombinedLighting-v$series" + [char]10)) {
  try {
    & $prepare -Tag $tag -Plan
    throw 'Unexpected lighting tag accepted.'
  } catch {
    if ($_.Exception.Message -notlike 'Expected CombinedLighting-v*') { throw }
  }
}
Write-Host 'ZIP validation and package selection tests passed'
