# Downloads the pinned DirectX Shader Compiler release into third_party\dxc\release (git-ignored): the ray tracing's
# shaders are compiled with its dxc.exe (RayTracing/CMakeLists.txt takes it when it is there, else the shared copy in
# Documents\Tools\DXC), and the release zips ship its dxcompiler.dll and licences (package.ps1). CI runs this script
# before building. Does nothing when the release is already there with the pinned zip's files.
param([string]$Destination = (Join-Path $PSScriptRoot '..\third_party\dxc\release'))
$ErrorActionPreference = 'Stop'

$url = 'https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.10.2611/dxc_2026_11_26.zip'
$sha256 = 'C3A3A2AE487B80907671EB2B141749A875FE316F50DE228D1BF20EB96374F113'

$dst = [System.IO.Path]::GetFullPath($Destination)
$stamp = Join-Path $dst 'release.sha256'
if ((Test-Path $stamp) -and (Get-Content $stamp -Raw).Trim() -eq $sha256 -and (Test-Path "$dst\bin\x64\dxc.exe")) {
  return
}
$zip = Join-Path ([System.IO.Path]::GetTempPath()) "dxc-$sha256.zip"
if (-not (Test-Path $zip) -or (Get-FileHash $zip -Algorithm SHA256).Hash -ne $sha256) {
  Invoke-WebRequest $url -OutFile $zip
  if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $sha256) { throw 'The DXC download does not match the pinned SHA-256.' }
}
if (Test-Path $dst) { Remove-Item $dst -Recurse -Force }
Expand-Archive $zip $dst
Set-Content $stamp $sha256
"DXC release in $dst"
