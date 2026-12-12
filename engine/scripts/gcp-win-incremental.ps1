# VM side of engine/scripts/gcp-win-incremental.mjs: runs once on a throwaway VM booted from the warm M160 snapshot.
# The VM has no service account: it reads its inputs and writes its outputs only through the V4 signed URLs in
# -Urls (GET for gcp-win-incremental.ps1, params.json, bundle.tar.gz; PUT for one status object per phase, build.log
# and RESULT.json), each output written once under a fresh name, never overwritten.
# Restores the warm tree, applies the bundled engine inputs to C:\b\c\src, checks the GN graph, builds `chrome`
# incrementally with `autoninja -k 0` and verifies the binaries. RESULT.json echoes the run id, the candidate commit
# and the bundle digest it actually built; `infra` is true unless the failure is the candidate's.
param([Parameter(Mandatory = $true)][string]$Urls)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$SRC = "C:\b\c\src"
$WORK = "C:\b\ci"
$LOG = "$WORK\build.log"
$NODE = "$SRC\third_party\node\win\node.exe"
$env:Path = "C:\b\depot_tools;$SRC\third_party\node\win;C:\Program Files\Git\cmd;$env:Path"
$env:DEPOT_TOOLS_WIN_TOOLCHAIN = "0"
$env:DEPOT_TOOLS_UPDATE = "0"

$result = [ordered]@{ ok = $false; runId = ""; headSha = ""; inputDigest = ""; phase = "init"; error = ""; infra = $true; actions = 0; compileSeconds = 0; errors = @() }
New-Item -ItemType Directory -Force -Path $WORK | Out-Null
$u = Get-Content -Raw -LiteralPath $Urls | ConvertFrom-Json
$phaseIndex = 0

function Log([string]$msg) {
  $line = "[$(Get-Date -Format 'HH:mm:ss')] $msg"
  Write-Host $line
  Add-Content -LiteralPath $LOG -Value $line -Encoding UTF8
}

function Fetch([string]$name, [string]$local) {
  Invoke-WebRequest -UseBasicParsing -Uri $u.get.$name -OutFile $local
}

function Put([string]$name, [string]$local) {
  for ($i = 1; $i -le 4; $i++) {
    try {
      Invoke-WebRequest -UseBasicParsing -Method Put -Uri $u.put.$name -InFile $local -ContentType "application/octet-stream" -Headers @{ "x-goog-if-generation-match" = "0" } | Out-Null
      return $true
    } catch {
      Log "WARN: PUT $name attempt $i failed: $($_.Exception.Message)"
      Start-Sleep -Seconds (3 * $i)
    }
  }
  return $false
}

function Phase([string]$name, [bool]$infra) {
  $script:phaseIndex++
  $result.phase = $name
  $result.infra = $infra
  Log "PHASE: $name"
  $obj = "status-{0:D2}-$name.json" -f $script:phaseIndex
  $file = "$WORK\$obj"
  [System.IO.File]::WriteAllText($file, (@{ phase = $name; at = (Get-Date -Format 'o') } | ConvertTo-Json), [System.Text.UTF8Encoding]::new($false))
  [void](Put $obj $file)
}

function Cmd([string]$line) {
  Log "CMD: $line"
  $prev = $ErrorActionPreference
  $ErrorActionPreference = "Continue"
  & cmd.exe /c "$line >> `"$LOG`" 2>&1"
  $rc = $LASTEXITCODE
  $ErrorActionPreference = $prev
  return $rc
}

function Must([string]$line) {
  $rc = Cmd $line
  if ($rc -ne 0) { throw "$line exited $rc" }
}

function GitOut([string[]]$gitArgs) {
  $out = & git @gitArgs
  if ($LASTEXITCODE -ne 0) { throw "git $($gitArgs -join ' ') exited $LASTEXITCODE" }
  return $out
}

try {
  Phase "params" $true
  Fetch "params.json" "$WORK\params.json"
  Fetch "bundle.tar.gz" "$WORK\bundle.tar.gz"
  $params = Get-Content -Raw -LiteralPath "$WORK\params.json" | ConvertFrom-Json
  $result.runId = $params.runId
  $result.headSha = $params.headSha
  $result.inputDigest = (Get-FileHash -LiteralPath "$WORK\bundle.tar.gz" -Algorithm SHA256).Hash.ToLower()
  if ($result.inputDigest -ne $params.inputDigest) { throw "bundle digest $($result.inputDigest) differs from params $($params.inputDigest)" }
  Log "RUN=$($params.runId) CASE=$($params.case) HEAD=$($params.headSha) CORES=$env:NUMBER_OF_PROCESSORS"

  Phase "restore" $true
  Set-Location -LiteralPath $SRC
  $head = (GitOut @("rev-parse", "HEAD")).Trim()
  if ($head -ne $params.chromiumCommit) { throw "snapshot Chromium is $head, expected $($params.chromiumCommit)" }
  $staged = @(GitOut @("diff", "--cached", "--name-only") | Where-Object { $_ })
  if ($staged.Count -gt 0) { throw "snapshot has staged changes: $($staged -join ', ')" }
  $modified = @(GitOut @("diff", "--name-only") | Where-Object { $_ })
  if ($modified.Count -gt 0) { [void](GitOut (@("checkout", "--") + $modified)) }
  foreach ($p in @($params.restorePaths)) {
    if (-not $p) { continue }
    $tracked = @(GitOut @("ls-files", "--", $p) | Where-Object { $_ }).Count -gt 0
    if ($tracked) {
      [void](GitOut @("checkout", "--", $p))
    } elseif (Test-Path -LiteralPath "$SRC\$p") {
      Remove-Item -LiteralPath "$SRC\$p" -Force
      Log "REMOVED $p"
    }
  }
  foreach ($d in @("chrome\browser\ui\zan", "chrome\app\theme\zan", ".zan-patch-state.json")) {
    if (Test-Path -LiteralPath "$SRC\$d") { Remove-Item -LiteralPath "$SRC\$d" -Recurse -Force }
  }
  $left = @(GitOut @("diff", "HEAD", "--name-only") | Where-Object { $_ })
  if ($left.Count -gt 0) { throw "warm tree still differs from HEAD after restore: $($left -join ', ')" }
  $argsGn = "$SRC\out\Release\args.gn"
  if (-not (Test-Path -LiteralPath $argsGn)) { throw "snapshot has no out\Release\args.gn" }
  $snapArgs = (Get-FileHash -LiteralPath $argsGn -Algorithm SHA256).Hash.ToLower()
  if ($snapArgs -ne $params.gnArgsSha256) { throw "snapshot args.gn is $snapArgs, pin says $($params.gnArgsSha256)" }

  Phase "bundle" $true
  if (Test-Path -LiteralPath "$WORK\in") { Remove-Item -LiteralPath "$WORK\in" -Recurse -Force }
  New-Item -ItemType Directory -Force -Path "$WORK\in" | Out-Null
  Must "tar -xzf `"$WORK\bundle.tar.gz`" -C `"$WORK\in`""

  Phase "apply" $false
  # The carrier engine/patches/manifest.json names (node-entry before standard patches, git-apply after), run twice
  # so a carrier that is not idempotent on the warm tree fails here.
  $kind = "node-entry"
  $entry = "engine/scripts/apply-patches.mjs"
  $pm = "$WORK\in\engine\patches\manifest.json"
  if (Test-Path -LiteralPath $pm) {
    $apply = (Get-Content -Raw -LiteralPath $pm | ConvertFrom-Json).apply
    $kind = $apply.kind
    if ($kind -eq "node-entry" -and $apply.entry) { $entry = $apply.entry }
  }
  Log "CARRIER=$kind"
  if ($kind -eq "git-apply") {
    $carrier = "`"$NODE`" `"$WORK\in\engine\scripts\patch-manifest.mjs`" apply --src `"$SRC`" --repo `"$WORK\in`""
  } elseif ($kind -eq "node-entry") {
    $carrier = "`"$NODE`" `"$WORK\in\$($entry -replace '/', '\')`" `"$SRC`""
  } else {
    throw "unknown patch carrier '$kind' in engine/patches/manifest.json"
  }
  Must $carrier
  Must $carrier

  Phase "args" $false
  Must "`"$NODE`" `"$WORK\in\engine\scripts\gen-args.mjs`" win `"$WORK\args.candidate.gn`" --force"
  $candArgs = (Get-FileHash -LiteralPath "$WORK\args.candidate.gn" -Algorithm SHA256).Hash.ToLower()
  if ($candArgs -ne $snapArgs) { throw "candidate args.gn $candArgs differs from the snapshot's $snapArgs (would rebuild everything)" }

  Phase "gn_gen" $false
  Must "gn gen out\Release"

  Phase "gn_check" $false
  Must "gn check out\Release //chrome/browser/ui/zan:*"

  Phase "compile" $false
  $t0 = Get-Date
  $rc = Cmd "autoninja -k 0 -C out\Release chrome"
  $result.compileSeconds = [math]::Round(((Get-Date) - $t0).TotalSeconds, 1)
  $first = Select-String -LiteralPath $LOG -Pattern '^\[\d+/(\d+)\]' | Select-Object -First 1
  if ($first) { $result.actions = [int]$first.Matches[0].Groups[1].Value }
  if ($rc -ne 0) { throw "autoninja -k 0 chrome exited $rc" }

  Phase "verify" $false
  $out = "$SRC\out\Release"
  foreach ($f in @("chrome.exe", "chrome.dll", "chrome_elf.dll", "locales\en-US.pak")) {
    if (-not (Test-Path -LiteralPath "$out\$f")) { throw "missing $f" }
  }
  if (Test-Path -LiteralPath "$out\chrome_renderer.dll") {
    if ((Get-Item -LiteralPath "$out\chrome_renderer.dll").LastWriteTimeUtc -gt $t0.ToUniversalTime()) { throw "chrome_renderer.dll was linked: enable_separate_renderer_binary is not false" }
  }
  $dll = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes("$out\chrome.dll"))
  if (-not $dll.Contains("ZAN_DEFAULT_NATIVE_GPU_V1")) { throw "chrome.dll lacks ZAN_DEFAULT_NATIVE_GPU_V1" }
  $pak = [System.Text.Encoding]::ASCII.GetString([System.IO.File]::ReadAllBytes("$out\locales\en-US.pak"))
  if (-not $pak.Contains("Customize Zan") -or $pak.Contains("Customize Chromium")) { throw "en-US.pak branding is not Zan" }

  $result.ok = $true
  $result.error = ""
} catch {
  $result.ok = $false
  $result.error = "$($_.Exception.Message)"
  Log "ERROR in $($result.phase): $($result.error)"
} finally {
  if (Test-Path -LiteralPath $LOG) {
    $result.errors = @(Select-String -LiteralPath $LOG -Pattern '(\): error|: error:|^FAILED:|lld-link: error|ERROR at |It is not in any dependency|Error: )' |
      Select-Object -First 40 | ForEach-Object { $_.Line.Substring(0, [math]::Min(400, $_.Line.Length)) })
  }
  Log "RESULT ok=$($result.ok) phase=$($result.phase) infra=$($result.infra)"
  [void](Put "build.log" $LOG)
  [System.IO.File]::WriteAllText("$WORK\RESULT.json", ($result | ConvertTo-Json -Depth 4), [System.Text.UTF8Encoding]::new($false))
  [void](Put "RESULT.json" "$WORK\RESULT.json")
  & shutdown.exe /s /t 5 /f
}
