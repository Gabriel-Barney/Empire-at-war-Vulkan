<#
.SYNOPSIS
Launch retail with Thrawn's Revenge or capture its visible window.
.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tools\retail_tr.ps1 -Monitor 1
.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tools\retail_tr.ps1 -Snap -SnapLabel menu -SnapEvery 1 -SnapCount 5
#>
param(
    [string]$FocDir,
    [ValidatePattern('^\d+$')][string]$ModId = '1125571106',
    [string[]]$ExtraArgs = @(),
    [int]$Monitor = 1,
    [int]$TimeoutSec = 180,
    [int]$SettleSec = 15,
    [switch]$List, [switch]$Wait, [switch]$Restart, [switch]$Attach,
    [switch]$Status, [switch]$Stop, [switch]$Snap,
    [string]$SnapLabel, [string]$SnapDir,
    [double]$SnapEvery = 0, [int]$SnapCount = 0
)
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'TrWindow.psm1')
$options = @{} + $PSBoundParameters
$options.Monitor = $Monitor
$options.TimeoutSec = $TimeoutSec
$options.SettleSec = $SettleSec
Invoke-TrSession 'retail' 'StarWarsG' $options {
    param($display, $dir)
    $folder = Resolve-TrDirectory $FocDir $ModId
    $exe = Join-Path $folder 'StarWarsG.exe'
    if (-not (Test-Path $exe)) { throw "Missing $exe" }
    if (-not (Get-Process steam -ErrorAction SilentlyContinue)) {
        Start-Process 'steam://open/main' -WindowStyle Hidden
        $deadline = (Get-Date).AddSeconds(60)
        while (-not (Get-Process steam -ErrorAction SilentlyContinue)) {
            if ((Get-Date) -gt $deadline) { throw 'Steam did not start within 60 s' }
            Start-Sleep -Seconds 1
        }
        Start-Sleep -Seconds 10
    }
    # WMI lets the game see the desktop Steam session when the shell is packaged.
    $flags = @("STEAMMOD=$ModId", 'WINDOWED', "SCREENWIDTH=$($display.Width)", "SCREENHEIGHT=$($display.Height)") + $ExtraArgs
    $command = '"' + $exe + '" ' + ($flags -join ' ')
    $r = Invoke-CimMethod -ClassName Win32_Process -MethodName Create -Arguments @{ CommandLine=$command; CurrentDirectory=$folder }
    if ($r.ReturnValue -ne 0) { throw "Win32_Process.Create failed ($($r.ReturnValue))" }
    Get-Process -Id $r.ProcessId
}
