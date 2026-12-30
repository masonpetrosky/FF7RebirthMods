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
  $journal = "$dll.install.json"
  if (Test-Path $journal) { throw 'Resolved operation left a journal' }
  # Terminate a disposable child after the real first replacement. Its finally
  # blocks cannot clean up the partial install or its journal.
  [IO.File]::WriteAllText($dll, 'before crash')
  $priorHash = (Get-FileHash $dll).Hash
  [IO.File]::Delete($dxc)
  $files | Export-Clixml -LiteralPath "$root/plan.xml"
  $child = Join-Path $root 'interrupt.ps1'
  @'
param($Installer)
$ErrorActionPreference = 'Stop'
. $Installer
$publish = (Get-Command Publish-AddonFile).ScriptBlock
function Publish-AddonFile($Item, $Published) {
  & $publish $Item $Published
  [Environment]::Exit(23)
}
Install-AddonFiles (Import-Clixml -LiteralPath "$PSScriptRoot/plan.xml") "$PSScriptRoot/before-crash"
'@ | Set-Content -LiteralPath $child
  $process = Start-Process -FilePath "$PSHOME/pwsh.exe" -WindowStyle Hidden -PassThru -Wait -ArgumentList @(
    '-NoProfile', '-NonInteractive', '-File', "`"$child`"", "`"$PSScriptRoot/../install_files.ps1`""
  )
  if ($process.ExitCode -ne 23 -or (Get-Content $dll) -ne 'new') { throw 'Child did not reach first replacement' }
  $receipt = Get-Content -Raw $journal | ConvertFrom-Json
  if ($receipt.Files.Count -ne 2 -or $receipt.Files[0].Hash -ne $files[0].Hash -or
      $receipt.Files[1].Destination -ne $dxc -or $null -ne $receipt.Files[1].OriginalHash -or
      $receipt.Files[0].OriginalHash -ne $priorHash -or
      (Get-FileHash -LiteralPath $receipt.Files[0].Backup).Hash -ne $priorHash -or
      (Get-FileHash -LiteralPath $receipt.Files[0].Displaced).Hash -ne $priorHash) {
    throw 'Incomplete install receipt'
  }
  foreach ($scenario in 'missing-target','different-build','changed-file','changed-backup') {
    $retry = @($files)
    if ($scenario -eq 'missing-target') { $retry = @($files[0]) }
    if ($scenario -eq 'different-build') { $retry[0].Hash = 'f' * 64 }
    if ($scenario -eq 'changed-file') { [IO.File]::WriteAllText($dll, 'concurrent') }
    if ($scenario -eq 'changed-backup') { [IO.File]::WriteAllText($receipt.Files[0].Backup, 'changed') }
    try {
      Install-AddonFiles $retry "$root/interrupted"
      throw 'Overwrote pending recovery'
    } catch {
      if ($_.Exception.Message -notlike '*interrupted install*') { throw }
    }
    if ((Test-Path $dxc) -or -not (Test-Path $journal)) { throw 'Disturbed interrupted installation' }
    if ($scenario -eq 'changed-file' -and (Get-Content $dll) -ne 'concurrent') { throw 'Lost conflict' }
    $files[0].Hash = $receipt.Files[0].Hash
    [IO.File]::WriteAllText($dll, 'new')
    [IO.File]::WriteAllText($receipt.Files[0].Backup, 'before crash')
  }
  $resumed = Install-AddonFiles $files "$root/interrupted"
  if ($resumed -ne "$root\before-crash" -or (Test-Path $journal) -or (Get-Content $dxc) -ne 'new' -or
      (Get-Content $dll) -ne 'new' -or (Get-Content $receipt.Files[0].Backup) -ne 'before crash' -or
      (Test-Path $receipt.Files[0].Displaced)) { throw 'Failed to resume a verified partial install' }
  $lock = [IO.File]::Open("$dxc.install.lock", 'CreateNew', 'ReadWrite', 'None')
  try {
    try {
      Install-AddonFiles $files "$root/competing"
      throw 'Accepted an overlapping installation'
    } catch [IO.IOException] {}
    if (Test-Path "$dll.install.lock") { throw 'First lock was not released' }
  } finally { $lock.Dispose() }
  if (-not (Test-Path "$dxc.install.lock")) { throw 'Removed another installer lock' }

  $item = [pscustomobject]@{
    Stage = "$root/selected"
    Destination = $dll
    Hash = $files[0].Hash
    Backup = "$root/prior"
    OriginalHash = (Get-FileHash $dll).Hash
    Displaced = "$root/displaced"
  }
  $published = [Collections.Generic.Stack[object]]::new()
  [IO.File]::WriteAllText($dll, 'concurrent')
  [IO.File]::WriteAllText($item.Stage, 'new')
  try {
    Publish-AddonFile $item $published
    throw 'Accepted a changed destination'
  } catch {
    if ($_.Exception.Message -notlike 'Destination changed after backup*') { throw }
  }
  Undo-AddonFile ($published.Pop())
  if ((Get-Content $dll) -ne 'concurrent') { throw 'Lost concurrent destination' }

  $item.OriginalHash = (Get-FileHash $dll).Hash
  [IO.File]::WriteAllText($item.Stage, 'new')
  Publish-AddonFile $item $published
  [IO.File]::WriteAllText($dll, 'later')
  try {
    Undo-AddonFile ($published.Pop())
    throw 'Rolled back over another writer'
  } catch {
    if ($_.Exception.Message -notlike 'Installed file changed*') { throw }
  }
  if ((Get-Content $dll) -ne 'later' -or (Get-Content $item.Displaced) -ne 'concurrent') {
    throw 'Conflict did not preserve both versions'
  }
  Write-Host 'Installer dry run, partial install, rollback, clean install, interruption and competing writers passed'
} finally {
  $actual = (Resolve-Path -LiteralPath $root).Path
  if ((Split-Path $actual -Parent) -eq [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetTempPath()) -and
      (Split-Path $actual -Leaf) -like 'ff7-install-*') {
    Remove-Item -LiteralPath $actual -Recurse -Force
  }
}
