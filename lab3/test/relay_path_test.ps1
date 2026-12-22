param(
  [int]$LossPercent = 5,
  [int]$DelayMs = 3,
  [int]$Window = 8,
  [int]$ListenPort = 34,
  [int]$ServerPort = 56
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$exe = Join-Path $root "exe\rft.exe"
$empty = "test\empty.txt"
Set-Content $empty -Value "" -Encoding ASCII
Remove-Item "test\relay_recv.bin", "test\recv_relay.log", "test\send_relay.log", "test\relay.log" -ErrorAction SilentlyContinue

Get-Process ReliableConsole, powershell -ErrorAction SilentlyContinue |
  Where-Object { $_.Id -ne $PID } | ForEach-Object {
    if ($_.MainWindowTitle -match "relay") { $_.Kill() }
  }
Get-Process ReliableConsole -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep -Milliseconds 400

# 1) start the relay (acts like Router.exe: forwards client -> server, server -> client)
$relay = Start-Process powershell -ArgumentList @(
  "-NoProfile", "-ExecutionPolicy", "Bypass",
  "-File", (Join-Path $root "test\udp_relay.ps1"),
  "-ListenPort", "$ListenPort", "-ServerPort", "$ServerPort",
  "-LossPercent", "$LossPercent", "-DelayMs", "$DelayMs", "-Seconds", "40"
) -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $root "test\relay.log")
Start-Sleep -Milliseconds 800

# 2) receiver listens on ServerPort
$recv = Start-Process -FilePath $exe -ArgumentList @('-recv', (Join-Path $root "test\relay_recv.bin"), '-port', "$ServerPort", '-window', "$Window") `
        -PassThru -RedirectStandardOutput (Join-Path $root "test\recv_relay.log") `
        -RedirectStandardInput (Join-Path $root $empty) -WindowStyle Hidden
Start-Sleep -Milliseconds 800

# 3) sender sends to the relay port
$send = Start-Process -FilePath $exe -ArgumentList @('-send', (Join-Path $root "test\test.bin"), '-to', '127.0.0.1', '-port', "$ListenPort", '-window', "$Window") `
        -PassThru -RedirectStandardOutput (Join-Path $root "test\send_relay.log") `
        -RedirectStandardInput (Join-Path $root $empty) -WindowStyle Hidden

if (-not $send.WaitForExit(60000)) { $send.Kill(); "SENDER TIMEOUT" }
Start-Sleep -Milliseconds 1500
if (-not $recv.HasExited) { $recv.Kill() }
if (-not $relay.HasExited) { $relay.Kill() }

"=== sender ==="
Get-Content "test\send_relay.log" -Encoding UTF8 | Select-String -Pattern "开始发送|完成|失败|重传" | ForEach-Object { $_.Line }
"=== receiver ==="
Get-Content "test\recv_relay.log" -Encoding UTF8 | Select-String -Pattern "接收完成|失败|DATA" | ForEach-Object { $_.Line }
if (Test-Path "test\relay_recv.bin") {
  "size: " + (Get-Item "test\relay_recv.bin").Length
  "identical: " + ((Get-FileHash "test\test.bin").Hash -eq (Get-FileHash "test\relay_recv.bin").Hash)
}
