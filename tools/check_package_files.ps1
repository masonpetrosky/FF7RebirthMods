# Verify the final ZIP's exact inventory, including case and duplicates, before publishing its filename.
param(
  [Parameter(Mandatory)][IO.Compression.ZipArchive]$Zip,
  [Parameter(Mandatory)][hashtable]$Hashes
)
$ErrorActionPreference = 'Stop'
$remaining = [Collections.Generic.HashSet[string]]::new([string[]]$Hashes.Keys, [StringComparer]::Ordinal)
foreach ($entry in $Zip.Entries) {
  $name = $entry.FullName
  if (-not $remaining.Remove($name)) { throw "Unexpected or duplicate ZIP entry $name" }
  if (-not $entry.Length) { throw "Empty ZIP entry $name" }
  # Generated Combined settings and optional caller digests have separate semantic checks.
  # All packages ship the same pinned x64 compiler.
  $expected = if ($name -clike '*/dxcompiler.dll') { '518CCA724267F5D89E1AB5610B70CDCB29311ED65BB9F20CE956F451E7245238' } else { $Hashes[$name] }
  if (-not $expected) { continue }
  $stream = $entry.Open()
  try {
    if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -ne $expected) {
      throw "Unexpected SHA-256 for ZIP entry $name"
    }
  } finally { $stream.Dispose() }
}
if ($remaining.Count) { throw "Missing ZIP entries $($remaining -join ', ')" }
