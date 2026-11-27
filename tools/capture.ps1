# 调试小工具：把 csTimerShell 窗口内容截图到 _check.png（用于不了屏幕时自查渲染）
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

if (-not ('CapWin' -as [type])) {
Add-Type -ReferencedAssemblies System.Drawing.dll, System.Windows.Forms.dll -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
public class CapWin {
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  public static string Grab(IntPtr h, string path) {
    RECT r; if (!GetWindowRect(h, out r)) return "GetWindowRect failed";
    int w = r.Right - r.Left, ht = r.Bottom - r.Top;
    if (w <= 0 || ht <= 0) return "bad rect";
    using (var bmp = new Bitmap(w, ht)) {
      using (var g = Graphics.FromImage(bmp)) {
        IntPtr hdc = g.GetHdc();
        PrintWindow(h, hdc, 2);
        g.ReleaseHdc(hdc);
      }
      bmp.Save(path, ImageFormat.Png);
    }
    return w + "x" + ht;
  }
}
'@
}

$p = Get-Process csTimerShell -ErrorAction SilentlyContinue
if (-not $p) { Write-Output 'process missing'; exit 1 }
$out = Join-Path (Split-Path $PSScriptRoot -Parent) '_check.png'
$info = [CapWin]::Grab($p.MainWindowHandle, $out)
Write-Output ('saved: ' + $out + '  ' + $info)
