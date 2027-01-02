# Check every active setting against the source profiles, including those without a pinned value.
# The Combined-only keys are injected by package.ps1 and have no standalone source line.
param([Parameter(Mandatory)][hashtable]$Settings, [switch]$Lighting)
$ErrorActionPreference = 'Stop'
$expected = @{ FF7RebirthMods = @{ ImportedOldInis = '1' } }
foreach ($part in (& "$PSScriptRoot/package_parts.ps1" -Mod Combined -Lighting:$Lighting)) {
  $lines = [IO.File]::ReadAllLines("$PSScriptRoot/../$($part.Ini)")
  if ($lines[0] -notmatch '^\[(\w+)\]$') { throw "Invalid profile header in $($part.Ini)." }
  $section = $Matches[1]
  $values = @{ Load = '1' }
  if ($part.Name -eq 'VegetationAndHairFix') { $values.Add('ImportedOldSettings', '1') }
  for ($i = 1; $i -lt $lines.Length; ++$i) {
    $line = $lines[$i].Trim()
    if (-not $line -or $line.StartsWith(';')) { continue }
    if ($line -notmatch '^(\w+)\s*=\s*(.*?)\s*$') { throw "Invalid entry in $($part.Ini) on line $($i + 1)." }
    $values.Add($Matches[1], $Matches[2])
  }
  $expected.Add($section, $values)
}

foreach ($section in $expected.Keys) {
  if (-not $Settings.ContainsKey($section)) { throw "Missing section $section." }
  foreach ($key in $expected[$section].Keys) {
    if (-not $Settings[$section].ContainsKey($key) -or $Settings[$section][$key] -cne $expected[$section][$key]) {
      throw "Unexpected default for $section/$key."
    }
  }
  foreach ($key in $Settings[$section].Keys) {
    if (-not $expected[$section].ContainsKey($key)) { throw "Unexpected setting $section/$key." }
  }
}
foreach ($section in $Settings.Keys) {
  if (-not $expected.ContainsKey($section)) { throw "Unexpected section $section." }
}
