# SPIKE (never merged): asks a Chromium-family browser on a remote-debugging port what its GPU process reports
# (DirectComposition, overlays, feature status) and, where it lets a page be opened, the PlayReady lines of its GPU page.
# Every line it finds is printed as `GPU_REPORT <label> ...`.
param([int]$Port = 9333, [string]$Label = "webview2", [string]$GpuUrl = "edge://gpu", [int]$WaitSec = 90)
$ErrorActionPreference = "Stop"
function Say([string]$s) { Write-Output ("GPU_REPORT {0} {1}" -f $Label, $s) }
function Cdp([string]$wsUrl, [string]$method, [string]$paramsJson) {
  $ws = New-Object System.Net.WebSockets.ClientWebSocket
  $ct = [Threading.CancellationToken]::None
  $ws.ConnectAsync([Uri]$wsUrl, $ct).Wait(15000) | Out-Null
  if ($ws.State -ne "Open") { throw "websocket not open: $($ws.State)" }
  $msg = '{"id":1,"method":"' + $method + '","params":' + $paramsJson + '}'
  $bytes = [Text.Encoding]::UTF8.GetBytes($msg)
  $ws.SendAsync((New-Object System.ArraySegment[byte] -ArgumentList @(, $bytes)), "Text", $true, $ct).Wait(15000) | Out-Null
  $buf = New-Object byte[] 65536
  $deadline = (Get-Date).AddSeconds(20)
  while ((Get-Date) -lt $deadline) {
    $sb = New-Object System.IO.MemoryStream
    do {
      $seg = New-Object System.ArraySegment[byte] -ArgumentList @(, $buf)
      $t = $ws.ReceiveAsync($seg, $ct)
      if (-not $t.Wait(20000)) { throw "no answer to $method" }
      $sb.Write($buf, 0, $t.Result.Count)
    } while (-not $t.Result.EndOfMessage)
    $text = [Text.Encoding]::UTF8.GetString($sb.ToArray())
    if ($text -match '"id":1[,}]') { try { $ws.Abort() } catch {}; return $text }
  }
  throw "no answer to $method"
}
$version = $null
$until = (Get-Date).AddSeconds($WaitSec)
while (-not $version -and (Get-Date) -lt $until) {
  try { $version = Invoke-RestMethod -Uri "http://127.0.0.1:$Port/json/version" -TimeoutSec 3 } catch { Start-Sleep -Milliseconds 700 }
}
if (-not $version) { Say "no_port: nothing answered on 127.0.0.1:$Port within $WaitSec s"; exit 0 }
Say ("browser=" + $version.Browser)
try {
  $raw = Cdp $version.webSocketDebuggerUrl "SystemInfo.getInfo" "{}"
  $info = ($raw | ConvertFrom-Json).result
  if (-not $info) { Say ("system_info_failed " + $raw.Substring(0, [Math]::Min(300, $raw.Length))) }
  else {
    Say ("command_line=" + $info.commandLine)
    foreach ($d in $info.gpu.devices) { Say ("device vendor=" + $d.vendorString + " device=" + $d.deviceString + " driver=" + $d.driverVersion) }
    foreach ($p in $info.gpu.auxAttributes.PSObject.Properties) {
      if ($p.Name -match '(?i)composition|overlay|hdr|hardware|software|d3d|display|protected|hdcp|passthrough') { Say ("aux " + $p.Name + "=" + ($p.Value | ConvertTo-Json -Compress -Depth 4)) }
    }
    foreach ($p in $info.gpu.featureStatus.PSObject.Properties) { Say ("feature " + $p.Name + "=" + $p.Value) }
    Say ("workarounds=" + (($info.gpu.driverBugWorkarounds) -join ","))
  }
} catch { Say ("system_info_error " + $_.Exception.Message) }
try {
  $target = Invoke-RestMethod -Method Put -Uri ("http://127.0.0.1:$Port/json/new?" + $GpuUrl) -TimeoutSec 10
  Start-Sleep -Seconds 7
  $js = "(function(){function T(n,o){if(!n)return;if(n.shadowRoot)T(n.shadowRoot,o);var c=n.childNodes||[];for(var i=0;i<c.length;i++){var k=c[i];if(k.nodeType===3){var t=k.nodeValue.replace(/\s+/g,' ').trim();if(t)o.push(t)}else if(k.nodeType===1&&k.tagName!=='SCRIPT'&&k.tagName!=='STYLE'){T(k,o)}}}var o=[];T(document.documentElement,o);var re=/(playready|hardware drm|hardware secure|media foundation|direct composition|overlay|hdcp|protected video)/i;var h=[];for(var i=0;i<o.length;i++){if(re.test(o[i]))h.push((o[i]+' = '+(o[i+1]||'')).slice(0,300))}return JSON.stringify({url:location.href,chars:o.join(' ').length,hits:h.slice(0,80)})})()"
  $params = @{ expression = $js; returnByValue = $true } | ConvertTo-Json -Compress
  $raw = Cdp $target.webSocketDebuggerUrl "Runtime.evaluate" $params
  $val = ($raw | ConvertFrom-Json).result.result.value
  if (-not $val) { Say ("gpu_page_failed " + $raw.Substring(0, [Math]::Min(300, $raw.Length))) }
  else {
    $page = $val | ConvertFrom-Json
    Say ("gpu_page url=" + $page.url + " chars=" + $page.chars + " hits=" + $page.hits.Count)
    foreach ($h in $page.hits) { Say ("page " + $h) }
  }
  try { Invoke-RestMethod -Uri ("http://127.0.0.1:$Port/json/close/" + $target.id) -TimeoutSec 5 | Out-Null } catch {}
} catch { Say ("gpu_page_error " + $_.Exception.Message) }
Say "done"
