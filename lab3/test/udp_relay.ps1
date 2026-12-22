param(
  [int]$ListenPort = 34,
  [int]$ServerPort = 56,
  [int]$LossPercent = 0,
  [int]$DelayMs = 3,
  [int]$Seconds = 60
)
$ErrorActionPreference = 'Continue'
$loopback = [System.Net.IPAddress]::Loopback

# client side socket: sender sends here (this is the "router" address)
$client = New-Object System.Net.Sockets.UdpClient (New-Object System.Net.IPEndPoint($loopback, $ListenPort))
# server side socket: one ephemeral port, so replies come from a different port than ListenPort
$server = New-Object System.Net.Sockets.UdpClient (New-Object System.Net.IPEndPoint($loopback, 0))
$client.Client.ReceiveBufferSize = 4 * 1024 * 1024
$server.Client.ReceiveBufferSize = 4 * 1024 * 1024
$serverEP = New-Object System.Net.IPEndPoint($loopback, $ServerPort)

$deadline = (Get-Date).AddSeconds($Seconds)
$lastClient = $null
$rand = New-Object System.Random
$forwarded = 0
$dropped = 0

while ((Get-Date) -lt $deadline) {
  if ($client.Available -gt 0) {
    $from = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, 0)
    $data = $client.Receive([ref]$from)
    $lastClient = $from
    if ($LossPercent -le 0 -or ($rand.Next(100) -ge $LossPercent)) {
      if ($DelayMs -gt 0) { Start-Sleep -Milliseconds $DelayMs }
      [void]$server.Send($data, $data.Length, $serverEP)
      $forwarded++
    } else {
      $dropped++
    }
  }
  if ($server.Available -gt 0) {
    $from2 = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, 0)
    $data2 = $server.Receive([ref]$from2)
    if ($null -ne $lastClient) {
      if ($DelayMs -gt 0) { Start-Sleep -Milliseconds $DelayMs }
      [void]$client.Send($data2, $data2.Length, $lastClient)
    }
  }
  Start-Sleep -Milliseconds 1
}
$client.Close()
$server.Close()
"relay done: forwarded=$forwarded dropped=$dropped"
