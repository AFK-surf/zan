param([Parameter(Mandatory)][string]$Dir,[Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9_-]+$')][string]$Label)
$ErrorActionPreference='Stop'
$launch=Get-Content -Raw "$Dir\launch.json" | ConvertFrom-Json
$p=Get-Process -Id $launch.BrowserPID
if($p.Path -ne $launch.Exe){throw 'Candidate process mismatch'}
Add-Type -AssemblyName System.Drawing
if (-not ('ZanLabWindow' -as [type])) {
Add-Type @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public class ZanLabWindow {
 public delegate bool EnumProc(IntPtr h, IntPtr arg);
 [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left,Top,Right,Bottom; }
 [DllImport("user32")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
 [DllImport("user32")] public static extern IntPtr GetForegroundWindow();
 [DllImport("user32")] public static extern bool EnumChildWindows(IntPtr p,EnumProc cb,IntPtr arg);
 [DllImport("user32")] public static extern bool IsWindowVisible(IntPtr h);
 [DllImport("user32")] public static extern bool GetWindowRect(IntPtr h,out Rect r);
 [DllImport("user32")] public static extern uint GetDpiForWindow(IntPtr h);
 [DllImport("user32",CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr h,StringBuilder s,int n);
}
'@
}
$old=[ZanLabWindow]::SetThreadDpiAwarenessContext([intptr](-4))
try {
  Start-Sleep -Seconds 3
  $p.Refresh(); $hwnd=$p.MainWindowHandle
  if($hwnd -eq 0 -or [ZanLabWindow]::GetForegroundWindow() -ne $hwnd){throw 'Bring the candidate browser to foreground during countdown'}
  function RectInfo($h) {
    $rect=New-Object ZanLabWindow+Rect
    if(-not [ZanLabWindow]::GetWindowRect($h,[ref]$rect)){throw 'GetWindowRect failed'}
    $name=New-Object System.Text.StringBuilder 128
    [void][ZanLabWindow]::GetClassName($h,$name,128)
    [pscustomobject]@{Handle=$h.ToInt64();Class=$name.ToString();DPI=[ZanLabWindow]::GetDpiForWindow($h);Visible=[ZanLabWindow]::IsWindowVisible($h);L=$rect.Left;T=$rect.Top;R=$rect.Right;B=$rect.Bottom}
  }
  $parent=RectInfo $hwnd
  $windows=New-Object 'System.Collections.Generic.List[object]'
  $windows.Add($parent)
  $cb=[ZanLabWindow+EnumProc]{param($child,$arg) $windows.Add((RectInfo $child));return $true}
  [void][ZanLabWindow]::EnumChildWindows($hwnd,$cb,[intptr]::Zero)
  $prefix=Join-Path $Dir $Label
  if(Test-Path "$prefix.json"){throw 'Use a new label'}
  $windows|ConvertTo-Json|Set-Content "$prefix.json"
  $bmp=New-Object Drawing.Bitmap ($parent.R-$parent.L),($parent.B-$parent.T)
  $g=[Drawing.Graphics]::FromImage($bmp)
  try {
    $g.CopyFromScreen($parent.L,$parent.T,0,0,$bmp.Size)
    $bmp.Save("$prefix.png",[Drawing.Imaging.ImageFormat]::Png)
  } finally {$g.Dispose();$bmp.Dispose()}
} finally {if ($old -ne 0){[void][ZanLabWindow]::SetThreadDpiAwarenessContext($old)}}
