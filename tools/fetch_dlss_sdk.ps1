# NVIDIA DLSS SDK files for NPC Motion, under the SDK's own license. CI only needs the headers,
# offline test library and license. The local setup also downloads the two integration guides.
param(
  [string]$Version,
  [string]$Destination = (Join-Path $PSScriptRoot '..\third_party\dlss'),
  [switch]$BuildOnly
)
$ErrorActionPreference = 'Stop'

# Relative paths in our cache and SHA-256 of the release files. Keep the source's bytes, including
# the original line endings. A VERSION file alone cannot tell if a previous download was interrupted.
$pinned = 'v310.9.16'
$files = [ordered]@{
  'doc/DLSS_Programming_Guide_Release.pdf' = 'DCA4D2E68CCEDC04A431803595867A893474B1CCE033E65A41E9EAB9F6B436F8'
  'doc/DLSS-RR Integration Guide.pdf' = 'CC53DDAAB916E067525077655F947458FC1854ABC15B9CC3E484AD8EB9E96B1A'
  'include/nvsdk_ngx_defs_dlssd.h' = '2E97FE1595B1334F71B51724F2CB67496E8C296A7A2EEC5606DA53055882E716'
  'include/nvsdk_ngx_defs.h' = 'EA23F33497CD274860D1C25A97644FCE807DCB0037C594547203343103FAD03E'
  'include/nvsdk_ngx_helpers_cuda.h' = 'F2851A76107BDF4FBCB7B261F3C35573C312D8ECB4BC18FB02D9E2CEC7705042'
  'include/nvsdk_ngx_helpers_d3d.h' = 'EC75224F36ED6580BAAF250FA83620405AD81A1D98C2C436654A0C9CF6A6B8BA'
  'include/nvsdk_ngx_helpers_dlssd_d3d.h' = '6DF9D02C6F47FEEE3AFC8D12340A9F554A7DDCE4DDACB1B6A13A42B26C2C6293'
  'include/nvsdk_ngx_helpers.h' = '5BCBADFE7478B802CF6D3ACA4DC5DDD7D0889B99726E69C63F9E9BD555F44471'
  'include/nvsdk_ngx_params_dlssd.h' = 'D41E3BA8F1D72583B55273092C99BF426DC4A0D46DE827229E25D5B1325A370E'
  'include/nvsdk_ngx_params.h' = '943BC8CC5CDAE03B6303016FBAD3183636F2335AE27A2D18776798C3B4EFABBC'
  'include/nvsdk_ngx.h' = 'DC38E7467CF415379C9D12AE1B6E4A494C453ED92720FB53E92AECB523E7B848'
  'lib/nvsdk_ngx_s.lib' = '7B9A5239C1145AF5F645AB472AA066F9EA79DB36AC819562312AAE69D65F3765'
  'LICENSE.txt' = 'D4216E39EBEF5F9B50A6712EBB37BEEB5379862A67733A9999C651F21592AAF0'
}
if (-not $Version) { $Version = $pinned }
$verify = $Version -ceq $pinned
if (-not $verify) { Write-Warning "No pinned hashes for $Version. Downloading fresh copies for this override." }

$dst = [IO.Path]::GetFullPath($Destination)
$base = "https://raw.githubusercontent.com/NVIDIA/DLSS/$Version"
$stamp = Join-Path $dst 'VERSION'
$pending = [ordered]@{}
$token = [guid]::NewGuid().ToString('N')
try {
  foreach ($path in $files.Keys) {
    if ($BuildOnly -and $path.StartsWith('doc/')) { continue }
    $out = Join-Path $dst $path
    if ($verify -and (Test-Path -LiteralPath $out -PathType Leaf) -and
        (Get-FileHash -LiteralPath $out -Algorithm SHA256).Hash -eq $files[$path]) { continue }

    $src = if ($path -eq 'lib/nvsdk_ngx_s.lib') { 'lib/Windows_x86_64/x64/nvsdk_ngx_s.lib' } else { $path }
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($out))
    $temp = "$out.$token.tmp"
    $pending[$out] = $temp
    Invoke-WebRequest -Uri "$base/$src" -OutFile $temp -UseBasicParsing -MaximumRetryCount 2 -RetryIntervalSec 2 -TimeoutSec 90
    if ((Get-Item -LiteralPath $temp).Length -eq 0 -or
        ($verify -and (Get-FileHash -LiteralPath $temp -Algorithm SHA256).Hash -ne $files[$path])) {
      throw "Unexpected DLSS SDK file $src for $Version. Check the release before updating the hashes."
    }
  }

  # Finish every download before replacing any working files. Rename each on its own volume, stamp last.
  if ($pending.Count -or -not (Test-Path -LiteralPath $stamp -PathType Leaf) -or
      [IO.File]::ReadAllText($stamp).Trim() -cne $Version) {
    $pending[$stamp] = "$stamp.$token.tmp"
    Set-Content -LiteralPath $pending[$stamp] -Value $Version
    foreach ($path in $pending.Keys) { [IO.File]::Move($pending[$path], $path, $true) }
  }
} finally {
  foreach ($temp in $pending.Values) {
    if (Test-Path -LiteralPath $temp -PathType Leaf) { Remove-Item -LiteralPath $temp }
  }
}
Get-ChildItem -LiteralPath $dst -Recurse -File | Select-Object @{n = 'File'; e = { [IO.Path]::GetRelativePath($dst, $_.FullName) } }, Length
