# Read-only: records which window opens for Quick Settings. Changes nothing.
Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class Win {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int max);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr h);
}
"@

$out = Join-Path $PSScriptRoot "flyout_info.txt"
$os = Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion"
"Windows $($os.DisplayVersion) build $($os.CurrentBuild).$($os.UBR)" | Tee-Object -FilePath $out

Write-Host "In the next 20 seconds: press Win+A and wait, then Esc. Then click the tray ^ arrow and wait."
$last = [IntPtr]::Zero
for ($i = 0; $i -lt 100; $i++) {
    Start-Sleep -Milliseconds 200
    $h = [Win]::GetForegroundWindow()
    if ($h -eq $last -or $h -eq [IntPtr]::Zero) { continue }
    Start-Sleep -Milliseconds 400   # let the open animation finish
    $last = $h
    $cls = New-Object System.Text.StringBuilder 256
    [void][Win]::GetClassName($h, $cls, 256)
    $procId = [uint32]0
    [void][Win]::GetWindowThreadProcessId($h, [ref]$procId)
    $r = New-Object Win+RECT
    [void][Win]::GetWindowRect($h, [ref]$r)
    $name = (Get-Process -Id $procId -ErrorAction SilentlyContinue).ProcessName
    "process=$name class=$cls rect=$($r.Left),$($r.Top),$($r.Right),$($r.Bottom) dpi=$([Win]::GetDpiForWindow($h))" |
        Tee-Object -FilePath $out -Append
}
Write-Host "Done. Send this file: $out"
