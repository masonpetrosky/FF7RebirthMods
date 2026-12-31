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
Write-Host 'ZIP validation and package selection tests passed'
