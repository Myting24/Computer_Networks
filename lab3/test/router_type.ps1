$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$routerExe = (Get-ChildItem $root -Recurse -Filter "Router.exe" -ErrorAction SilentlyContinue |
              Select-Object -First 1).FullName

Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RU {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint flags, uint dx, uint dy, uint data, UIntPtr extra);
  [DllImport("user32.dll")] public static extern bool SetFocus(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, StringBuilder l);
  public struct RECT { public int Left, Top, Right, Bottom; }
  public static void Click(int x, int y) {
    SetCursorPos(x, y);
    System.Threading.Thread.Sleep(60);
    mouse_event(0x0002, 0, 0, 0, UIntPtr.Zero);
    System.Threading.Thread.Sleep(40);
    mouse_event(0x0004, 0, 0, 0, UIntPtr.Zero);
  }
  public static void ClickControl(IntPtr h) {
    RECT r; GetWindowRect(h, out r);
    Click((r.Left + r.Right) / 2, (r.Top + r.Bottom) / 2);
  }
}
"@
[void][RU]::SetProcessDPIAware()
Add-Type -AssemblyName System.Windows.Forms

Get-Process Router -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500
Start-Process -FilePath $routerExe | Out-Null
Start-Sleep -Seconds 2

$hwnd = [IntPtr]::Zero
$cb = [RU+EnumProc]{ param($h, $l)
  $t = New-Object System.Text.StringBuilder 256
  [void][RU]::GetWindowTextW($h, $t, 256)
  if ($t.ToString() -eq "Router") { $script:hwnd = $h }
  return $true }
[void][RU]::EnumWindows($cb, [IntPtr]::Zero)
"hwnd = $hwnd"
[void][RU]::SetForegroundWindow($hwnd)
Start-Sleep -Milliseconds 300

function TypeIntoControl($id, [string]$text) {
  $h = (New-Object -ComObject Shell.Application) # dummy
  $ctl = [RU]::GetDlgItem($hwnd, $id)
  [void][RU]::SetFocus($ctl)
  [void][RU]::ClickControl($ctl)
  Start-Sleep -Milliseconds 120
  [System.Windows.Forms.SendKeys]::SendWait("^a")
  Start-Sleep -Milliseconds 60
  [System.Windows.Forms.SendKeys]::SendWait($text)
  Start-Sleep -Milliseconds 100
}

# 鏁板瓧瀛楁锛氫涪鍖呯巼 1001銆佸欢鏃?1002銆佹湇鍔″櫒绔彛 1003銆佺鍙?1005
TypeIntoControl 1001 "5"
TypeIntoControl 1002 "3"
TypeIntoControl 1003 "56"
TypeIntoControl 1005 "34"

# 涓や釜 IP 鎺т欢锛氱偣绗竴涓瓙瀛楁锛岃緭鍏ュ畬鏁?IP
foreach ($id in 1007, 1008) {
  $ipCtl = [RU]::GetDlgItem($hwnd, $id)
  $script:kids = New-Object System.Collections.ArrayList
  $kcb = [RU+EnumProc]{ param($h, $l)
    [void]$script:kids.Add($h); return $true }
  [void][RU]::EnumChildWindows($ipCtl, $kcb, [IntPtr]::Zero)
  $sorted = $script:kids | ForEach-Object {
      $r = New-Object RU+RECT; [void][RU]::GetWindowRect($_, [ref]$r)
      [pscustomobject]@{ H = $_; L = $r.Left } } | Sort-Object L
  $first = $sorted[0].H
  [void][RU]::SetFocus($first)
  [void][RU]::ClickControl($first)
  Start-Sleep -Milliseconds 120
  if ($id -eq 1007) { [System.Windows.Forms.SendKeys]::SendWait("127.0.0.2") }
  else { [System.Windows.Forms.SendKeys]::SendWait("127.0.0.1") }
  Start-Sleep -Milliseconds 150
}

# 鐐光€滅‘瀹氣€?$btn = [RU]::GetDlgItem($hwnd, 1)
[void][RU]::ClickControl($btn)
Start-Sleep -Seconds 2

# 璇绘棩蹇?$log = [RU]::GetDlgItem($hwnd, 1004)
$sb = New-Object System.Text.StringBuilder 4000
[void][RU]::SendMessageW($log, 0x000D, [IntPtr]4000, $sb) 2>$null
$rp = Get-Process Router -ErrorAction SilentlyContinue
"alive: " + (@($rp).Count)
if ($rp) { Get-NetUDPEndpoint -OwningProcess $rp.Id -ErrorAction SilentlyContinue | Select-Object LocalAddress,LocalPort | Format-Table -AutoSize }
"=== controls values ==="
foreach ($id in 1001,1002,1003,1005,1007,1008) {
  $c = [RU]::GetDlgItem($hwnd, $id)
  $t = New-Object System.Text.StringBuilder 64
  [void][RU]::GetWindowTextW($c, $t, 64)
  "  $id = [" + $t.ToString() + "]"
}
