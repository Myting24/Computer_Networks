$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
$routerExe = (Get-ChildItem $root -Recurse -Filter "Router.exe" -ErrorAction SilentlyContinue |
              Select-Object -First 1).FullName

Add-Type @"
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class RA {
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
[void][RA]::SetProcessDPIAware()

Get-Process Router -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400
Start-Process -FilePath $routerExe | Out-Null
Start-Sleep -Seconds 2

$hwnd = [IntPtr]::Zero
$cb = [RA+EnumProc]{ param($h, $l)
  $t = New-Object System.Text.StringBuilder 256
  [void][RA]::GetWindowTextW($h, $t, 256)
  if ($t.ToString() -eq "Router") { $script:hwnd = $h }
  return $true }
[void][RA]::EnumWindows($cb, [IntPtr]::Zero)
if ($hwnd -eq [IntPtr]::Zero) { "no router window"; exit 1 }
"router hwnd = $hwnd"

$script:ctls = New-Object System.Collections.ArrayList
$cbb = [RA+EnumProc]{ param($h, $l)
  $cn = New-Object System.Text.StringBuilder 128
  [void][RA]::GetClassNameW($h, $cn, 128)
  $t = New-Object System.Text.StringBuilder 512
  [void][RA]::GetWindowTextW($h, $t, 512)
  $r = New-Object RA+RECT
  [void][RA]::GetWindowRect($h, [ref]$r)
  $obj = [pscustomobject]@{
    Hwnd = $h; Class = $cn.ToString(); Id = [RA]::GetDlgCtrlID($h); Text = $t.ToString()
    Left = $r.Left; Top = $r.Top; Right = $r.Right; Bottom = $r.Bottom
  }
  [void]$script:ctls.Add($obj)
  return $true }
[void][RA]::EnumChildWindows($hwnd, $cbb, [IntPtr]::Zero)
"controls = " + $script:ctls.Count

function Get-InputFor([string]$label) {
  $lab = $script:ctls | Where-Object { $_.Text -eq $label -and $_.Class -eq "Static" } | Select-Object -First 1
  if ($null -eq $lab) { return $null }
  $script:ctls | Where-Object {
      ($_.Class -eq "Edit" -or $_.Class -eq "SysIPAddress32") -and
      $_.Left -ge ($lab.Right - 10) -and
      [math]::Abs((($_.Top + $_.Bottom) / 2) - (($lab.Top + $lab.Bottom) / 2)) -lt 24
    } | Sort-Object Left | Select-Object -First 1
}

function Set-TextFor([string]$label, [string]$value) {
  $ctl = Get-InputFor $label
  if ($null -eq $ctl) { "MISSING control for $label"; return }
  if ($ctl.Class -eq "SysIPAddress32") {
    $kids = New-Object System.Collections.ArrayList
    $kcb = [RA+EnumProc]{ param($h, $l)
      $r = New-Object RA+RECT
      [void][RA]::GetWindowRect($h, [ref]$r)
      [void]$script:ipKids.Add([pscustomobject]@{ H = $h; Left = $r.Left })
      return $true }
    $script:ipKids = New-Object System.Collections.ArrayList
    [void][RA]::EnumChildWindows($ctl.Hwnd, $kcb, [IntPtr]::Zero)
    $sorted = $script:ipKids | Sort-Object Left
    $parts = $value.Split('.')
    for ($i = 0; $i -lt 4 -and $i -lt $sorted.Count; ++$i) {
      [void][RA]::SetWindowTextW($sorted[$i].H, $parts[$i])
    }
    "SET IP $label = $value (parts=$($sorted.Count))"
  } else {
    [void][RA]::SetWindowTextW($ctl.Hwnd, $value)
    "SET $label = $value (hwnd=$($ctl.Hwnd))"
  }
}

Set-TextFor "路由器IP：" "127.0.0.1"
Set-TextFor "端口：" "34"
Set-TextFor "丢包率：" "5"
Set-TextFor "服务器IP：" "127.0.0.1"
Set-TextFor "服务器端口：" "56"
Set-TextFor "延时：" "3"

$btn = $script:ctls | Where-Object { $_.Class -eq "Button" -and $_.Text -eq "确定" } | Select-Object -First 1
if ($null -eq $btn) { "no 确定 button" } else {
  "click button hwnd=$($btn.Hwnd)"
  [void][RA]::SendMessageW($btn.Hwnd, 0x00F5, [IntPtr]::Zero, [IntPtr]::Zero)
}
Start-Sleep -Seconds 2

"=== 配置后各控件文本 ==="
foreach ($c in $script:ctls) {
  if ($c.Class -ne "Static") {
    $t = New-Object System.Text.StringBuilder 1024
    [void][RA]::GetWindowTextW($c.Hwnd, $t, 1024)
    if ($t.Length -gt 0) { "  " + $c.Class + " id=" + $c.Id + " -> " + $t.ToString().Replace("`r`n", " | ") }
  }
}
"router alive: " + (@(Get-Process Router -ErrorAction SilentlyContinue).Count)
