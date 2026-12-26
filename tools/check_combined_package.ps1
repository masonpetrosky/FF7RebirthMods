# Validate the actual Combined ZIP, including the default lighting profile.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Archive,
  [ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$AddonSha256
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
    Load = 1; Enabled = 1; RayReconstruction = -1; RayReconstructionPreset = 'Auto'; SuperResolutionPreset = 0
    DlssPreExposure = 1; JitterPhases = 32; DlssProbe = 0; DlssFgPresetB = 1; DlssFgHdrUiAlpha = 1
  }
  StreamingFix = @{ Load = 1; CachedLog = 1; UploadPagesKept = 64 }
  VegetationAndHairFix = @{ Load = 1; Enabled = 1; ImportedOldSettings = 1; DumpShaders = 0 }
  FF7RebirthRayTracing = @{
    Load = 1; Capture = 1; Enabled = 1; ToggleKey = 113; SunShadows = 1; LocalShadows = 1; RtAo = 1
    LightingMode = 1; RtGi = 0; RtReflections = 0
    GiQuality = 0; ReflectionQuality = 0; ShadowQuality = 0; AoQuality = 0; PathQuality = 0
    BouncedLight = '1.00'
    AoRadius = 90; AoStrength = '0.80'
    RequireRayReconstruction = 1; SkipGamePasses = 1; ShowState = 0; InspectMeshViews = 0; GpuCrashReport = 1
  }
}

$zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Archive).Path)
try {
  $entries = @($zip.Entries)
  if ((Compare-Object $files $entries.FullName -CaseSensitive) -or ($entries | Where-Object Length -eq 0)) {
    throw 'Unexpected, missing or empty file in Combined ZIP.'
  }
  $hashes = @{
    # DXC v1.10.2611, x64
    'FF7RebirthMods/dxcompiler.dll' = '518CCA724267F5D89E1AB5610B70CDCB29311ED65BB9F20CE956F451E7245238'
  }
  if ($AddonSha256) { $hashes['FF7RebirthMods.addon64'] = $AddonSha256 }
  foreach ($file in $hashes.Keys) {
    $stream = $zip.GetEntry($file).Open()
    try {
      if ((Get-FileHash -InputStream $stream -Algorithm SHA256).Hash -ne $hashes[$file]) {
        throw "Unexpected SHA-256 for $file in Combined ZIP."
      }
    } finally { $stream.Dispose() }
  }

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
  foreach ($legacy in @('Gi', 'GiOn', 'Reflections', 'RrFormEffects', 'RrAoRays', 'PathTraced', 'ExperimentalLighting')) {
    if ($settings.FF7RebirthRayTracing.ContainsKey($legacy)) { throw "Unexpected legacy setting $legacy." }
  }
  foreach ($section in $expected.Keys) {
    foreach ($key in $expected[$section].Keys) {
      if (-not $settings.ContainsKey($section) -or $settings[$section][$key] -ne [string]$expected[$section][$key]) {
        throw "Unexpected default for $section/$key."
      }
    }
  }
} finally { $zip.Dispose() }
Write-Verbose 'Combined ZIP passed file, compiler, hotkey and profile checks.'
