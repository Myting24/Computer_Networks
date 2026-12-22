param([switch]$DumpOnly)
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$routerExe = (Get-ChildItem $root -Recurse -Filter "Router.exe" -ErrorAction SilentlyContinue |
              Select-Object -First 1).FullName
"router exe: $routerExe"

Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RT {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool SetWindowTextW(IntPtr h, string text);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
  [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint msg, IntPtr w, IntPtr l);
}
"@

Get-Process Router -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400
$proc = Start-Process -FilePath $routerExe -PassThru
Start-Sleep -Seconds 2
"router alive: " + (-not $proc.HasExited)

$hwnd = [IntPtr]::Zero
$cb = [RT+EnumProc]{ param($h, $l)
  if ([RT]::IsWindowVisible($h)) {
    $t = New-Object System.Text.StringBuilder 256
    [void][RT]::GetWindowTextW($h, $t, 256)
    if ($t.ToString() -eq "Router") { $script:hwnd = $h }
  }
  return $true }
[void][RT]::EnumWindows($cb, [IntPtr]::Zero)
"router window: $hwnd"
if ($hwnd -eq [IntPtr]::Zero) { exit 1 }

$script:rows = @()
$script:handles = @{}
$cbb = [RT+EnumProc]{ param($h, $l)
  $cn = New-Object System.Text.StringBuilder 128
  [void][RT]::GetClassNameW($h, $cn, 128)
  $t = New-Object System.Text.StringBuilder 256
  [void][RT]::GetWindowTextW($h, $t, 256)
  $id = [RT]::GetDlgCtrlID($h)
  $script:rows += ("hwnd={0,-10} class={1,-46} id={2,-6} text=[{3}]" -f $h, $cn.ToString(), $id, $t.ToString())
  if ($cn.ToString() -like "*EDIT*") { $script:handles[$script:handles.Count] = $h }
  return $true }
[void][RT]::EnumChildWindows($hwnd, $cbb, [IntPtr]::Zero)
$script:rows
"edit count: " + $script:handles.Count
$script:handles.GetEnumerator() | Sort-Object Name | ForEach-Object { "edit[" + $_.Key + "] = " + $_.Value }
