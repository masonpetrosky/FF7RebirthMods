# Resolve package inputs before using a requested name in a path.
param([Parameter(Mandatory)][string]$Mod, [switch]$Lighting, [switch]$Standalone)
$ErrorActionPreference = 'Stop'
$combined = $Mod -eq 'Combined' -and -not $Standalone
if ($Lighting -and -not $combined) { throw 'Lighting requires Combined.' }
$seen = @{}
$selected = foreach ($row in (Import-Csv -LiteralPath "$PSScriptRoot/../Combined/parts.csv")) {
  $name = $row.Name
  if ($name -cnotmatch '\A[A-Za-z0-9]+\z' -or $name -eq 'Combined' -or $seen.ContainsKey($name) -or
      $row.Profile -cnotin 'release','lighting' -or $row.Dxc -notin '0','1' -or $row.Dlss -notin '0','1' -or
      $row.Ini -cnotin "$name/config/FF7Rebirth$name.ini","$name/FF7Rebirth$name.ini") {
    throw "Invalid package metadata for $name."
  }
  $seen[$name] = $true
  if (($combined -or $name -eq $Mod) -and ($Lighting -or $row.Profile -eq 'release')) { $row }
}
if (-not $selected) { throw "Unknown or unavailable package '$Mod'." }
$selected
