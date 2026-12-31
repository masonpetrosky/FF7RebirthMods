# Validate notices against repository sources independently of the packaging staging directory.
param(
  [Parameter(Mandatory)][string]$Name,
  [Parameter(Mandatory)][string]$Mod,
  [switch]$Dlss,
  [switch]$Dxc
)
$ErrorActionPreference = 'Stop'
$sources = @{
  'LICENSE.txt' = 'LICENSE'
  'THIRD_PARTY_NOTICES.md' = "$Mod/THIRD_PARTY_NOTICES.md"
  'reshade-LICENSE.md' = 'third_party/reshade/LICENSE.md'
  'imgui-LICENSE.txt' = 'third_party/imgui/LICENSE.txt'
}
if ($Dlss) { $sources['dlss-sdk-LICENSE.txt'] = 'third_party/dlss/LICENSE.txt' }
if ($Dxc) {
  $sources['dxc-LICENSE.txt'] = 'third_party/dxc/LICENSE.TXT'
  $sources['dxcompiler-LICENSE-LLVM.txt'] = 'third_party/dxc/release/LICENSE-LLVM.txt'
  $sources['dxcompiler-LICENSE-MIT.txt'] = 'third_party/dxc/release/LICENCE-MIT.txt'
}
$hashes = @{}
foreach ($file in $sources.Keys) {
  $hashes["$Name/licenses/$file"] = (Get-FileHash -LiteralPath "$PSScriptRoot/../$($sources[$file])" -Algorithm SHA256).Hash
}
return $hashes
