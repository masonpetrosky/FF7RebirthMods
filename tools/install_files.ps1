# Keep the actual displaced file on the destination volume until the whole install succeeds.
function Publish-AddonFile($Item, $Published) {
  if ($Item.Backup) {
    [IO.File]::Replace($Item.Stage, $Item.Destination, $Item.Displaced)
  } else {
    [IO.File]::Move($Item.Stage, $Item.Destination)
  }
  $Published.Push($Item)
  if ($Item.Backup -and (Get-FileHash -LiteralPath $Item.Displaced).Hash -ne $Item.OriginalHash) {
    throw "Destination changed after backup: $($Item.Destination)"
  }
  if ((Get-FileHash -LiteralPath $Item.Destination).Hash -ne $Item.Hash) {
    throw "Installed file differs from selected build: $($Item.Destination)"
  }
}

function Undo-AddonFile($Item) {
  # Move first, then verify. Never overwrite an arrival during recovery.
  $held = "$($Item.Stage).withdrawn"
  [IO.File]::Move($Item.Destination, $held)
  try {
    if ((Get-FileHash -LiteralPath $held).Hash -ne $Item.Hash) {
      throw "Installed file changed during rollback."
    }
  } catch {
    [IO.File]::Move($held, $Item.Destination)
    throw
  }
  if ($Item.Backup) { [IO.File]::Move($Item.Displaced, $Item.Destination) }
  [IO.File]::Delete($held)
}

function Write-InstallJournal($Path, $Plan) {
  # A partial write cannot authorize replacement. Never overwrite a previous recovery record.
  $temp = "$Path.$([guid]::NewGuid()).tmp"
  $json = ConvertTo-Json -Depth 4 -InputObject @{
    Version = 1
    Files = @($Plan | Select-Object Destination, Hash, Backup, OriginalHash, Stage, Displaced)
  }
  $stream = [IO.File]::Open($temp, 'CreateNew', 'Write', 'None')
  try {
    try {
      $data = [Text.Encoding]::UTF8.GetBytes($json)
      $stream.Write($data, 0, $data.Length)
      $stream.Flush($true)
    } finally { $stream.Dispose() }
    [IO.File]::Move($temp, $Path)
  } finally { [IO.File]::Delete($temp) }
}

function Get-InstallHash($Path) {
  if ([IO.Directory]::Exists($Path)) { throw "Expected a file at $Path" }
  if ([IO.File]::Exists($Path)) { return (Get-FileHash -LiteralPath $Path).Hash }
}

# Resume only a request for the exact same files. The caller's plan supplies
# every write destination. A journal never selects a new install target.
function Resume-InstallPlan($Path, $Plan, $BackupDir) {
  $record = Get-Content -LiteralPath $Path -Raw | ConvertFrom-Json
  $rows = @($record.Files)
  if ($record.Version -ne 1 -or $rows.Count -ne @($Plan).Count) {
    throw "Interrupted install. Retry with the same target set. Inspect $Path."
  }
  $backup = 'none'
  for ($i = 0; $i -lt $rows.Count; $i++) {
    $item = $Plan[$i]
    $row = $rows[$i]
    $dst = $item.Destination
    if ($row.Destination -ne $dst -or $row.Hash -ne $item.Hash) {
      throw "Interrupted install. Retry with the original build. Inspect $Path."
    }
    $prefix = [regex]::Escape($dst)
    if ($row.Displaced -notmatch "\A$prefix\.[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}\.prior\z" -or
        $row.Stage -notmatch "\A$prefix\.[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}\.tmp\z") { throw "Invalid install paths in $Path" }
    $original = $row.OriginalHash
    if ($null -ne $original) {
      $folder = [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($row.Backup))
      if ($original -notmatch '\A[a-f0-9]{64}\z' -or
          [IO.Path]::GetDirectoryName($folder) -ne [IO.Path]::GetDirectoryName([IO.Path]::GetFullPath($BackupDir)) -or
          ($backup -ne 'none' -and $backup -ne $folder) -or
          $row.Backup -ne (Join-Path $folder ([IO.Path]::GetFileName($dst))) -or
          (Get-InstallHash $row.Backup) -ne $original) { throw "Check interrupted install backup in $Path" }
      $backup = $folder
      $item.Backup = $row.Backup
      $item.OriginalHash = $original
    } elseif ($null -ne $row.Backup) { throw "Missing original hash in $Path" }
    $current = Get-InstallHash $dst
    $held = Get-InstallHash $row.Displaced
    $staged = Get-InstallHash $row.Stage
    if (($current -ne $original -and $current -ne $item.Hash) -or
        ($held -and ($held -ne $original -or $current -ne $item.Hash)) -or
        ($staged -and $staged -ne $item.Hash) -or [IO.File]::Exists("$($row.Stage).withdrawn")) {
      throw "Interrupted install conflict at $dst. Preserve files and inspect $Path."
    }
    $item.Done = $current -eq $item.Hash
    $item.Displaced = $row.Displaced
    $item.Stage = $row.Stage
  }
  return $backup
}

# Stage on the destination volume and preserve every existing target before publishing any.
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
      Displaced = "$dst.$([guid]::NewGuid()).prior"
      Backup = $null
      OriginalHash = $null
      Done = $false
    }
  }
  $published = [Collections.Generic.Stack[object]]::new()
  $locks = [Collections.Generic.List[IO.FileStream]]::new()
  $backup = 'none'
  # The primary add-on is always first, including installs with optional DXC.
  $journal = "$($Files[0].Destination).install.json"
  $journaled = $false
  $resolved = $false
  $resuming = $false
  try {
    foreach ($item in $plan) {
      $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($item.Destination))
      $locks.Add([IO.FileStream]::new("$($item.Destination).install.lock", 'CreateNew', 'ReadWrite',
                                     'None', 1, [IO.FileOptions]::DeleteOnClose))
    }
    $resuming = [IO.File]::Exists($journal)
    if ($resuming) {
      $backup = Resume-InstallPlan $journal $plan $BackupDir
      $journaled = $true
    }
    foreach ($item in $plan) {
      if ($item.Done) { continue }
      if (-not $resuming -and [IO.File]::Exists($item.Destination)) {
        $item.Backup = Join-Path $BackupDir ([IO.Path]::GetFileName($item.Destination))
      }
      if (-not $resuming -or -not [IO.File]::Exists($item.Stage)) { [IO.File]::Copy($item.Source, $item.Stage) }
      if ((Get-FileHash -LiteralPath $item.Stage).Hash -ne $item.Hash) {
        throw "Staged file differs from selected build: $($item.Source)"
      }
      if ($item.Backup -and -not $resuming) {
        if ($backup -eq 'none') {
          New-Item -ItemType Directory -Path $BackupDir -Confirm:$false | Out-Null
          $backup = $BackupDir
        }
        [IO.File]::Copy($item.Destination, $item.Backup)
        $item.OriginalHash = (Get-FileHash -LiteralPath $item.Backup).Hash
        if ($item.OriginalHash -ne (Get-FileHash -LiteralPath $item.Destination).Hash) {
          throw "Backup verification failed: $($item.Backup)"
        }
      }
    }
    if (-not $resuming) { Write-InstallJournal $journal $plan }
    $journaled = $true
    foreach ($item in $plan) {
      if (-not $item.Done) { Publish-AddonFile $item $published }
    }
    foreach ($item in $plan) {
      if ((Get-InstallHash $item.Destination) -ne $item.Hash) { throw "Installation changed at $($item.Destination)" }
    }
    $resolved = $true
    foreach ($item in $plan) {
      if ($item.Backup) {
        try { [IO.File]::Delete($item.Displaced) }
        catch { Write-Warning "Verified install complete. Prior file retained at $($item.Displaced)." }
      }
    }
    return $backup
  } catch {
    $rollbackComplete = $true
    while ($published.Count) {
      $item = $published.Pop()
      try {
        Undo-AddonFile $item
      } catch {
        $rollbackComplete = $false
        Write-Warning "Rollback conflict at $($item.Destination). Inspect $($item.Displaced), $($item.Stage).withdrawn and $backup. $_"
      }
    }
    $resolved = $rollbackComplete -and -not $resuming
    throw
  } finally {
    if ($journaled -and $resolved) {
      try { [IO.File]::Delete($journal) }
      catch { Write-Warning "Review completed operation before retrying. Journal retained at $journal." }
    }
    foreach ($handle in $locks) { $handle.Dispose() }
    foreach ($item in $plan) {
      if ((-not $resuming -or $resolved) -and [IO.File]::Exists($item.Stage) -and
          (-not $resuming -or (Get-InstallHash $item.Stage) -eq $item.Hash)) { [IO.File]::Delete($item.Stage) }
    }
  }
}
