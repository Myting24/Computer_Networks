$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$routerExe = (Get-ChildItem $root -Recurse -Filter "Router.exe" -ErrorAction SilentlyContinue |
              Select-Object -First 1).FullName

Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RD {
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc cb, IntPtr l);
  public delegate bool EnumProc(IntPtr h, IntPtr l);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr p, EnumProc cb, IntPtr l);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern bool SetWindowTextW(IntPtr h, string t);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr h);
  [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
  public struct RECT { public int Left, Top, Right, Bottom; }
}
"@
[void][RD]::SetProcessDPIAware()

Get-Process Router -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 500
Start-Process -FilePath $routerExe | Out-Null
Start-Sleep -Seconds 2

$hwnd = [IntPtr]::Zero
$cb = [RD+EnumProc]{ param($h, $l)
  if ([RD]::GetWindowTextW($h, (New-Object System.Text.StringBuilder 256), 256) -ge 0) {
    $t = New-Object System.Text.StringBuilder 256
    [void][RD]::GetWindowTextW($h, $t, 256)
    if ($t.ToString() -eq "Router") { $script:hwnd = $h }
  }
  return $true }
[void][RD]::EnumWindows($cb, [IntPtr]::Zero)
if ($hwnd -eq [IntPtr]::Zero) { "no router window"; exit 1 }

# 收集所有子控件的类名、文本、位置
$items = New-Object System.Collections.ArrayList
$cbb = [RD+EnumProc]{ param($h, $l)
  $cn = New-Object System.Text.StringBuilder 128
  [void][RD]::GetClassNameW($h, $cn, 128)
  $t = New-Object System.Text.StringBuilder 256
  [void][RD]::GetWindowTextW($h, $t, 256)
  $r = New-Object RD+RECT
  [void][RD]::GetWindowRect($h, [ref]$r)
  [void]$script:items.Add([pscustomobject]@{
    Hwnd = $h; Class = $cn.ToString(); Text = $t.ToString();
    Left = $r.Left; Top = $r.Top; Right = $r.Right; Bottom = $r.Bottom;
  })
  return $true }
[void][RD]::EnumChildWindows($hwnd, $cbb, [IntPtr]::Zero)

function Find-Input([string]$label) {
  $lab = $items | Where-Object { $_.Text -eq $label -and $_.Class -eq "Static" } | Select-Object -First 1
  if ($null -eq $lab) { return $null }
  $cands = $items | Where-Object {
      ($_.Class -eq "Edit" -or $_.Class -eq "SysIPAddress32") -and
      $_.Left -ge $lab.Right - 8 -and
      [math]::Abs(($_.Top + $_.Bottom) / 2 - ($lab.Top + $lab.Bottom) / 2) -lt 20
    } | Sort-Object Left
  return ($cands | Select-Object -First 1)
}

$ipRouter = Find-Input "路由器IP："
$portRouter = Find-Input "端口："
$loss = Find-Input "丢包率："
$ipServer = Find-Input "服务器IP："
$portServer = Find-Input "服务器端口："
$delay = Find-Input "延时："

"路由器IP 控件: " + $ipRouter.Class + " " + $ipRouter.Hwnd
"端口 控件: " + $portRouter.Class + " " + $portRouter.Hwnd
"丢包率 控件: " + $loss.Class + " " + $loss.Hwnd
"服务器IP 控件: " + $ipServer.Class + " " + $ipServer.Hwnd
"服务器端口 控件: " + $portServer.Class + " " + $portServer.Hwnd
"延时 控件: " + $delay.Class + " " + $delay.Hwnd

function Set-IpControl($ipCtl, [string]$ip) {
  if ($null -eq $ipCtl) { return }
  if ($ipCtl.Class -eq "SysIPAddress32") {
    $parts = $ip.Split('.')
    $children = New-Object System.Collections.ArrayList
    $cb2 = [RD+EnumProc]{ param($h, $l)
      [void]$script:ipKids.Add($h); return $true }
    $script:ipKids = New-Object System.Collections.ArrayList
    [void][RD]::EnumChildWindows($ipCtl.Hwnd, $cb2, [IntPtr]::Zero)
    $sorted = $script:ipKids | ForEach-Object {
        $r = New-Object RD+RECT; [void][RD]::GetWindowRect($_, [ref]$r)
        [pscustomobject]@{ H = $_; Left = $r.Left }
      } | Sort-Object Left
    for ($i = 0; $i -lt 4 -and $i -lt $sorted.Count; ++$i) {
      [void][RD]::SetWindowTextW($sorted[$i].H, $parts[$i])
    }
  } else {
    [void][RD]::SetWindowTextW($ipCtl.Hwnd, $ip)
  }
}

Set-IpControl $ipRouter "127.0.0.1"
Set-IpControl $ipServer "127.0.0.1"
[void][RD]::SetWindowTextW($portRouter.Hwnd, "34")
[void][RD]::SetWindowTextW($loss.Hwnd, "5")
[void][RD]::SetWindowTextW($portServer.Hwnd, "56")
[void][RD]::SetWindowTextW($delay.Hwnd, "3")

# 点“确定”
$btn = $items | Where-Object { $_.Class -eq "Button" -and $_.Text -match "确" } | Select-Object -First 1
"按钮: " + $btn.Text + " " + $btn.Hwnd
[void][RD]::SendMessageW($btn.Hwnd, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero)  # BM_CLICK
Start-Sleep -Seconds 2

# 读日志
$log = $items | Where-Object { $_.Class -like "*RICHEDIT*" -or ($_.Class -eq "Edit" -and $_.Hwnd -ne $portRouter.Hwnd -and $_.Hwnd -ne $loss.Hwnd -and $_.Hwnd -ne $portServer.Hwnd -and $_.Hwnd -ne $delay.Hwnd) } | Select-Object -First 1
"日志控件: " + $log.Class + " " + $log.Hwnd
$t = New-Object System.Text.StringBuilder 4000
[void][RD]::SendMessageW($log.Hwnd, 0x000D, [IntPtr]4000, $t)   # WM_GETTEXT 需要指针，这里只做粗略读取
"日志内容(可能为空): " + $t.ToString()
