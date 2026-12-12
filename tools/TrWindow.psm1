# Shared window and capture helpers for the two TR launchers.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$runDir = Join-Path $root 'build\ab'
if (-not ('TrWindow' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class TrWindow {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct MONITORINFOEX { public int cbSize; public RECT rcMonitor; public RECT rcWork; public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szDevice; }
    public class Monitor { public string Device; public bool Primary; public int X, Y, Width, Height; }
    delegate bool MonitorEnumProc(IntPtr h, IntPtr dc, IntPtr r, IntPtr p);
    delegate bool WindowEnumProc(IntPtr h, IntPtr p);
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr v);
    [DllImport("user32.dll")] static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr clip, MonitorEnumProc f, IntPtr p);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool GetMonitorInfoW(IntPtr h, ref MONITORINFOEX mi);
    [DllImport("user32.dll")] static extern bool EnumWindows(WindowEnumProc f, IntPtr p);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr h, uint cmd);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr h, int cmd);
    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] static extern IntPtr GetWindowLongPtr(IntPtr h, int i);
    [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW")] static extern IntPtr SetWindowLongPtr(IntPtr h, int i, IntPtr v);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int w, int hh, uint f);

    public static void DpiAware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); }  // per monitor v2: real pixels

    public static List<Monitor> Monitors() {
        var list = new List<Monitor>();
        EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (h, dc, r, p) => {
            var mi = new MONITORINFOEX(); mi.cbSize = Marshal.SizeOf(typeof(MONITORINFOEX));
            if (GetMonitorInfoW(h, ref mi))
                list.Add(new Monitor { Device = mi.szDevice, Primary = (mi.dwFlags & 1) != 0, X = mi.rcMonitor.Left, Y = mi.rcMonitor.Top,
                                       Width = mi.rcMonitor.Right - mi.rcMonitor.Left, Height = mi.rcMonitor.Bottom - mi.rcMonitor.Top });
            return true;
        }, IntPtr.Zero);
        list.Sort((a, b) => a.X != b.X ? a.X.CompareTo(b.X) : a.Y.CompareTo(b.Y));
        return list;
    }

    // The process's largest visible top-level window without an owner: the game window, not a splash or a message box.
    public static IntPtr MainWindow(int pid) {
        IntPtr best = IntPtr.Zero; long bestArea = 0;
        EnumWindows((h, p) => {
            uint wp; GetWindowThreadProcessId(h, out wp);
            if (wp != (uint)pid || !IsWindowVisible(h) || GetWindow(h, 4 /*GW_OWNER*/) != IntPtr.Zero) return true;
            RECT r; GetWindowRect(h, out r);
            long area = (long)(r.Right - r.Left) * (r.Bottom - r.Top);
            if (area > bestArea || best == IntPtr.Zero) { best = h; bestArea = area; }
            return true;
        }, IntPtr.Zero);
        return best;
    }

    // Borderless over the monitor. True when the window had to be changed.
    public static bool Place(IntPtr h, Monitor m) {
        const int GWL_STYLE = -16, GWL_EXSTYLE = -20;
        const long FRAME = 0x00C00000L | 0x00040000L | 0x00020000L | 0x00010000L;  // caption, thick frame, minimize, maximize box
        const long EXFRAME = 0x00000001L | 0x00000200L | 0x00020000L;              // dlg modal frame, client edge, static edge
        if (IsIconic(h)) ShowWindow(h, 9 /*SW_RESTORE*/);
        long style = GetWindowLongPtr(h, GWL_STYLE).ToInt64(), ex = GetWindowLongPtr(h, GWL_EXSTYLE).ToInt64();
        RECT r; GetWindowRect(h, out r);
        bool styled = (style & FRAME) != 0 || (ex & EXFRAME) != 0;
        bool placed = r.Left == m.X && r.Top == m.Y && r.Right - r.Left == m.Width && r.Bottom - r.Top == m.Height;
        if (!styled && placed) return false;
        if (styled) {
            SetWindowLongPtr(h, GWL_STYLE, new IntPtr((style & ~FRAME) | 0x80000000L /*WS_POPUP*/));
            SetWindowLongPtr(h, GWL_EXSTYLE, new IntPtr(ex & ~EXFRAME));
        }
        SetWindowPos(h, IntPtr.Zero, m.X, m.Y, m.Width, m.Height, 0x0004 | 0x0010 | 0x0020 /*NOZORDER|NOACTIVATE|FRAMECHANGED*/);
        return true;
    }
}
'@
}
[TrWindow]::DpiAware()
$monitors = [TrWindow]::Monitors()

function Show-Monitors {
    for ($i = 0; $i -lt $monitors.Count; $i++) {
        $m = $monitors[$i]
        Write-Host ("  {0}  {1,-14} {2}x{3} at ({4},{5}){6}" -f ($i + 1), $m.Device, $m.Width, $m.Height, $m.X, $m.Y, $(if ($m.Primary) { '  primary' } else { '' }))
    }
}
function Get-Monitor([int]$n, [string]$what) {
    if ($n -lt 1 -or $n -gt $monitors.Count) { Write-Host 'Monitors, left to right:'; Show-Monitors; throw "-${what} ${n}: there are $($monitors.Count) monitors" }
    $monitors[$n - 1]
}
function Get-GameProcess([string]$name) {
    @(Get-Process $name -ErrorAction SilentlyContinue | Where-Object { [TrWindow]::MainWindow($_.Id) -ne [IntPtr]::Zero })
}


function Resolve-TrDirectory([string]$FocDir, [string]$ModId) {
    if (-not $FocDir) { $FocDir = $env:ALAMO_FOC_DATA }
    if (-not $FocDir) {
        $local = Join-Path $root 'dev.local.cmd'
        if (Test-Path $local) {
            $m = Select-String -Path $local -Pattern 'ALAMO_FOC_DATA=([^"]+)"' | Select-Object -First 1
            if ($m) { $FocDir = $m.Matches[0].Groups[1].Value }
        }
    }


    if (-not $FocDir) { throw 'Set ALAMO_FOC_DATA in dev.local.cmd or pass -FocDir.' }
    $library = (Resolve-Path (Join-Path $FocDir '..\..\..')).Path
    $data = Join-Path $library "workshop\content\32470\$ModId\Data"
    if (-not (Test-Path -LiteralPath $data)) { throw "Missing workshop data at $data" }
    (Resolve-Path -LiteralPath $FocDir).Path
}

function Save-TrFrame($game, $name, $label, $interval, $count, $dir) {
    Add-Type -AssemblyName System.Drawing
    if (-not $dir) { $dir = Join-Path $runDir 'shots' }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $suffix = if ($label) { '_' + ($label -replace '[^\w\-]+', '-') } else { '' }
    $taken = 0
    do {
        $time = Get-Date
        $h = [TrWindow]::MainWindow($game.Id)
        $r = New-Object TrWindow+RECT
        if ($game.HasExited -or $h -eq [IntPtr]::Zero -or [TrWindow]::IsIconic($h) -or
            -not [TrWindow]::GetWindowRect($h, [ref]$r)) { throw "No visible $name game window" }
        $file = Join-Path $dir "$($time.ToString('yyyyMMdd-HHmmss-fff'))$suffix`_$name.png"
        $frame = New-Object System.Drawing.Bitmap ($r.Right - $r.Left), ($r.Bottom - $r.Top)
        try {
            $graphics = [System.Drawing.Graphics]::FromImage($frame)
            try { $graphics.CopyFromScreen($r.Left, $r.Top, 0, 0, $frame.Size) }
            finally { $graphics.Dispose() }
            $frame.Save($file, [System.Drawing.Imaging.ImageFormat]::Png)
            $entry = [ordered]@{ time = $time.ToString('o'); label = $label; files = @{ $name = $file } }
            $entry[$name] = @{ pid = $game.Id; x = $r.Left; y = $r.Top; width = $frame.Width; height = $frame.Height }
            Add-Content -Path (Join-Path $dir 'snaps.jsonl') -Value ($entry | ConvertTo-Json -Compress -Depth 4) -Encoding UTF8
            Write-Output $file
        } finally { $frame.Dispose() }
        $taken++
        if ($interval -le 0 -or ($count -gt 0 -and $taken -ge $count)) { break }
        $delay = ($time.AddSeconds($interval) - (Get-Date)).TotalMilliseconds
        if ($delay -gt 0) { Start-Sleep -Milliseconds ([int]$delay) }
    } while ($true)
}

function Invoke-TrSession([string]$name, [string]$processName, [hashtable]$options, [scriptblock]$launch) {
    if ($options.List) { Show-Monitors; return }
    $record = Join-Path $runDir "$name-session.json"
    $owned = $null
    if (Test-Path $record) {
        $saved = Get-Content -Raw $record | ConvertFrom-Json
        $p = Get-Process -Id $saved.pid -ErrorAction SilentlyContinue
        if ($p -and $p.ProcessName -eq $processName -and $p.StartTime.Ticks -eq $saved.ticks) { $owned = $p }
    }
    $running = @(Get-GameProcess $processName)
    if ($options.Status) {
        [ordered]@{ game=$name; windows=@($running | ForEach-Object Id); launchedPid=$owned.Id } | ConvertTo-Json
        return
    }
    if ($options.Stop -or $options.Restart) {
        if ($owned) {
            if (-not $owned.CloseMainWindow() -or -not $owned.WaitForExit(15000)) {
                throw "Close the $name game window before continuing."
            }
        } elseif ($running.Count) { throw "The running $name game was started elsewhere. Close it manually." }
        if ($options.Stop) { return }
        $running = @(Get-GameProcess $processName)
    }
    if ($options.Snap -or $options.Attach) {
        if ($running.Count -ne 1) { throw "Expected one visible $name game, found $($running.Count)" }
        $game = $running[0]
        if ($options.Snap) {
            Save-TrFrame $game $name $options.SnapLabel $options.SnapEvery $options.SnapCount $options.SnapDir
            return
        }
    } elseif ($owned -or $running.Count) { throw "$name is already running. Use -Attach or -Snap." }
    $monitor = Get-Monitor $options.Monitor 'Monitor'
    if (-not $options.Attach) {
        New-Item -ItemType Directory -Force $runDir | Out-Null
        $game = & $launch $monitor $runDir
        @{ pid=$game.Id; ticks=$game.StartTime.Ticks } | ConvertTo-Json | Set-Content -Encoding UTF8 $record
    }
    Write-Host "$name pid $($game.Id), $($monitor.Width)x$($monitor.Height)"
    $deadline = (Get-Date).AddSeconds($options.TimeoutSec)
    $until = $null
    do {
        if ($game.HasExited) { throw "$name exited during startup" }
        $h = [TrWindow]::MainWindow($game.Id)
        if ($h -ne [IntPtr]::Zero) {
            if (-not $until) { $until = (Get-Date).AddSeconds($options.SettleSec) }
            [void][TrWindow]::Place($h, $monitor)
        } elseif ((Get-Date) -gt $deadline) { throw "Timed out waiting for $name" }
        Start-Sleep -Milliseconds 500
    } until ($until -and (Get-Date) -ge $until)
    if ($options.Wait) { $game.WaitForExit() }
}
Export-ModuleMember -Function Invoke-TrSession,Resolve-TrDirectory
