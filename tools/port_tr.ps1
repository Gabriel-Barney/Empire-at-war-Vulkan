<#
.SYNOPSIS
Launch port with Thrawn's Revenge or capture its visible window.
.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tools\port_tr.ps1 -Monitor 1
.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tools\port_tr.ps1 -Snap -SnapLabel menu -SnapEvery 1 -SnapCount 5
#>
param(
    [string]$FocDir,
    [ValidatePattern('^\d+$')][string]$ModId = '1125571106',
    [string[]]$ExtraArgs = @(),
    [int]$Monitor = 1,
    [ValidateRange(100, 500)][int]$UiScale,
    [int]$TimeoutSec = 180,
    [int]$SettleSec = 15,
    [switch]$List, [switch]$Wait, [switch]$Restart, [switch]$Attach,
    [switch]$Status, [switch]$Stop, [switch]$Snap,
    [string]$SnapLabel, [string]$SnapDir,
    [double]$SnapEvery = 0, [int]$SnapCount = 0,
    [string]$PortExe, [ValidateSet('off','device','null')][string]$PortAudio
)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'TrWindow.psm1')
$options = @{} + $PSBoundParameters
$options.Monitor = $Monitor
$options.TimeoutSec = $TimeoutSec
$options.SettleSec = $SettleSec
Invoke-TrSession 'port' 'alamo_game' $options {
    param($display, $dir)
    $folder = Resolve-TrDirectory $FocDir
    $exe = if ($PortExe) { (Resolve-Path $PortExe).Path } else { Join-Path $dir '..\bin\alamo_game.exe' }
    if (-not (Test-Path $exe)) { throw 'Build the port with dev.cmd build alamo_game first.' }
    $profilePath = Join-Path $dir 'video_options.txt'
    $saved = Join-Path $env:LOCALAPPDATA 'alamo\video_options.txt'
    $lines = @()
    if (Test-Path $saved) {
        $lines = @(Get-Content $saved | Where-Object { $_ -notmatch '^\s*(width|height|refresh_hz|window_mode|windowed)\s*=' })
    }
    if ($UiScale) {
        $lines = @($lines | Where-Object { $_ -notmatch '^\s*ui_scale\s*=' })
        $lines += "ui_scale=$UiScale"
    }
    $lines += "width=$($display.Width)", "height=$($display.Height)", 'window_mode=borderless'
    [System.IO.File]::WriteAllLines($profilePath, [string[]]$lines)
    $flags = @('--game', $folder, "STEAMMOD=$ModId", '--video-options', $profilePath)
    if ($PortAudio) { $flags += '--audio', $PortAudio }
    # Match Play.exe's CREATE_NO_WINDOW and keep the log open after this script exits.
    $log = Join-Path $dir "port-$(Get-Date -Format yyyyMMdd-HHmmss-fff).log"
    $launchGame = @'
import os, subprocess, sys
with open(sys.argv[1], 'wb') as log:
    game = subprocess.Popen(sys.argv[2:], cwd=os.path.dirname(sys.argv[2]),
                            stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                            creationflags=subprocess.CREATE_NO_WINDOW)
    print(game.pid)
'@
    $python = Join-Path $PSScriptRoot '..\toolchain\venv\Scripts\python.exe'
    if (-not (Test-Path -LiteralPath $python)) { $python = 'python' }
    $gameId = & $python -I -c $launchGame $log $exe @flags @ExtraArgs
    if ($LASTEXITCODE -ne 0) { throw 'Could not start alamo_game.exe' }
    Write-Host "Port log: $log"
    Get-Process -Id $gameId
}
