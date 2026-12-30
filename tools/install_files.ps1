# One approved install. Stage on the destination volume and preserve every existing target before publishing any.
function Install-AddonFiles {
  [CmdletBinding(SupportsShouldProcess)]
  param(
    [Parameter(Mandatory)][object[]]$Files,
    [Parameter(Mandatory)][string]$BackupDir
  )
  $ErrorActionPreference = 'Stop'
  if (-not $PSCmdlet.ShouldProcess(($Files.Destination -join ', '), 'Back up and install add-on files')) { return }

  $plan = foreach ($file in $Files) {
    $dst = $file.Destination
    if ([IO.Directory]::Exists($dst)) { throw "Expected a file at $dst" }
    [pscustomobject]@{
      Source = $file.Source
      Destination = $dst
      Hash = $file.Hash
      Stage = "$dst.$([guid]::NewGuid()).tmp"
      Backup = if ([IO.File]::Exists($dst)) { Join-Path $BackupDir ([IO.Path]::GetFileName($dst)) }
    }
  }
  $published = [Collections.Generic.Stack[object]]::new()
  $backup = 'none'
  try {
    foreach ($item in $plan) {
      $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($item.Destination))
      [IO.File]::Copy($item.Source, $item.Stage)
      if ((Get-FileHash -LiteralPath $item.Stage).Hash -ne $item.Hash) {
        throw "Staged file differs from selected build: $($item.Source)"
      }
      if ($item.Backup) {
        if ($backup -eq 'none') {
          New-Item -ItemType Directory -Path $BackupDir -Confirm:$false | Out-Null
          $backup = $BackupDir
        }
        [IO.File]::Copy($item.Destination, $item.Backup)
        if ((Get-FileHash -LiteralPath $item.Backup).Hash -ne (Get-FileHash -LiteralPath $item.Destination).Hash) {
          throw "Backup verification failed: $($item.Backup)"
        }
      }
    }
    foreach ($item in $plan) {
      [IO.File]::Move($item.Stage, $item.Destination, [bool]$item.Backup)
      $published.Push($item)
      if ((Get-FileHash -LiteralPath $item.Destination).Hash -ne $item.Hash) {
        throw "Installed file differs from selected build: $($item.Destination)"
      }
    }
    return $backup
  } catch {
    while ($published.Count) {
      $item = $published.Pop()
      try {
        if ($item.Backup) { [IO.File]::Copy($item.Backup, $item.Destination, $true) }
        else { [IO.File]::Delete($item.Destination) }
      } catch {
        Write-Warning "Restore $($item.Destination) manually from $backup. $_"
      }
    }
    throw
  } finally {
    foreach ($item in $plan) {
      if ([IO.File]::Exists($item.Stage)) { [IO.File]::Delete($item.Stage) }
    }
  }
}
