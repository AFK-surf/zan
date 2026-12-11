param([Parameter(Mandatory)][string]$EngineZip, [Parameter(Mandatory)][string]$Sha256, [switch]$Opaque)
$ErrorActionPreference='Stop'
if ((Get-FileHash -LiteralPath $EngineZip -Algorithm SHA256).Hash -ne $Sha256) { throw 'Archive digest mismatch' }
$dir=Join-Path $env:LOCALAPPDATA ('ZanSidebarLab\'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $dir | Out-Null
Expand-Archive -LiteralPath $EngineZip -DestinationPath "$dir\engine"
$exe=@(Get-ChildItem "$dir\engine" -Filter chrome.exe -File -Recurse)
if ($exe.Count -ne 1) { throw 'Expected one portable chrome.exe' }
$profile="$dir\profile"
$log="$dir\chrome.log"
$page="$dir\colors.html"
@'
<!doctype html><meta charset=utf-8><title>Sidebar lab</title><style>html{background:#fff}button{margin:8px;padding:12px}nav{position:fixed;top:20%;right:3%}</style><nav><button onclick="color('#ffffff')">White</button><button onclick="color('#20262c')">Dark</button><button onclick="color('#db1836')">Red</button></nav><script>function color(v){document.documentElement.style.background=v;document.title=v}</script>
'@ | Set-Content -Encoding UTF8 $page
$oldNo=$env:MBUI_NO_DCOMP
$oldAllow=$env:MBUI_ALLOW_OPAQUE_CLEAR
try {
  if ($Opaque) { $env:MBUI_NO_DCOMP='1' } else { Remove-Item Env:MBUI_NO_DCOMP -ErrorAction SilentlyContinue }
  Remove-Item Env:MBUI_ALLOW_OPAQUE_CLEAR -ErrorAction SilentlyContinue
  $browser=Start-Process -FilePath $exe[0].FullName -ArgumentList @("--user-data-dir=`"$profile`"",'--no-first-run','--no-default-browser-check','--disable-background-networking','--disable-component-update','--enable-logging',"--log-file=`"$log`"",([uri]$page).AbsoluteUri) -PassThru
} finally { $env:MBUI_NO_DCOMP=$oldNo; $env:MBUI_ALLOW_OPAQUE_CLEAR=$oldAllow }
[pscustomobject]@{Directory=$dir;BrowserPID=$browser.Id;Exe=$exe[0].FullName;ArchiveSHA256=$Sha256;ForcedOpaque=[bool]$Opaque} | ConvertTo-Json | Set-Content "$dir\launch.json"
Write-Output $dir
