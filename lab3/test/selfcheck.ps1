$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$exe = Join-Path $root "exe\rft.exe"
$empty = Join-Path $root "test\empty.txt"
Set-Content $empty -Value "" -Encoding ASCII
$script:results = @()

function Start-Receiver([string]$outFile, [int]$port, [int]$window, [string]$extra) {
  $args = @('-recv', (Join-Path $root $outFile), '-port', "$port", '-window', "$window")
  if ($extra) { $args += $extra.Split(' ') }
  Start-Process -FilePath $exe -ArgumentList $args -PassThru `
    -RedirectStandardOutput (Join-Path $root "test\sc_recv.log") `
    -RedirectStandardInput $empty -WindowStyle Hidden
}

function Start-Sender([string]$src, [string]$to, [int]$port, [int]$window, [string]$extra) {
  $args = @('-send', (Join-Path $root $src), '-to', $to, '-port', "$port", '-window', "$window")
  if ($extra) { $args += $extra.Split(' ') }
  Start-Process -FilePath $exe -ArgumentList $args -PassThru `
    -RedirectStandardOutput (Join-Path $root "test\sc_send.log") `
    -RedirectStandardInput $empty -WindowStyle Hidden
}

function Check-Transfer([string]$name, [string]$src, [int]$window, [int]$port, [string]$extra, [string]$expect) {
  Get-Process rft -ErrorAction SilentlyContinue | Stop-Process -Force
  Remove-Item "test\sc_out.bin", "test\sc_recv.log", "test\sc_send.log" -ErrorAction SilentlyContinue
  $recv = Start-Receiver "test\sc_out.bin" $port $window $extra
  Start-Sleep -Milliseconds 600
  $send = Start-Sender $src "127.0.0.1" $port $window ""
  $ok1 = $send.WaitForExit(120000)
  Start-Sleep -Milliseconds 800
  if (-not $recv.HasExited) { $recv.Kill() }
  $sendLog = Get-Content "test\sc_send.log" -Encoding UTF8 -ErrorAction SilentlyContinue
  $recvLog = Get-Content "test\sc_recv.log" -Encoding UTF8 -ErrorAction SilentlyContinue
  $same = (Test-Path "test\sc_out.bin") -and ((Get-FileHash (Join-Path $root $src) -Algorithm MD5).Hash -eq (Get-FileHash "test\sc_out.bin" -Algorithm MD5).Hash)
  $size = if (Test-Path "test\sc_out.bin") { (Get-Item "test\sc_out.bin").Length } else { 0 }
  $m = $sendLog | Select-String -Pattern "其中重传 (\d+) 个"
  $retrans = if ($m) { $m.Matches.Groups[1].Value } else { "?" }
  $pass = $ok1 -and $same
  $script:results += [pscustomobject]@{ 用例 = $name; 结果 = $(if ($pass) { "PASS" } else { "FAIL" }); 详情 = "size=$size retrans=$retrans" }
}

function Check-Error([string]$name, [string]$expectText, [scriptblock]$action, [int]$timeoutMs = 10000) {
  Get-Process rft -ErrorAction SilentlyContinue | Stop-Process -Force
  Remove-Item "test\sc_err.log" -ErrorAction SilentlyContinue
  $p = & $action
  $finished = $p.WaitForExit($timeoutMs)
  if (-not $finished) { $p.Kill() }
  Start-Sleep -Milliseconds 300
  $log = Get-Content "test\sc_err.log" -Encoding UTF8 -ErrorAction SilentlyContinue
  $hit = ($log | Select-String -Pattern $expectText).Count -gt 0
  $pass = $finished -and $hit
  $script:results += [pscustomobject]@{ 用例 = $name; 结果 = $(if ($pass) { "PASS" } else { "FAIL" }); 详情 = $(if ($hit) { "hint ok" } else { "no hint" }) }
  Get-Process rft -ErrorAction SilentlyContinue | Stop-Process -Force
}

# 1) 直连 1 MB，窗口 8
Check-Transfer "直连 1MB 窗口8" "test\test.bin" 8 56 "" ""

# 2) 直连 5 MB，窗口 1
Check-Transfer "直连 5MB 窗口1" "test\test5.bin" 1 56 "" ""

# 3) 直连 5 MB，窗口 32
Check-Transfer "直连 5MB 窗口32" "test\test5.bin" 32 56 "" ""

# 4) 直连 100 KB 图片，窗口 16
Check-Transfer "直连 100KB 窗口16" "test\small.jpg" 16 56 "" ""

# 5) 接收端模拟丢包 5%
Check-Transfer "接收端丢包5% 窗口8" "test\small.jpg" 8 56 "-drop 5" ""

# 6) 接收端没开
Check-Error "无接收端时快速报错" "失败" {
  Start-Process -FilePath $exe -ArgumentList @('-send', (Join-Path $root "test\small.jpg"), '-to', '127.0.0.1', '-port', '57', '-window', '8') -PassThru `
    -RedirectStandardOutput (Join-Path $root "test\sc_err.log") -RedirectStandardInput $empty -WindowStyle Hidden
}

# 7) 文件不存在
Check-Error "发送文件不存在" "打开文件失败" {
  Start-Process -FilePath $exe -ArgumentList @('-send', (Join-Path $root "test\no_such_file.bin"), '-to', '127.0.0.1', '-port', '56', '-window', '8') -PassThru `
    -RedirectStandardOutput (Join-Path $root "test\sc_err.log") -RedirectStandardInput $empty -WindowStyle Hidden
}

# 8) 空文件
Set-Content (Join-Path $root "test\sc_zero.bin") -Value "" -NoNewline
Check-Error "发送空文件" "文件是空的" {
  Start-Process -FilePath $exe -ArgumentList @('-send', (Join-Path $root "test\sc_zero.bin"), '-to', '127.0.0.1', '-port', '56', '-window', '8') -PassThru `
    -RedirectStandardOutput (Join-Path $root "test\sc_err.log") -RedirectStandardInput $empty -WindowStyle Hidden
}

# 9) 端口被占用（注意：这里不能先杀进程，否则占位用的接收端会被一起杀掉）
Get-Process rft -ErrorAction SilentlyContinue | Stop-Process -Force
$holder = Start-Receiver "test\sc_hold.bin" 56 8 ""
Start-Sleep -Milliseconds 800
Remove-Item "test\sc_err.log" -ErrorAction SilentlyContinue
$second = Start-Process -FilePath $exe -ArgumentList @('-recv', (Join-Path $root "test\sc_hold2.bin"), '-port', '56', '-window', '8') -PassThru `
  -RedirectStandardOutput (Join-Path $root "test\sc_err.log") -RedirectStandardInput $empty -WindowStyle Hidden
$exited = $second.WaitForExit(8000)
if (-not $exited) { $second.Kill() }
if (-not $holder.HasExited) { $holder.Kill() }
$log = Get-Content "test\sc_err.log" -Encoding UTF8 -ErrorAction SilentlyContinue
$hit = ($log | Select-String -Pattern "绑定端口失败").Count -gt 0
$script:results += [pscustomobject]@{ 用例 = "端口重复占用"; 结果 = $(if ($exited -and $hit) { "PASS" } else { "FAIL" }); 详情 = $(if ($hit) { "hint ok" } else { "no hint" }) }

Get-Process rft -ErrorAction SilentlyContinue | Stop-Process -Force
foreach ($r in $script:results) { "{0,-18} {1}  {2}" -f $r.用例, $r.结果, $r.详情 }
$pass = 0
foreach ($r in $script:results) { if ($r.结果 -eq "PASS") { $pass++ } }
"PASS: $pass / " + $script:results.Count
Remove-Item test\sc_*.log,test\sc_out.bin,test\sc_zero.bin,test\sc_hold*.bin -ErrorAction SilentlyContinue
