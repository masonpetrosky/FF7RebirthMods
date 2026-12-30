# Compare with the original inputs independently of the release staging directory.
param(
  [Parameter(Mandatory)][string]$Archive,
  [Parameter(Mandatory)][ValidateSet('Anisotropic','FrameLimit','NpcMotion','StreamingFix','VegetationAndHairFix')][string]$Mod,
  [Parameter(Mandatory)][ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$AddonSha256
)
$ErrorActionPreference = 'Stop'
$name = "FF7Rebirth$Mod"
$licenses = "$name/licenses"
$files = @{
  "$name.ini" = "$Mod/config/$name.ini"
  "$licenses/LICENSE.txt" = 'LICENSE'
  "$licenses/THIRD_PARTY_NOTICES.md" = "$Mod/THIRD_PARTY_NOTICES.md"
  "$licenses/reshade-LICENSE.md" = 'third_party/reshade/LICENSE.md'
  "$licenses/imgui-LICENSE.txt" = 'third_party/imgui/LICENSE.txt'
}
$hashes = @{ "$name.addon64" = $AddonSha256 }
if ($Mod -eq 'NpcMotion') { $files["$licenses/dlss-sdk-LICENSE.txt"] = 'third_party/dlss/LICENSE.txt' }
if ($Mod -in 'NpcMotion','VegetationAndHairFix') {
  $hashes["$name/dxcompiler.dll"] = '518CCA724267F5D89E1AB5610B70CDCB29311ED65BB9F20CE956F451E7245238'
  $files["$licenses/dxc-LICENSE.txt"] = 'third_party/dxc/LICENSE.TXT'
  $files["$licenses/dxcompiler-LICENSE-LLVM.txt"] = 'third_party/dxc/release/LICENSE-LLVM.txt'
  $files["$licenses/dxcompiler-LICENSE-MIT.txt"] = 'third_party/dxc/release/LICENCE-MIT.txt'
}
foreach ($file in $files.Keys) {
  $hashes[$file] = (Get-FileHash -LiteralPath "$PSScriptRoot/../$($files[$file])" -Algorithm SHA256).Hash
}
$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Archive).Path)
try { & "$PSScriptRoot/check_package_files.ps1" -Zip $zip -Hashes $hashes }
finally { $zip.Dispose() }
