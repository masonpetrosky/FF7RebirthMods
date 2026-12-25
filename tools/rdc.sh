#!/bin/sh
# Runs a RenderDoc Python script headless: RDC_FILE=<capture> RDC_OUT=<out> tools/rdc.sh tools/<script>.py
# (paths in RDC_* must be Windows paths; the scripts exit RenderDoc themselves).
# A capture that crashes RenderDoc leaves the window of its crash reporter open, and that held off every offline GPU
# test afterwards (2026-12-25): what this run left is closed again, and the exit code is the crash's.
RD=${RENDERDOC_DIR:-$(dirname "$0")/../../../Tools/RenderDoc/RenderDoc_1.47_64}
started=$(date +%s)
"$RD/qrenderdoc.exe" --python "$(cygpath -w "$1")"
code=$?
if [ "$code" != 0 ]; then
  RDC_STARTED=$started powershell.exe -NoProfile -Command '
    $since = [DateTimeOffset]::FromUnixTimeSeconds($env:RDC_STARTED).LocalDateTime
    function Find-Left([string]$what) {
      Get-CimInstance Win32_Process | Where-Object {
        $_.Name -match "renderdoc" -and $_.CreationDate -ge $since -and $_.CommandLine -match $what }
    }
    $until = (Get-Date).AddSeconds(10)
    while (-not ($window = Find-Left "--crash ") -and (Get-Date) -lt $until) { Start-Sleep -Milliseconds 500 }
    if ($window) {
      Find-Left "--crash |crashhandle" | ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction Ignore }
      "RenderDoc crashed on this capture: its crash report window is closed again"
    }' >&2
fi
exit "$code"
