# Runs Python (ruff, pyrefly) and C++ (clang-format, optional clang-tidy) checks across FF7RebirthMods.
# Examples:
#   .\lint.ps1                     # check Python (ruff + pyrefly) and C++ formatting (changed/specified or all)
#   .\lint.ps1 -Fix                # auto-fix ruff lint/format and clang-format
#   .\lint.ps1 -Tidy RayTracing\src\lamps.cpp   # run clang-tidy on specific C++ file(s)
#   .\lint.ps1 -PythonOnly         # run ruff + pyrefly only
#   .\lint.ps1 -CppOnly            # run clang-format (and -Tidy if set) only
param(
  [switch]$Fix,
  [switch]$Tidy,
  [switch]$PythonOnly,
  [switch]$CppOnly,
  [string[]]$Paths = @()
)
$ErrorActionPreference = 'Stop'

function Find-VsLlvmTool([string]$Name) {
  $cmd = Get-Command $Name -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }
  $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
  if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -property installationPath
    if ($vs) {
      $cand = Join-Path $vs "VC\Tools\Llvm\x64\bin\$Name.exe"
      if (Test-Path $cand) { return $cand }
    }
  }
  return $null
}

$failed = 0
Push-Location $PSScriptRoot
try {
  if (-not $CppOnly) {
    Write-Host '=== ruff check ===' -ForegroundColor Cyan
    $ruffArgs = @('check')
    if ($Fix) { $ruffArgs += '--fix' }
    if ($Paths.Count -gt 0) { $ruffArgs += $Paths }
    & ruff @ruffArgs
    if ($LASTEXITCODE -ne 0) { $failed++ }

    if ($Fix) {
      Write-Host '=== ruff format ===' -ForegroundColor Cyan
      $fmtArgs = @('format')
      if ($Paths.Count -gt 0) { $fmtArgs += $Paths }
      & ruff @fmtArgs
      if ($LASTEXITCODE -ne 0) { $failed++ }
    }

    Write-Host '=== pyrefly check ===' -ForegroundColor Cyan
    $pfArgs = @('check')
    if ($Paths.Count -gt 0) { $pfArgs += $Paths }
    & pyrefly @pfArgs
    if ($LASTEXITCODE -ne 0) { $failed++ }
  }

  if (-not $PythonOnly) {
    $cf = Find-VsLlvmTool 'clang-format'
    if (-not $cf) {
      Write-Warning 'clang-format not found (install LLVM component in Visual Studio).'
    } else {
      $cppFiles = @(if ($Paths.Count -gt 0) {
        $Paths | Where-Object { $_ -match '\.(cpp|hpp|h|hlsl|hlsli)$' -and (Test-Path $_) }
      } else {
        Get-ChildItem -Recurse -File -Include *.cpp,*.hpp,*.h,*.hlsl,*.hlsli |
          Where-Object { $_.FullName -notmatch '\\(build|third_party|captures|gamedata|dist|\.venv)\\' } |
          ForEach-Object { $_.FullName.Replace($PSScriptRoot + '\', '') }
      })
      if ($cppFiles.Count -gt 0) {
        Write-Host ("=== clang-format ({0} files) ===" -f $cppFiles.Count) -ForegroundColor Cyan
        if ($Fix) {
          & $cf -i @cppFiles
        } else {
          & $cf --dry-run --Werror @cppFiles
        }
        if ($LASTEXITCODE -ne 0) { $failed++ }
      }
    }

    if ($Tidy) {
      $ct = Find-VsLlvmTool 'clang-tidy'
      if (-not $ct) {
        Write-Warning 'clang-tidy not found (install LLVM component in Visual Studio).'
      } else {
        $tidyFiles = @(if ($Paths.Count -gt 0) {
          $Paths | Where-Object { $_ -match '\.cpp$' -and (Test-Path $_) }
        })
        if ($tidyFiles.Count -eq 0) {
          Write-Host 'Pass one or more .cpp files with -Tidy (e.g. .\lint.ps1 -Tidy RayTracing\src\lamps.cpp).'
        } else {
          Write-Host ("=== clang-tidy ({0} files) ===" -f $tidyFiles.Count) -ForegroundColor Cyan
          foreach ($f in $tidyFiles) {
            $db = if ($f -like 'RayTracing\*' -and (Test-Path 'RayTracing\build\compile_commands.json')) {
              'RayTracing\build'
            } else {
              'build'
            }
            & $ct -p $db $f
            if ($LASTEXITCODE -ne 0) { $failed++ }
          }
        }
      }
    }
  }
} finally {
  Pop-Location
}

if ($failed -gt 0) {
  Write-Host ("lint finished with {0} failing tool(s)" -f $failed) -ForegroundColor Yellow
  exit 1
}
Write-Host 'lint ok' -ForegroundColor Green
