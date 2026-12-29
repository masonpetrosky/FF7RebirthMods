# Runs Python (ruff, pyrefly) and C++ (clang-format, optional clang-tidy) checks across FF7RebirthMods.
# Examples:
#   .\lint.ps1                                  # check Python (ruff + pyrefly) and C++ formatting
#   .\lint.ps1 -Changed                         # check only git-modified and untracked files (fast pre-commit)
#   .\lint.ps1 -Changed -Fix                    # auto-fix modified/untracked files
#   .\lint.ps1 -Changed -Tidy                   # include clang-tidy on modified .cpp files
#   .\lint.ps1 -Tidy -Paths RayTracing\src\lamps.cpp
#   .\lint.ps1 -PythonOnly                      # run ruff + pyrefly only
param(
  [switch]$Fix,
  [switch]$Tidy,
  [switch]$Changed,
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
  if ($Changed -and $Paths.Count -eq 0) {
    $raw = @(git status --porcelain)
    $Paths = @(foreach ($line in $raw) {
      if ($line.Length -lt 4) { continue }
      $p = $line.Substring(3).Trim()
      if ($p -match ' -> (.+)$') { $p = $Matches[1] }
      $p = $p.Trim('"')
      # Use the same exclusions as a full run. Never reformat third-party SDK headers.
      if ($p -match '(^|[\\/])(build|third_party|captures|gamedata|dist|\.venv)[\\/]') { continue }
      if (Test-Path -LiteralPath $p) { $p }
    })
    if ($Paths.Count -eq 0) {
      Write-Host 'No modified or untracked files to lint.' -ForegroundColor Green
      return
    }
  }

  $pyFiles = @(if ($Paths.Count -gt 0) {
    $Paths | Where-Object { $_ -match '\.py$' -and (Test-Path $_) }
  })

  if (-not $CppOnly) {
    if ($Paths.Count -eq 0 -or $pyFiles.Count -gt 0) {
      Write-Host '=== ruff check ===' -ForegroundColor Cyan
      $ruffArgs = @('check')
      if ($Fix) { $ruffArgs += '--fix' }
      if ($pyFiles.Count -gt 0) { $ruffArgs += $pyFiles }
      & ruff @ruffArgs
      if ($LASTEXITCODE -ne 0) { $failed++ }

      # Only files that were named: the check does not ask for ruff's layout, and over all of them it rewrites 80.
      if ($Fix -and $pyFiles.Count -gt 0) {
        Write-Host '=== ruff format ===' -ForegroundColor Cyan
        & ruff format @pyFiles
        if ($LASTEXITCODE -ne 0) { $failed++ }
      }

      Write-Host '=== pyrefly check ===' -ForegroundColor Cyan
      $pfArgs = @('check')
      if ($pyFiles.Count -gt 0) { $pfArgs += $pyFiles }
      & pyrefly @pfArgs
      if ($LASTEXITCODE -ne 0) { $failed++ }
    }
  }

  if (-not $PythonOnly) {
    $cf = Find-VsLlvmTool 'clang-format'
    if (-not $cf) {
      Write-Warning 'clang-format not found (install LLVM component in Visual Studio).'
    } else {
      $cppFiles = @(if ($Paths.Count -gt 0) {
        $Paths | Where-Object { $_ -match '\.(cpp|hpp|h)$' -and (Test-Path $_) }
      } else {
        Get-ChildItem -Recurse -File -Include *.cpp,*.hpp,*.h |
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
          Write-Host 'Pass -Changed or one or more .cpp files with -Tidy.'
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
  if (-not $CppOnly -and -not $PythonOnly) {
    Write-Host '=== contract checks ===' -ForegroundColor Cyan
    & python tools\check_contracts.py
    if ($LASTEXITCODE -ne 0) { $failed++ }
  }
} finally {
  Pop-Location
}

if ($failed -gt 0) {
  Write-Host ("lint finished with {0} failing tool(s)" -f $failed) -ForegroundColor Yellow
  exit 1
}
Write-Host 'lint ok' -ForegroundColor Green
