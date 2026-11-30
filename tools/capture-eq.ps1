param([string]$PortableDir, [string]$Output)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class CaptureEq {
    public delegate bool Callback(IntPtr wnd, IntPtr arg);
    [DllImport("user32")] public static extern bool EnumWindows(Callback f, IntPtr arg);
    [DllImport("user32")] public static extern uint GetWindowThreadProcessId(IntPtr wnd, out uint pid);
    [DllImport("user32", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr wnd, StringBuilder text, int n);
    [DllImport("user32")] public static extern bool IsWindowVisible(IntPtr wnd);
    [DllImport("user32")] public static extern bool SetForegroundWindow(IntPtr wnd);
    [DllImport("user32")] public static extern bool SetProcessDPIAware();
    [DllImport("dwmapi")] public static extern int DwmGetWindowAttribute(IntPtr wnd, int attribute, out Rect rect, int size);
    public struct Rect { public int Left, Top, Right, Bottom; }
    public static IntPtr Find(uint owner) {
        IntPtr result = IntPtr.Zero;
        EnumWindows((wnd, unused) => {
            uint pid;
            GetWindowThreadProcessId(wnd, out pid);
            if (pid != owner || !IsWindowVisible(wnd)) return true;
            var title = new StringBuilder(256);
            GetWindowText(wnd, title, title.Capacity);
            if (title.ToString().Contains("Audio EQ") || title.ToString().Contains("오디오 EQ")) {
                result = wnd;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return result;
    }
}
'@
[void][CaptureEq]::SetProcessDPIAware()
$exe = Join-Path $PortableDir 'SSCOnWindows.exe'
$process = Start-Process $exe -ArgumentList '--show-eq' -WorkingDirectory $PortableDir -PassThru
try {
    for ($i = 0; $i -lt 40; $i++) {
        $hwnd = [CaptureEq]::Find($process.Id)
        if ($hwnd -ne [IntPtr]::Zero) { break }
        if ($process.HasExited) { throw "WinUI exited before opening EQ. Exit code $($process.ExitCode)." }
        Start-Sleep -Milliseconds 500
    }
    if ($hwnd -eq [IntPtr]::Zero) { throw 'No interactive EQ window was available.' }
    [void][CaptureEq]::SetForegroundWindow($hwnd)
    Start-Sleep -Seconds 2
    $rect = New-Object CaptureEq+Rect
    if ([CaptureEq]::DwmGetWindowAttribute($hwnd, 9, [ref]$rect, 16) -ne 0) { throw 'EQ window bounds unavailable' }
    $size = New-Object Drawing.Size(($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top))
    $bitmap = New-Object Drawing.Bitmap($size.Width, $size.Height)
    try {
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        try { $graphics.CopyFromScreen($rect.Left, $rect.Top, 0, 0, $size) }
        finally { $graphics.Dispose() }
        if ($bitmap.GetPixel(15, 15) -eq $bitmap.GetPixel($size.Width / 2, $size.Height / 2) -and
            $bitmap.GetPixel(15, 15) -eq $bitmap.GetPixel($size.Width - 30, $size.Height - 30)) {
            throw 'The capture appears blank.'
        }
        $bitmap.Save($Output, [Drawing.Imaging.ImageFormat]::Png)
    } finally { $bitmap.Dispose() }
} finally {
    if (!$process.HasExited) { Stop-Process -Id $process.Id }
}
