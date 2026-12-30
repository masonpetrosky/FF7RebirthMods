# Isolated Windows filesystem tests, without a game or build.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../install_files.ps1"
$root = [IO.Directory]::CreateTempSubdirectory('ff7-install-').FullName
try {
  $files = foreach ($name in 'main.addon64', 'dxcompiler.dll') {
    $src = Join-Path $root $name
    [IO.File]::WriteAllText($src, 'new')
    [pscustomobject]@{ Source = $src; Destination = "$root/game/$name"; Hash = (Get-FileHash $src).Hash }
  }
  $dll, $dxc = $files.Destination
  Install-AddonFiles $files "$root/dry" -WhatIf
  if (Test-Path "$root/game") { throw 'Dry run wrote to disk' }
  $null = [IO.Directory]::CreateDirectory("$root/game")
  [IO.File]::WriteAllText($dxc, 'original')
  $backup = Install-AddonFiles $files "$root/partial"
  if ($backup -ne "$root/partial" -or (Get-Content "$backup/dxcompiler.dll") -ne 'original' -or
      (Get-Content $dll) -ne 'new' -or (Get-Content $dxc) -ne 'new') { throw 'Partial install failed' }

  [IO.File]::WriteAllText($dll, 'prior')
  $expected = $files[1].Hash
  $files[1].Hash = 'invalid'
  try {
    Install-AddonFiles $files "$root/hash"
    throw 'Expected staged file validation failure'
  } catch {
    if ($_.Exception.Message -notlike 'Staged file differs*') { throw }
  } finally { $files[1].Hash = $expected }
  if ((Get-Content $dll) -ne 'prior' -or (Get-Content $dxc) -ne 'new') { throw 'Changed files on staging failure' }

  foreach ($existing in $true, $false) {
    if ($existing) { [IO.File]::WriteAllText($dll, 'prior') } else { [IO.File]::Delete($dll) }
    $lock = [IO.File]::Open($dxc, 'Open', 'Read', 'Read')
    try {
      Install-AddonFiles $files "$root/locked-$existing"
      throw 'Expected sharing violation'
    } catch [IO.IOException], [UnauthorizedAccessException] {
      if (($_.Exception.HResult -band 0xffff) -notin 5, 32) { throw }
    } finally { $lock.Dispose() }
    if ((Test-Path $dll) -ne $existing -or ($existing -and (Get-Content $dll) -ne 'prior')) { throw 'Rollback failed' }
    if (Get-ChildItem "$root/game" -Filter '*.tmp') { throw 'Staged files remain' }
  }
  [IO.File]::Delete($dxc)
  if ((Install-AddonFiles $files "$root/fresh") -ne 'none' -or (Test-Path "$root/fresh")) { throw 'Phantom backup' }
  Write-Host 'Installer dry run, partial install, rollback and clean install passed'
} finally {
  $actual = (Resolve-Path -LiteralPath $root).Path
  if ((Split-Path $actual -Parent) -eq [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath()) -and
      (Split-Path $actual -Leaf) -like 'ff7-install-*') {
    Remove-Item -LiteralPath $actual -Recurse -Force
  }
}
