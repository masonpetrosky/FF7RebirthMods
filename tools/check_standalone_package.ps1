# Compare with the original inputs independently of the release staging directory.
param(
  [Parameter(Mandatory)][string]$Archive,
  [Parameter(Mandatory)][string]$Mod,
  [Parameter(Mandatory)][ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$AddonSha256
)
$ErrorActionPreference = 'Stop'
$part = & "$PSScriptRoot/package_parts.ps1" -Mod $Mod -Standalone
$Mod = $part.Name
$name = "FF7Rebirth$Mod"
$hashes = & "$PSScriptRoot/package_notice_hashes.ps1" -Name $name -Mod $Mod -Dlss:($part.Dlss -eq '1') -Dxc:($part.Dxc -eq '1')
$hashes["$name.ini"] = (Get-FileHash -LiteralPath "$PSScriptRoot/../$($part.Ini)" -Algorithm SHA256).Hash
$hashes["$name.addon64"] = $AddonSha256
if ($part.Dxc -eq '1') { $hashes["$name/dxcompiler.dll"] = $null }
$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Archive).Path)
try { & "$PSScriptRoot/check_package_files.ps1" -Zip $zip -Hashes $hashes }
finally { $zip.Dispose() }
