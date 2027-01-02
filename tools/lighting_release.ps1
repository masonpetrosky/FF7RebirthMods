# Prepare the six-part ZIP and matching notes offline. This path has no publisher.
# A public lighting tag has its own version. Both add-ons retain Combined's Windows version.
[CmdletBinding(DefaultParameterSetName='Package')]
param(
  [Parameter(Mandatory)][string]$Tag,
  [Parameter(Mandatory,ParameterSetName='Plan')][switch]$Plan,
  [Parameter(Mandatory,ParameterSetName='Package')][ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$TestedAddonSha256
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$series = [IO.File]::ReadAllText("$root/Combined/lighting-version.txt").Trim()
if ($series -cnotmatch '\A(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\z') {
  throw 'Invalid lighting release version.'
}
if ($Tag -cnotmatch ('\ACombinedLighting-v(' + [regex]::Escape($series) + '(?:-rc\.[1-9][0-9]*)?)\z')) {
  throw "Expected CombinedLighting-v$series or its numbered release candidate."
}
$version = $Matches[1]
$spec = [pscustomobject]@{
  Version = $version
  Binary = 'build/CombinedLighting/FF7RebirthMods.addon64'
  Archive = "dist/FF7RebirthModsLighting-v$version.zip"
  Guide = 'RayTracing/docs/setup.txt'
  Notes = "dist/FF7RebirthModsLighting-v$version.md"
}
if ($Plan) { return $spec }

$dll = Join-Path $root $spec.Binary
$info = [Diagnostics.FileVersionInfo]::GetVersionInfo($dll)
$project = Select-String -LiteralPath "$root/Combined/CMakeLists.txt" -Pattern 'project\(FF7RebirthModsCombined VERSION ([0-9.]+) '
$shared = $project.Matches[0].Groups[1].Value
if (!$shared -or $info.FileVersion -cne $shared -or $info.ProductVersion -cne $shared) {
  throw "The six-part binary must embed Combined's shared Windows version $shared."
}
$guideHash = (Get-FileHash -LiteralPath (Join-Path $root $spec.Guide) -Algorithm SHA256).Hash
Push-Location -LiteralPath $root
try {
  & "$root/package.ps1" Combined -Lighting -Version $version -TestedAddonSha256 $TestedAddonSha256 | Out-Null
  & "$PSScriptRoot/check_combined_package.ps1" -Lighting -Archive $spec.Archive -AddonSha256 $TestedAddonSha256 -GuideSha256 $guideHash
  & python "$PSScriptRoot/tests/test_load_trace.py" --lighting-archive $spec.Archive | Out-Host
  if ($LASTEXITCODE -ne 0) { throw 'The extracted lighting profile failed its load and restart tests.' }
  $digest = (Get-FileHash -LiteralPath $spec.Archive -Algorithm SHA256).Hash
  # Use the guide in this exact archive. The five-part notes and the old experiment are separate.
  $zip = [IO.Compression.ZipFile]::OpenRead((Join-Path $root $spec.Archive))
  try {
    $reader = [IO.StreamReader]::new($zip.GetEntry('FF7RebirthMods/INSTALL.txt').Open())
    try { $guide = $reader.ReadToEnd().TrimEnd() } finally { $reader.Dispose() }
  } finally { $zip.Dispose() }
  $lines = @(
    "# FF7 Rebirth Mods Lighting $version", '',
    "Archive SHA-256", '', "    $digest", '',
    "FF7RebirthMods.addon64 SHA-256", '', "    $TestedAddonSha256", '',
    "ReShade reports the shared Combined version $shared.", '',
    '## Included guide', '', '~~~text', $guide, '~~~', ''
  )
  [IO.File]::WriteAllLines((Join-Path $root $spec.Notes), $lines, [Text.UTF8Encoding]::new($false))
  $spec
} finally { Pop-Location }
