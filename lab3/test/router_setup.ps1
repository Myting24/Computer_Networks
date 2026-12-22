$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$routerExe = (Get-ChildItem $root -Recurse -Filter "Router.exe" | Select-Object -First 1).FullName

Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RB {
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr h, int id);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool SetWindowTextW(IntPtr h, string t);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
}
"@

Get-Process Router -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500
Start-Process -FilePath $routerExe | Out-Null
Start-Sleep -Seconds 2

$hwnd = [IntPtr]::Zero
$cb = [RB+EnumProc]{ param($h, $l)
  $t = New-Object System.Text.StringBuilder 256
  [void][RB]::GetWindowTextW($h, $t, 256)
  if ($t.ToString() -eq "Router") { $script:hwnd = $h }
  return $true }
[void][RB]::EnumWindows($cb, [IntPtr]::Zero)
if ($hwnd -eq [IntPtr]::Zero) { "no router window"; exit 1 }

# 丢包率 1001，延时 1002，服务器端口 1003，端口 1005
[void][RB]::SetWindowTextW([RB]::GetDlgItem($hwnd, 1001), "5")
[void][RB]::SetWindowTextW([RB]::GetDlgItem($hwnd, 1002), "3")
[void][RB]::SetWindowTextW([RB]::GetDlgItem($hwnd, 1003), "56")
[void][RB]::SetWindowTextW([RB]::GetDlgItem($hwnd, 1005), "34")

# 两个 IP 控件：分别把 4 个子编辑框写成 127 0 0 1
Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RC {
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool SetWindowTextW(IntPtr h, string t);
  public struct RECT { public int Left, Top, Right, Bottom; }
}
"@
function Set-IpParts($ipHwnd) {
  $script:kids = New-Object System.Collections.ArrayList
  $kcb = [RC+EnumProc]{ param($h, $l)
    $r = New-Object RC+RECT
    [void][RC]::GetWindowRect($h, [ref]$r)
    [void]$script:kids.Add([pscustomobject]@{ H = $h; Left = $r.Left })
    return $true }
  [void][RC]::EnumChildWindows($ipHwnd, $kcb, [IntPtr]::Zero)
  $sorted = $script:kids | Sort-Object Left
  $parts = @("127", "0", "0", "1")
  for ($i = 0; $i -lt 4 -and $i -lt $sorted.Count; ++$i) {
    [void][RC]::SetWindowTextW($sorted[$i].H, $parts[$i])
  }
}
Set-IpParts ([RB]::GetDlgItem($hwnd, 1007))
Set-IpParts ([RB]::GetDlgItem($hwnd, 1008))

$btn = [RB]::GetDlgItem($hwnd, 1)
"button hwnd = $btn"
[void][RB]::SendMessageW($btn, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero)   # BM_CLICK
Start-Sleep -Seconds 2

$rp = Get-Process Router -ErrorAction SilentlyContinue
"router alive: " + (@($rp).Count)
if ($rp) {
  "=== UDP endpoints ==="
  Get-NetUDPEndpoint -OwningProcess $rp.Id -ErrorAction SilentlyContinue |
    Select-Object LocalAddress, LocalPort | Format-Table -AutoSize
  "=== values ==="
  foreach ($id in 1001,1002,1003,1004,1005) {
    $c = [RB]::GetDlgItem($hwnd, $id)
    $t = New-Object System.Text.StringBuilder 64
    [void][RB]::GetWindowTextW($c, $t, 64)
    "  edit $id = [" + $t.ToString() + "]"
  }
}
