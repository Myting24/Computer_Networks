param(
  [string]$File = "test\test.bin",
  [int]$Window = 8,
  [int]$DropPercent = 0,
  [int]$Port = 9300,
  [string]$RecvFile = "",
  [int]$TimeoutSeconds = 60
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if ($RecvFile -eq "") { $RecvFile = "test\recv_${Window}_${DropPercent}.bin" }

$empty = "test\empty.txt"
Set-Content $empty -Value "" -Encoding ASCII
Remove-Item $RecvFile, "test\recv_run.log", "test\send_run.log" -ErrorAction SilentlyContinue

$exe = Join-Path $root "exe\rft.exe"
$recvArgs = @('-recv', (Join-Path $root $RecvFile), '-port', "$Port", '-window', "$Window")
if ($DropPercent -gt 0) { $recvArgs += @('-drop', "$DropPercent") }

$pr = Start-Process -FilePath $exe -ArgumentList $recvArgs -PassThru `
      -RedirectStandardOutput (Join-Path $root "test\recv_run.log") `
      -RedirectStandardInput (Join-Path $root $empty) -WindowStyle Hidden
Start-Sleep -Milliseconds 700

$ps = Start-Process -FilePath $exe -ArgumentList @('-send', (Join-Path $root $File), '-to', '127.0.0.1', '-port', "$Port", '-window', "$Window") -PassThru `
      -RedirectStandardOutput (Join-Path $root "test\send_run.log") `
      -RedirectStandardInput (Join-Path $root $empty) -WindowStyle Hidden

if (-not $ps.WaitForExit($TimeoutSeconds * 1000)) { $ps.Kill(); "SENDER TIMEOUT" }
if (-not $pr.WaitForExit(10000)) { $pr.Kill() }

"=== sender ==="
Get-Content (Join-Path $root "test\send_run.log") -Encoding UTF8
"=== receiver ==="
Get-Content (Join-Path $root "test\recv_run.log") -Encoding UTF8

$recvPath = Join-Path $root $RecvFile
if (Test-Path $recvPath) {
  $a = (Get-FileHash (Join-Path $root $File)).Hash
  $b = (Get-FileHash $recvPath).Hash
  "size: " + (Get-Item $recvPath).Length
  "identical: " + ($a -eq $b)
} else {
  "NO RECEIVED FILE"
}
