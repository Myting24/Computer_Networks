$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$routerExe = (Get-ChildItem $root -Recurse -Filter "Router.exe" -ErrorAction SilentlyContinue |
              Select-Object -First 1).FullName

Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RV {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll")] public static extern bool SetFocus(IntPtr h);
  public struct RECT { public int Left, Top, Right, Bottom; }
  public static void ClickAt(int x, int y) {
    SetCursorPos(x, y);
    System.Threading.Thread.Sleep(80);
    mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
    System.Threading.Thread.Sleep(50);
    mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
    System.Threading.Thread.Sleep(80);
  }
  public static void ClickControl(IntPtr h) {
    RECT r; GetWindowRect(h, out r);
    ClickAt((r.Left + r.Right) / 2, (r.Top + r.Bottom) / 2);
  }
}
"@
[RV]::SetProcessDPIAware() | Out-Null
Add-Type -AssemblyName System.Windows.Forms

Get-Process Router -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500
Start-Process -FilePath $routerExe | Out-Null
Start-Sleep -Seconds 2

$hwnd = [IntPtr]::Zero
$cb = [RV+EnumProc]{ param($h, $l)
  $t = New-Object System.Text.StringBuilder 256
  [RV]::GetWindowTextW($h, $t, 256) | Out-Null
  if ($t.ToString() -eq "Router") { $script:hwnd = $h }
  return $true }
[RV]::EnumWindows($cb, [IntPtr]::Zero) | Out-Null
"hwnd = $hwnd"
[RV]::SetForegroundWindow($hwnd) | Out-Null
Start-Sleep -Milliseconds 400

function TypeInto([int]$id, [string]$text) {
  $ctl = [RV]::GetDlgItem($hwnd, $id)
  [RV]::SetFocus($ctl) | Out-Null
  [RV]::ClickControl($ctl)
  Start-Sleep -Milliseconds 150
  [System.Windows.Forms.SendKeys]::SendWait("^a")
  Start-Sleep -Milliseconds 80
  [System.Windows.Forms.SendKeys]::SendWait($text)
  Start-Sleep -Milliseconds 150
}

TypeInto 1001 "5"
TypeInto 1002 "3"
TypeInto 1003 "56"
TypeInto 1005 "34"

foreach ($id in 1007, 1008) {
  $ipCtl = [RV]::GetDlgItem($hwnd, $id)
  $script:kids = New-Object System.Collections.ArrayList
  $kcb = [RV+EnumProc]{ param($h, $l)
    [void]$script:kids.Add($h); return $true }
  [RV]::EnumChildWindows($ipCtl, $kcb, [IntPtr]::Zero) | Out-Null
  $sorted = @($script:kids | ForEach-Object {
      $r = New-Object RV+RECT; [RV]::GetWindowRect($_, [ref]$r) | Out-Null
      [pscustomobject]@{ H = $_; L = $r.Left } } | Sort-Object L)
  $first = $sorted[0].H
  [RV]::SetFocus($first) | Out-Null
  [RV]::ClickControl($first)
  Start-Sleep -Milliseconds 150
  if ($id -eq 1007) { [System.Windows.Forms.SendKeys]::SendWait("127.0.0.2") }
  else { [System.Windows.Forms.SendKeys]::SendWait("127.0.0.1") }
  Start-Sleep -Milliseconds 200
}

$btn = [RV]::GetDlgItem($hwnd, 1)
[RV]::ClickControl($btn)
Start-Sleep -Seconds 2

$rp = Get-Process Router -ErrorAction SilentlyContinue
"alive: " + (@($rp).Count)
if ($rp) { Get-NetUDPEndpoint -OwningProcess $rp.Id -ErrorAction SilentlyContinue | Select-Object LocalAddress,LocalPort | Format-Table -AutoSize }
foreach ($id in 1001,1002,1003,1005,1007,1008) {
  $c = [RV]::GetDlgItem($hwnd, $id)
  $t = New-Object System.Text.StringBuilder 64
  [RV]::GetWindowTextW($c, $t, 64) | Out-Null
  "  $id = [" + $t.ToString() + "]"
}
