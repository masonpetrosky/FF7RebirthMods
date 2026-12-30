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
      if ($ExpectedFailure -eq 'Unexpected SHA') { $hashes.file = '0' * 64 }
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
Write-Host 'ZIP validation tests passed'
