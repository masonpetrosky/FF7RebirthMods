# Validate the files, binary variant, defaults and hotkeys inside the actual Combined ZIP.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Archive,
  [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$AddonSha256,
  [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$GuideSha256,
  [switch]$Lighting
)
$ErrorActionPreference = 'Stop'

$files = @(
  'FF7RebirthMods.addon64', 'FF7RebirthMods.ini', 'FF7RebirthMods/INSTALL.txt',
  'FF7RebirthMods/dxcompiler.dll'
)
$files += @('LICENSE.txt', 'THIRD_PARTY_NOTICES.md', 'reshade-LICENSE.md', 'imgui-LICENSE.txt',
  'dlss-sdk-LICENSE.txt', 'dxc-LICENSE.txt', 'dxcompiler-LICENSE-LLVM.txt', 'dxcompiler-LICENSE-MIT.txt'
).ForEach({ "FF7RebirthMods/licenses/$_" })
$expected = @{
  FF7RebirthMods = @{ ImportedOldInis = 1 }
  Anisotropic = @{ Load = 1; MaxAnisotropy = 16 }
  FrameLimit = @{ Load = 1; Enabled = 1; Limit = -1; Reflex = 1 }
  NpcMotion = @{
    Load = 1; Enabled = 1; RayReconstruction = -1; RayReconstructionPreset = 'Auto'; SuperResolutionPreset = -1
    DlssPreExposure = 1; JitterPhases = 32; DlssProbe = 0; DlssFgPresetB = 1; DlssFgHdrUiAlpha = 1
  }
  StreamingFix = @{ Load = 1; CachedLog = 1; QueueListFix = 1; UploadPagesKept = 64 }
  VegetationAndHairFix = @{
    Load = 1; Enabled = 1; ImportedOldSettings = 1; DumpShaders = 0
    SceneryThreshold = '0.40'; SceneryDitherStrength = '0.00'; SoftEdges = 1
  }
}
if ($Lighting) {
  $expected.FrameLimit += @{ DynamicFG = 0; GeneratedFrameWeight = 25; DynamicVSync = 0 }
  $expected.FF7RebirthRayTracing = @{
    Load = 1; Enabled = 1; LightingMode = 2; ToggleKey = 113; RequireRayReconstruction = 1
    RtGi = 0; RtReflections = 0; SunShadows = 1; LocalShadows = 1; RtAo = 1
    GiQuality = 0; ReflectionQuality = 0; ShadowQuality = 0; AoQuality = 0; PathQuality = 0
    Capture = 1; BouncedLight = '1.00'; AoRadius = 90; AoStrength = '0.80'
  }
}

$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Archive).Path)
try {
  $hashes = @{}
  foreach ($file in $files) { $hashes[$file] = $null }
  $sources = @{
    'LICENSE.txt' = 'LICENSE'
    'THIRD_PARTY_NOTICES.md' = 'Combined/THIRD_PARTY_NOTICES.md'
    'reshade-LICENSE.md' = 'third_party/reshade/LICENSE.md'
    'imgui-LICENSE.txt' = 'third_party/imgui/LICENSE.txt'
    'dlss-sdk-LICENSE.txt' = 'third_party/dlss/LICENSE.txt'
    'dxc-LICENSE.txt' = 'third_party/dxc/LICENSE.TXT'
    'dxcompiler-LICENSE-LLVM.txt' = 'third_party/dxc/release/LICENSE-LLVM.txt'
    'dxcompiler-LICENSE-MIT.txt' = 'third_party/dxc/release/LICENCE-MIT.txt'
  }
  foreach ($entry in $sources.Keys) {
    $hashes["FF7RebirthMods/licenses/$entry"] = (Get-FileHash -LiteralPath "$PSScriptRoot/../$($sources[$entry])").Hash
  }
  $hashes['FF7RebirthMods.addon64'] = $AddonSha256
  $hashes['FF7RebirthMods/INSTALL.txt'] = $GuideSha256
  & "$PSScriptRoot/check_package_files.ps1" -Zip $zip -Hashes $hashes

  # The part's title in the overlay: only a build with the part holds it.
  $stream = $zip.GetEntry('FF7RebirthMods.addon64').Open()
  try {
    $memory = [IO.MemoryStream]::new()
    $stream.CopyTo($memory)
    $text = [Text.Encoding]::Latin1.GetString($memory.ToArray())
    if (-not $text.Contains('NPC Motion') -or $text.Contains('Ray Tracing and Path Tracing') -ne $Lighting.IsPresent) {
      throw 'The Combined ZIP contains the wrong add-on variant. Check the -Lighting switch.'
    }
    if ($Lighting -and -not $text.Contains('Generated frame value')) {
      throw 'The lighting add-on lacks the Adaptive frame generation control.'
    }
  } finally { $stream.Dispose() }

  $reader = [IO.StreamReader]::new($zip.GetEntry('FF7RebirthMods.ini').Open())
  try {
    $settings = @{}
    $section = ''
    $used = @{ 36 = 'ReShade overlay'; 34 = 'ReShade screenshot'; 114 = 'game'; 121 = 'Windows'; 122 = 'game'; 123 = 'Steam' }
    while ($null -ne ($line = $reader.ReadLine())) {
      $line = $line.Trim()
      if (-not $line -or $line.StartsWith(';')) { continue }
      if ($line -match '^\[(\w+)\]$') {
        $section = $Matches[1]
        if (-not $expected.ContainsKey($section)) { throw "Unexpected section $section." }
        $settings.Add($section, @{})
      } elseif ($section -and $line -match '^(\w+)\s*=\s*(.*?)\s*$') {
        $key = $Matches[1]
        $value = $Matches[2]
        $settings[$section].Add($key, $value)
        if ($key.EndsWith('Key') -and [int]$value -ne 0) {
          $vk = [int]$value
          if ($used.ContainsKey($vk)) { throw "Key $vk conflicts between $section/$key and $($used[$vk])." }
          $used.Add($vk, "$section/$key")
        }
      } else { throw "Invalid INI line in Combined ZIP." }
    }
  } finally { $reader.Dispose() }
  foreach ($section in $expected.Keys) {
    foreach ($key in $expected[$section].Keys) {
      if (-not $settings.ContainsKey($section) -or $settings[$section][$key] -ne [string]$expected[$section][$key]) {
        throw "Unexpected default for $section/$key."
      }
    }
  }
} finally { $zip.Dispose() }
Write-Verbose 'Combined ZIP passed file, compiler, hotkey and profile checks.'
