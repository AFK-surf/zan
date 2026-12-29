# Windows PF64 machine-installer acceptance test suite (ZANSFX02, runs on GitHub Actions windows-latest).
# Covers T1-T18 (T15a uses the real v0.5.14 service; T15b retired; T18 is the cold-start apply): /D= rejection, reparse/ACL/unowned pre-existing dir rejection, clean PF64 install, real standard-user
# write/rename/delete denial, standard-user launch + Profile preservation, running-browser upgrade rejection,
# clean upgrade, 3 swap crash-point recoveries, uninstall, updater self-replacement, legacy per-user cleanup,
# synthetic ADR-010 -> fixed Application\ migration + uninstall, installer mutex, machine-apply rows/delta,
# and an Authenticode-signed (self-signed, signtool) SFX install, upgrade and uninstall.
# Every Zan binary is built from Pion; the fixtures are C.
$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
. (Join-Path $PSScriptRoot "win-pion-env.ps1")
$pf64 = [Environment]::GetFolderPath([Environment+SpecialFolder]::ProgramFiles)
$installDir = Join-Path $pf64 "Zan"
$work = Join-Path $env:RUNNER_TEMP ("zan-pf64-accept-" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Force -Path $work | Out-Null

$stdUser = "zanstdtest"
$stdPassPlain = "ZanTest!" + [Guid]::NewGuid().ToString("N").Substring(0, 12) + "9a"
$stdUserCreated = $false
$heldProc = $null

# T6's standard user goes through netapi32 in this process: the LocalAccounts cmdlets need Windows PowerShell 5.1
# (a powershell.exe start, or in pwsh 7 a WinPSCompatSession). The password is only ever a string in this
# process's memory: no command line, environment or log sees it.
$netApiSource = @'
[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct USER_INFO_1 {
  public string usri1_name;
  public string usri1_password;
  public uint usri1_password_age;
  public uint usri1_priv;
  public string usri1_home_dir;
  public string usri1_comment;
  public uint usri1_flags;
  public string usri1_script_path;
}
[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct LOCALGROUP_MEMBERS_INFO_3 {
  public string lgrmi3_domainandname;
}
[DllImport("netapi32.dll", CharSet = CharSet.Unicode)]
public static extern uint NetUserAdd(string servername, uint level, ref USER_INFO_1 buf, out uint parm_err);
[DllImport("netapi32.dll", CharSet = CharSet.Unicode)]
public static extern uint NetUserDel(string servername, string username);
[DllImport("netapi32.dll", CharSet = CharSet.Unicode)]
public static extern uint NetLocalGroupAddMembers(string servername, string groupname, uint level, LOCALGROUP_MEMBERS_INFO_3[] buf, uint totalentries);
'@

# Runs in a runspace of its own, behind the builds and T1-T5: compiles the netapi32 declarations, creates the
# user as New-LocalUser -PasswordNeverExpires -UserMayNotChangePassword + Add-LocalGroupMember -Group Users did
# (a normal account at user privilege, flags UF_SCRIPT | UF_NORMAL_ACCOUNT | UF_DONT_EXPIRE_PASSWD |
# UF_PASSWD_CANT_CHANGE = 0x10241, in builtin Users found by its SID S-1-5-32-545, whose name follows the OS
# language), then logs it on once with its profile: Windows builds that profile from C:\Users\Default, and
# Start-Process -LoadUserProfile does not return until it has (~18 s on the runner). Returns the logon's process.
$stdUserSetup = {
  param([string]$netApiSource, [string]$name, [string]$password, [string]$exe, [string]$dir, [string]$errFile)
  $ErrorActionPreference = "Stop"
  $clock = [Diagnostics.Stopwatch]::StartNew()
  Add-Type -Namespace ZanTest -Name NetApi -MemberDefinition $netApiSource
  $addTypeMs = $clock.ElapsedMilliseconds
  $rc = [ZanTest.NetApi]::NetUserDel($null, $name)
  if ($rc -ne 0 -and $rc -ne 2221) { throw "NetUserDel $name failed: $rc" } # 2221: NERR_UserNotFound
  $info = New-Object ZanTest.NetApi+USER_INFO_1
  $info.usri1_name = $name
  $info.usri1_password = $password
  $info.usri1_priv = 1 # USER_PRIV_USER
  $info.usri1_flags = 0x10241
  $parmErr = [uint32]0
  $rc = [ZanTest.NetApi]::NetUserAdd($null, 1, [ref]$info, [ref]$parmErr)
  $info.usri1_password = $null
  if ($rc -ne 0) { throw "ASSERTION FAILED (setup): NetUserAdd $name failed: $rc (parm $parmErr)" }
  $usersSid = New-Object Security.Principal.SecurityIdentifier([Security.Principal.WellKnownSidType]::BuiltinUsersSid, $null)
  $usersGroup = $usersSid.Translate([Security.Principal.NTAccount]).Value.Split("\")[-1]
  $member = New-Object ZanTest.NetApi+LOCALGROUP_MEMBERS_INFO_3
  $member.lgrmi3_domainandname = "$env:COMPUTERNAME\$name"
  $rc = [ZanTest.NetApi]::NetLocalGroupAddMembers($null, $usersGroup, 3, @($member), 1)
  if ($rc -ne 0 -and $rc -ne 1378) { throw "ASSERTION FAILED (setup): NetLocalGroupAddMembers $usersGroup $name failed: $rc" } # 1378: ERROR_MEMBER_IN_ALIAS
  $userMs = $clock.ElapsedMilliseconds - $addTypeMs
  $cred = New-Object System.Management.Automation.PSCredential("$env:COMPUTERNAME\$name", (ConvertTo-SecureString $password -AsPlainText -Force))
  $password = $null
  $proc = Start-Process -FilePath $exe -ArgumentList @("-NoProfile", "-Command", "exit 0") -Credential $cred -LoadUserProfile -WindowStyle Hidden -WorkingDirectory $dir -RedirectStandardError $errFile -PassThru
  $null = $proc.Handle # keeps ExitCode readable after exit
  [pscustomobject]@{ Proc = $proc; AddTypeMs = $addTypeMs; UserMs = $userMs; LogonMs = $clock.ElapsedMilliseconds - $addTypeMs - $userMs }
}
$stdSetupPs = $null
$stdSetupRun = $null

# Waits for the setup runspace (once) and returns its result; throws what it threw.
function Wait-StdUserSetup {
  if ($null -eq $script:stdSetupResult) {
    try {
      $script:stdSetupResult = @($script:stdSetupPs.EndInvoke($script:stdSetupRun))[0]
    } finally {
      $script:stdSetupPs.Dispose()
      $script:stdSetupPs = $null
    }
    if ($null -eq $script:stdSetupResult) { throw "ASSERTION FAILED (setup): the standard-user setup returned nothing" }
  }
  return $script:stdSetupResult
}
$stdSetupResult = $null

# Deletes the local user; one that does not exist is already gone.
function Remove-StdUser([string]$name) {
  if (-not ("ZanTest.NetApi" -as [type])) {
    if ($script:stdSetupResult) { throw "NetUserDel is not declared in this runspace: $name was not removed" }
    return # the setup never got as far as declaring NetUserAdd
  }
  $rc = [ZanTest.NetApi]::NetUserDel($null, $name)
  if ($rc -ne 0 -and $rc -ne 2221) { throw "NetUserDel $name failed: $rc" }
  Write-Host "standard user $name removed (NetUserDel $rc)"
}
$stdWarmupErr = $null
$buildProcs = @()

# A check that finished just now, as on any machine past its first launch: the background
# `zan-updater check --min-interval 4h` ZanLauncher.exe spawns is not due, so it exits at once
# instead of holding Start-Process -Wait for its 15s startup delay and reaching the public feed.
$seedLastCheck = @'
$zanUpdates = Join-Path $env:LOCALAPPDATA 'Zan\User Data\updates'
New-Item -ItemType Directory -Force -Path $zanUpdates | Out-Null
[IO.File]::WriteAllText((Join-Path $zanUpdates 'state.json'), ('{"deviceBucket":0,"lastCheckAt":"' + [DateTime]::UtcNow.ToString('o', [Globalization.CultureInfo]::InvariantCulture) + '"}'), [Text.UTF8Encoding]::new($false))
'@

function Invoke-Setup([string]$exe, [string]$argsStr = "/S") {
  $p = Start-Process -FilePath $exe -ArgumentList $argsStr -Wait -PassThru -NoNewWindow
  return $p.ExitCode
}

function Assert-Eq($actual, $expected, [string]$msg) {
  if ($actual -ne $expected) {
    throw "ASSERTION FAILED ($msg): got '$actual', want '$expected'"
  }
}

function Assert-True([bool]$cond, [string]$msg) {
  if (-not $cond) { throw "ASSERTION FAILED: $msg" }
}

function Assert-ExeVersionResource(
  [string]$exePath,
  [string]$expectedVersion,
  [string]$context,
  [string]$expectedDescription = "",
  [string]$expectedOriginalFilename = ""
) {
  Assert-True (Test-Path -LiteralPath $exePath) "${context}: missing binary $exePath"
  $vi = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($exePath)
  Assert-True (-not [string]::IsNullOrWhiteSpace($vi.FileVersion) -and $vi.FileVersion.Contains($expectedVersion)) `
    "${context}: $exePath FileVersion '$($vi.FileVersion)' must contain '$expectedVersion'"
  Assert-True (-not [string]::IsNullOrWhiteSpace($vi.ProductVersion) -and $vi.ProductVersion.Contains($expectedVersion)) `
    "${context}: $exePath ProductVersion '$($vi.ProductVersion)' must contain '$expectedVersion'"
  Assert-True (-not [string]::IsNullOrWhiteSpace($vi.FileDescription)) `
    "${context}: $exePath FileDescription must be non-empty"
  Assert-True (-not [string]::IsNullOrWhiteSpace($vi.OriginalFilename)) `
    "${context}: $exePath OriginalFilename must be non-empty"
  if ($expectedDescription) {
    Assert-Eq $vi.FileDescription $expectedDescription "${context}: $exePath FileDescription"
  }
  if ($expectedOriginalFilename) {
    Assert-Eq $vi.OriginalFilename $expectedOriginalFilename "${context}: $exePath OriginalFilename"
  }
}

function Remove-IfExists([string]$p) {
  if (Test-Path -LiteralPath $p) {
    $item = Get-Item -LiteralPath $p -Force
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
      cmd /c rmdir "$p" | Out-Null
    } else {
      Remove-Item -LiteralPath $p -Recurse -Force
    }
  }
}

# Only for disposable standard-user directories created by this test script.
# Per-user 0600/0700 files/dirs carry protected owner-only DACLs (TokenUser +
# SYSTEM, without Administrators), so removing them as runneradmin after
# NetUserDel can fail with Access Denied unless ownership/ACL is taken top-down
# without following reparse points.
function Remove-StdUserDirIfExists([string]$p) {
  if (-not (Test-Path -LiteralPath $p)) { return }
  try {
    Remove-IfExists $p
  } catch {
    $isAccessDenied = ($_.Exception -is [System.UnauthorizedAccessException]) -or
      ($_.Exception.InnerException -is [System.UnauthorizedAccessException]) -or
      ($_.CategoryInfo.Category -eq [System.Management.Automation.ErrorCategory]::PermissionDenied)
    if (-not $isAccessDenied) { throw }
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
      $queue = [System.Collections.Generic.Queue[string]]::new()
      $queue.Enqueue($p)
      while ($queue.Count -gt 0) {
        $cur = $queue.Dequeue()
        $curItem = Get-Item -LiteralPath $cur -Force -ErrorAction SilentlyContinue
        if ($null -eq $curItem) { continue }
        if ($curItem.Attributes -band [IO.FileAttributes]::ReparsePoint) { continue }
        $takeownOut = & takeown /F $cur /A 2>&1
        if ($LASTEXITCODE -ne 0) {
          throw "Remove-StdUserDirIfExists: takeown failed (exit $LASTEXITCODE) on '${cur}': $($takeownOut -join ' ')"
        }
        $icaclsOut = & icacls $cur /grant "*S-1-5-32-544:F" /C /Q /L 2>&1
        if ($LASTEXITCODE -ne 0) {
          throw "Remove-StdUserDirIfExists: icacls failed (exit $LASTEXITCODE) on '${cur}': $($icaclsOut -join ' ')"
        }
        if ($curItem.PSIsContainer) {
          foreach ($child in (Get-ChildItem -LiteralPath $cur -Force -ErrorAction SilentlyContinue)) {
            $queue.Enqueue($child.FullName)
          }
        }
      }
    } finally {
      $ErrorActionPreference = $prevEap
    }
    Remove-IfExists $p
  }
}

# Starts one build in the background with its own log; Wait-Builds collects it.
function Start-Build([string]$name, [string]$exe, [string[]]$argv, [string]$dir) {
  $cmd = (Get-Command $exe -CommandType Application -ErrorAction Stop | Select-Object -First 1).Source
  $log = Join-Path $work ("build-" + ($name -replace '[^\w.-]', '_'))
  $argStr = ($argv | ForEach-Object {
      if ($_ -eq "") { '""' } elseif ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join " "
  $p = Start-Process -FilePath $cmd -ArgumentList $argStr -WorkingDirectory $dir -NoNewWindow -PassThru `
    -RedirectStandardOutput "$log.out.txt" -RedirectStandardError "$log.err.txt"
  $null = $p.Handle # keeps ExitCode readable after exit
  $script:buildProcs += $p
  return @{ Name = $name; Proc = $p; Log = $log; Started = Get-Date }
}

# Waits for every build, then fails with the full output of each one that did not exit 0.
function Wait-Builds($builds) {
  $failed = @()
  foreach ($b in $builds) {
    $b.Proc.WaitForExit()
    if ($b.Proc.ExitCode -ne 0) { $failed += $b }
    Write-Host ("built {0}: exit {1}, {2:N1}s since start" -f $b.Name, $b.Proc.ExitCode, ((Get-Date) - $b.Started).TotalSeconds)
  }
  foreach ($b in $failed) {
    Write-Host "----- $($b.Name) stdout -----"
    Write-Host (Get-Content -Raw -LiteralPath "$($b.Log).out.txt" -ErrorAction SilentlyContinue)
    Write-Host "----- $($b.Name) stderr -----"
    Write-Host (Get-Content -Raw -LiteralPath "$($b.Log).err.txt" -ErrorAction SilentlyContinue)
  }
  if ($failed.Count -gt 0) {
    throw "ASSERTION FAILED (build): $((@($failed | ForEach-Object { "$($_.Name) exit $($_.Proc.ExitCode)" })) -join '; ')"
  }
}

try {
  # Clean any pre-existing installDir
  Remove-IfExists $installDir

  # T6's disposable standard user exists from the start, and has its profile by T6: its setup and first logon
  # run in their own runspace behind the toolchain setup, the builds and T1-T5.
  $secPass = ConvertTo-SecureString $stdPassPlain -AsPlainText -Force
  $cred = New-Object System.Management.Automation.PSCredential("$env:COMPUTERNAME\$stdUser", $secPass)
  $stdWarmupErr = Join-Path $env:PUBLIC "zan-std-warmup-err.txt"
  Remove-Item $stdWarmupErr -Force -ErrorAction SilentlyContinue
  # Removed in finally even when setup fails halfway.
  $stdUserCreated = $true
  $stdWarmupStarted = Get-Date
  $stdSetupPs = [powershell]::Create()
  [void]$stdSetupPs.AddScript($stdUserSetup).AddArgument($netApiSource).AddArgument($stdUser).AddArgument($stdPassPlain).AddArgument((Get-Process -Id $PID).Path).AddArgument($env:PUBLIC).AddArgument($stdWarmupErr)
  $stdSetupRun = $stdSetupPs.BeginInvoke()
  $stdPassPlain = $null # the setup runspace and $secPass hold what is still needed

  $setupClock = [Diagnostics.Stopwatch]::StartNew()
  Use-PionToolchain $repoRoot -Direct
  Write-Host ("setup: Use-PionToolchain {0} ms" -f $setupClock.ElapsedMilliseconds)

  # 1. Build real ZanLauncher.exe, zan-updater.exe, and a probe chrome.exe
  $machineE2e = Join-Path $repoRoot "scripts\release\win_machine_e2e.py"
  $baseBinDir = Join-Path $work "base-bin"
  $toolsBinDir = Join-Path $work "tools-bin"
  New-Item -ItemType Directory -Force -Path $baseBinDir, $toolsBinDir | Out-Null
  $launcherBin = Join-Path $baseBinDir "zan-launcher.exe"
  $updaterBin = Join-Path $baseBinDir "zan-updater.exe"
  $chromeBin = Join-Path $work "chrome.exe"

  $probeSrc = Join-Path $work "chrome_probe.c"
  @'
#include <windows.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
/* A stand-in chrome.exe: records its image, its user, --user-data-dir and its command line in
   <user data>\chrome-probe.json, keeps a profile sentinel, or with --hold-lock
   stays up five minutes. */
static void json_string(FILE *f, const wchar_t *s) {
  char utf8[32768];
  WideCharToMultiByte(CP_UTF8, 0, s, -1, utf8, sizeof utf8, NULL, NULL);
  fputc('"', f);
  for (const char *p = utf8; *p; p++) {
    if (*p == '"' || *p == '\\') fputc('\\', f);
    fputc(*p, f);
  }
  fputc('"', f);
}
int wmain(int argc, wchar_t **argv) {
  static wchar_t exe[32768], ud[32768], path[32768], user[257];
  for (int i = 1; i < argc; i++) {
    if (wcscmp(argv[i], L"--hold-lock") == 0) { Sleep(5 * 60 * 1000); return 0; }
  }
  for (int i = 1; i < argc; i++) {
    if (wcsncmp(argv[i], L"--user-data-dir=", 16) == 0) wcscpy(ud, argv[i] + 16);
  }
  if (!ud[0]) return 2;
  GetModuleFileNameW(NULL, exe, 32768);
  SHCreateDirectoryExW(NULL, ud, NULL);
  DWORD n = 257;
  if (!GetUserNameW(user, &n)) user[0] = 0;
  swprintf(path, 32768, L"%ls\\chrome-probe.json", ud);
  FILE *f = _wfopen(path, L"wb");
  if (f) {
    fputs("{\"exe\":", f); json_string(f, exe);
    fputs(",\"user\":", f); json_string(f, user);
    fputs(",\"ud\":", f); json_string(f, ud);
    fputs(",\"cmd\":", f); json_string(f, GetCommandLineW());
    fputs("}", f);
    fclose(f);
  }
  swprintf(path, 32768, L"%ls\\profile-sentinel.json", ud);
  if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && (f = _wfopen(path, L"wb"))) {
    fputs("{\"keep\":true}", f);
    fclose(f);
  }
  return 0;
}
'@ | Set-Content -Path $probeSrc -Encoding UTF8

  # The release builds of ZanLauncher.exe and zan-updater.exe, as win-pion-build.mjs makes them, and the release
  # tool as buildPionTool does (in place: it links no resources), which every package-win-sfx.mjs below packs with.
  $pionBuild = Join-Path $repoRoot "scripts\release\win-pion-build.mjs"
  $releaseTool = Join-Path $toolsBinDir "zan-release-tool.exe"
  # Separate paths keep the short-wait E2E stubs out of production and T14 signed bundles.
  function Get-MachineStub([string]$ver, [string]$suffix = "") {
    Join-Path $work "zan-setup-machine-$ver$suffix.exe"
  }
  function Start-MachineStub([string]$ver, [string]$suffix = "") {
    $pkg = if ($suffix -eq "-e2e") { "setup/machine_e2e" } else { "setup/machine" }
    Start-Build "pion $pkg $ver" "node" @($pionBuild, $pkg, $ver, (Get-MachineStub $ver $suffix)) $repoRoot
  }
  $toolBuild = Start-Build "pion zan-release-tool" "node" @($pionBuild, "--tool", ".", $releaseTool, "--debug") $repoRoot
  $probeBuild = Start-Build "chrome probe" $env:CC @("-O1", "-D_CRT_SECURE_NO_WARNINGS", "-D_WINSOCK_DEPRECATED_NO_WARNINGS", $probeSrc, "-o", $chromeBin, "-lshell32", "-ladvapi32") $work
  $launcherBuild = Start-Build "pion launcher" "node" @($pionBuild, "launcher", "0.4.6", $launcherBin) $repoRoot
  $updaterBuild = Start-Build "pion updater" "node" @($pionBuild, "updater", "0.4.6", $updaterBin) $repoRoot
  Wait-Builds @($probeBuild)
  $stub46 = Start-MachineStub "0.4.6"
  Wait-Builds @($launcherBuild)
  $stub47 = Start-MachineStub "0.4.7"
  Wait-Builds @($toolBuild, $updaterBuild, $stub46, $stub47)
  foreach ($bin in @($launcherBin, $updaterBin, $chromeBin, $releaseTool)) {
    Assert-True (Test-Path -LiteralPath $bin) "build: missing $bin"
  }
  $e2eVersions = @("0.4.6", "0.4.7", "0.4.8")

  function New-Stage([string]$ver, [string]$lBin = "", [string]$uBin = "", [string]$suffix = "") {
    if (-not $lBin) { $lBin = $launcherBin }
    if (-not $uBin) { $uBin = $updaterBin }
    $stage = Join-Path $work "stage-$ver$suffix"
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    Copy-Item $chromeBin (Join-Path $stage "chrome.exe")
    Copy-Item $chromeBin (Join-Path $stage "chrome_crashpad_handler.exe")
    Copy-Item $chromeBin (Join-Path $stage "zan-sync.exe")
    Copy-Item $lBin (Join-Path $stage "ZanLauncher.exe")
    Copy-Item $uBin (Join-Path $stage "zan-updater.exe")
    Copy-Item (Join-Path $repoRoot "scripts\release\zan.ico") (Join-Path $stage "zan.ico")
    Set-Content -Path (Join-Path $stage "zan-version.json") -Value "{`"version`":`"$ver`",`"platform`":`"win32-x64`"}" -Encoding UTF8
    return $stage
  }

  function Get-SetupOut([string]$ver, [string]$suffix = "") {
    return Join-Path $work "Zan-Setup-$ver$suffix-sfx-win32-x64.exe"
  }

  # The release packaging path (package-win-sfx.mjs), unsigned, without the embedded UI: /S never starts it.
  # It packs in throwaway temp directories of its own, so several run side by side, all with the one release
  # tool built above (--packer) instead of each building its own.
  function Start-Setup([string]$ver, [string]$lBin = "", [string]$uBin = "", [string]$suffix = "") {
    $stage = New-Stage $ver $lBin $uBin $suffix
    $outExe = Get-SetupOut $ver $suffix
    $b = Start-Build "package-win-sfx.mjs --scope machine $ver$suffix" "node" @((Join-Path $repoRoot "scripts\release\package-win-sfx.mjs"), "--src", $stage, "--version", $ver, "--out", $outExe, "--scope", "machine", "--packer", $releaseTool, "--stub", (Get-MachineStub $ver $suffix), "--skip-signing") $repoRoot
    $b.Out = $outExe
    return $b
  }

  # T1-T11 need only 0.4.6 and 0.4.7: they pack alone, with the cores to themselves.
  $b46 = Start-Setup "0.4.6"
  $b47 = Start-Setup "0.4.7"
  Wait-Builds @($b46, $b47)
  $setup46 = $b46.Out
  $setup47 = $b47.Out

  # The T12-T17 e2e bundles build in one background pipeline while T1-T11 run: the zan_test_keys
  # zan-updater first (its packages compile once), the other e2e binaries at most three at a time,
  # then the three bundles. It is this script's own build functions in a child pwsh, so the stage
  # directories (T17 reads stage-0.4.7-e2e and stage-0.4.8-e2e) and installer names are the same.
  # The signed tests still need the production 0.4.8 stub, built alongside the launchers.
  Copy-Item $launcherBin (Join-Path $work "ZanLauncher-e2e-0.4.6.exe")
  $e2ePipelineScript = Join-Path $work "e2e-pipeline.ps1"
  $e2ePipelineBody = @'
. (Join-Path $repoRoot "scripts\release\win-pion-env.ps1")
Use-PionToolchain $repoRoot
$pionBuild = Join-Path $repoRoot "scripts\release\win-pion-build.mjs"
$t0 = Get-Date
function Write-Step([string]$msg) { Write-Host ("e2e pipeline +{0:N1}s: {1}" -f ((Get-Date) - $t0).TotalSeconds, $msg) }
# Each version carries its own VERSIONINFO, so a replaced binary always has another hash.
function Start-E2eLauncher([string]$v) {
  Start-Build "pion launcher e2e $v" "node" @($pionBuild, "launcher", $v, (Join-Path $work "ZanLauncher-e2e-$v.exe")) $repoRoot
}
function Start-E2eUpdater([string]$v) {
  Start-Build "pion updater_e2e $v" "node" @($pionBuild, "updater_e2e", $v, (Join-Path $work "zan-updater-e2e-$v.exe")) $repoRoot
}
try {
  $versions = @("0.4.6", "0.4.7", "0.4.8")
  Wait-Builds @(Start-E2eUpdater "0.4.6")
  Write-Step "zan-updater e2e 0.4.6"
  Wait-Builds @((Start-E2eLauncher "0.4.7"), (Start-E2eLauncher "0.4.8"), (Start-MachineStub "0.4.8"))
  Write-Step "ZanLauncher e2e 0.4.7 0.4.8 and machine stub 0.4.8"
  Wait-Builds @((Start-E2eUpdater "0.4.7"), (Start-E2eUpdater "0.4.8"))
  Write-Step "zan-updater e2e 0.4.7 0.4.8"
  Wait-Builds @($versions | ForEach-Object { Start-MachineStub $_ "-e2e" })
  Write-Step "machine stub e2e 0.4.6 0.4.7 0.4.8"
  Wait-Builds @($versions | ForEach-Object { Start-Setup $_ (Join-Path $work "ZanLauncher-e2e-$_.exe") (Join-Path $work "zan-updater-e2e-$_.exe") "-e2e" })
  Write-Step "e2e bundles (sfx) 0.4.6 0.4.7 0.4.8"

  # Build the historical service here. T15a signs it with the T14 certificate.
  $v0514Rev = "01999a6c0ae32f446742af77513fd0cd187c13fe"
  & git -C $repoRoot cat-file -e "$v0514Rev^{commit}" 2>$null
  if ($LASTEXITCODE -ne 0) {
    & git -C $repoRoot fetch --depth=1 origin $v0514Rev | Out-Host
    Assert-Eq $LASTEXITCODE 0 "T15a: fetch v0.5.14 commit $v0514Rev"
  }
  $v0514Src = Join-Path $work "v0514-src"
  $v0514Tar = Join-Path $work "v0514-updater.tar"
  New-Item -ItemType Directory -Force -Path $v0514Src | Out-Null
  & git -C $repoRoot archive --format=tar -o $v0514Tar $v0514Rev updater/pion | Out-Host
  Assert-Eq $LASTEXITCODE 0 "T15a: git archive $v0514Rev updater/pion"
  & tar -xf $v0514Tar -C $v0514Src | Out-Host
  Assert-Eq $LASTEXITCODE 0 "T15a: extract v0.5.14 updater/pion"
  # v0.5.14's own compiler builds its source and locks as they were; today's need not accept them.
  # Last build of this process, so nothing after it needs the current toolchain back.
  $v0514Pion = $env:ZAN_V0514_PION_ROOT
  if (-not $v0514Pion) { throw "T15a: ZAN_V0514_PION_ROOT must name the directory holding v0.5.14's .pion (updater-win-sfx in ci.yml)" }
  Use-PionToolchain $v0514Pion
  $v0514UpdaterBin = Join-Path $work "zan-updater-v0514-e2e.exe"
  & $env:PIONC build --locked (Join-Path $v0514Src "updater\pion\updater_e2e") -o $v0514UpdaterBin | Out-Host
  Assert-Eq $LASTEXITCODE 0 "T15a: build real v0.5.14 updater_e2e"
  Write-Step "v0.5.14 service"
} catch {
  Write-Host "e2e pipeline FAILED: $($_ | Out-String)"
  exit 1
} finally {
  foreach ($bp in $buildProcs) {
    if (-not $bp.HasExited -and $bp.Id -gt 0) {
      & taskkill.exe /T /F /PID $bp.Id 2>&1 | Out-Null
    }
  }
}
'@
  @(
    'param([string]$work, [string]$repoRoot, [string]$chromeBin, [string]$releaseTool)'
    '$ErrorActionPreference = "Stop"'
    '$buildProcs = @()'
    @("Assert-Eq", "Start-Build", "Wait-Builds", "Get-MachineStub", "Start-MachineStub", "New-Stage", "Get-SetupOut", "Start-Setup") | ForEach-Object {
      (Get-Command $_ -CommandType Function).ScriptBlock.Ast.Extent.Text
    }
    $e2ePipelineBody
  ) -join "`n" | Set-Content -Path $e2ePipelineScript -Encoding UTF8
  $e2ePipeline = Start-Build "e2e pipeline" (Get-Process -Id $PID).Path @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $e2ePipelineScript, "-work", $work, "-repoRoot", $repoRoot, "-chromeBin", $chromeBin, "-releaseTool", $releaseTool) $work

  # T1: Reject custom /D= root
  $customDir = Join-Path $work "CustomRoot"
  $rc = Invoke-Setup $setup46 "/S /D=$customDir"
  Assert-Eq $rc 11 "T1: /D= override must fail with rc=11"
  Assert-True (-not (Test-Path $customDir)) "T1: custom root must not be created"
  Write-Host "PASS T1: /D= custom root rejected (rc=$rc)"

  # T2: Reject pre-existing reparse point (junction)
  $jTarget = Join-Path $work "junction-target"
  New-Item -ItemType Directory -Force -Path $jTarget | Out-Null
  cmd /c mklink /J "$installDir" "$jTarget" | Out-Null
  Assert-Eq $LASTEXITCODE 0 "mklink /J"
  $rc = Invoke-Setup $setup46 "/S"
  Assert-Eq $rc 12 "T2: junction target must be rejected with rc=12"
  Assert-True (-not (Test-Path (Join-Path $jTarget "Application"))) "T2: junction target must remain untouched"
  Remove-IfExists $installDir
  Write-Host "PASS T2: pre-existing reparse point rejected (rc=$rc)"

  # T3: Reject pre-existing standard-user-writable directory
  New-Item -ItemType Directory -Force -Path $installDir | Out-Null
  & "$env:SystemRoot\System32\icacls.exe" $installDir /grant "*S-1-5-32-545:(OI)(CI)M" /Q | Out-Null
  Assert-Eq $LASTEXITCODE 0 "icacls grant Users M"
  $rc = Invoke-Setup $setup46 "/S"
  Assert-Eq $rc 13 "T3: non-admin writable dir must be rejected with rc=13"
  Remove-IfExists $installDir
  Write-Host "PASS T3: pre-existing standard-user-writable directory rejected (rc=$rc)"

  # T3b: Reject safe root with unsafe writable child Application subtree
  New-Item -ItemType Directory -Force -Path (Join-Path $installDir "Application") | Out-Null
  Set-Content -Path (Join-Path $installDir ".zan-installed") -Value "zan=0.4.5`r`nlayout=machine-application-v1`r`n" -Encoding UTF8
  & "$env:SystemRoot\System32\icacls.exe" (Join-Path $installDir "Application") /grant "*S-1-5-32-545:(OI)(CI)M" /Q | Out-Null
  Assert-Eq $LASTEXITCODE 0 "icacls grant Users M on child Application"
  $rc = Invoke-Setup $setup46 "/S"
  Assert-Eq $rc 13 "T3b: unsafe child Application ACL must be rejected with rc=13"
  Remove-IfExists $installDir
  Write-Host "PASS T3b: safe root with unsafe child Application ACL rejected (rc=$rc)"

  # T4: Reject pre-existing non-empty unowned directory
  New-Item -ItemType Directory -Force -Path $installDir | Out-Null
  Set-Content -Path (Join-Path $installDir "foreign.txt") -Value "do-not-touch" -Encoding UTF8
  $rc = Invoke-Setup $setup46 "/S"
  if ($rc -ne 14) { Write-Host "T4 SDDL: $((Get-Acl $installDir).Sddl)" }
  Assert-Eq $rc 14 "T4: unowned non-empty dir must be rejected with rc=14"
  Assert-True (Test-Path (Join-Path $installDir "foreign.txt")) "T4: foreign.txt must survive"
  Remove-IfExists $installDir
  Write-Host "PASS T4: pre-existing unowned non-empty directory rejected (rc=$rc)"

  # T5: Clean PF64 install (0.4.6)
  $rc = Invoke-Setup $setup46 "/S"
  Assert-Eq $rc 0 "T5: clean install 0.4.6"
  foreach ($rel in @("Application\chrome.exe", "Application\zan-version.json", "Application\zan-updater.exe", "ZanLauncher.exe", "zan-updater.exe", "zan.ico", ".zan-installed", "Uninstall.exe")) {
    Assert-True (Test-Path (Join-Path $installDir $rel)) "T5: missing $rel"
  }
  Assert-ExeVersionResource $setup46 "0.4.6" "T5: setup46" "Zan Setup" "Zan-Setup.exe"
  Assert-ExeVersionResource (Join-Path $installDir "ZanLauncher.exe") "0.4.6" "T5: ZanLauncher.exe" "Zan" "ZanLauncher.exe"
  Assert-ExeVersionResource (Join-Path $installDir "zan-updater.exe") "0.4.6" "T5: zan-updater.exe" "Zan Updater" "zan-updater.exe"
  Assert-ExeVersionResource (Join-Path $installDir "Application\zan-updater.exe") "0.4.6" "T5: Application\zan-updater.exe" "Zan Updater" "zan-updater.exe"
  Assert-ExeVersionResource (Join-Path $installDir "Uninstall.exe") "0.4.6" "T5: Uninstall.exe" "Zan Setup" "Zan-Setup.exe"
  Assert-True (-not (Test-Path (Join-Path $installDir "current.json"))) "T5: no current.json in fixed Application layout"
  Assert-True (@(Get-ChildItem -Path $installDir -Filter "app-*" -ErrorAction SilentlyContinue).Count -eq 0) "T5: no app-* dirs"
  $svc = Get-Service ZanUpdateService -ErrorAction SilentlyContinue
  Assert-True ($null -ne $svc) "T5: ZanUpdateService must be installed"
  Assert-Eq ([string]$svc.StartType) "Manual" "T5: ZanUpdateService StartType must be Manual (DEMAND_START)"
  Assert-Eq ([string]$svc.Status) "Stopped" "T5: ZanUpdateService must be Stopped on idle"
  $svcQc = (& sc.exe qc ZanUpdateService | Out-String)
  Assert-True ($svcQc.Contains('"' + (Join-Path $installDir 'zan-updater.exe') + '" service-run')) "T5: ZanUpdateService binPath mismatch: $svcQc"
  $svcSddl = ((& sc.exe sdshow ZanUpdateService | Out-String).Trim())
  Assert-True ($svcSddl.Contains("(A;;LCRP;;;IU)")) "T5: ZanUpdateService SDDL must grant LCRP to IU: $svcSddl"
  Assert-True (-not ($svcSddl -match '\(A;;[^;]*(DC|WD|WO|WP|DT|SD|SW|CC|GA|GW)[^;]*;;;(IU|AU|BU|WD)\)')) "T5: ZanUpdateService SDDL must not grant write/config/delete/stop to non-admins: $svcSddl"
  Assert-True ($null -eq (Get-ScheduledTask -TaskName ZanUpdateTaskMachine -ErrorAction SilentlyContinue)) "T5: no ZanUpdateTaskMachine"

  # Verify 64-bit HKLM registry keys and zero HKCU keys
  $uninstKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
  Assert-Eq (Get-ItemPropertyValue $uninstKey "DisplayVersion") "0.4.6" "T5: HKLM DisplayVersion"
  Assert-Eq (Get-ItemPropertyValue $uninstKey "InstallLocation") $installDir "T5: HKLM InstallLocation"
  $t5InboxName = Get-ItemPropertyValue $uninstKey "UpdateInboxName"
  Assert-True ($t5InboxName -match '^ZanUpdateInbox-[0-9a-f]{32}$') "T5: UpdateInboxName must be randomized: $t5InboxName"
  $t5InboxDir = Join-Path $env:ProgramData $t5InboxName
  Assert-True (Test-Path -LiteralPath $t5InboxDir) "T5: update inbox dir must exist: $t5InboxDir"
  Assert-True (Test-Path "HKLM:\SOFTWARE\Clients\StartMenuInternet\Zan\Capabilities") "T5: HKLM StartMenuInternet"
  Assert-True (Test-Path "HKLM:\SOFTWARE\Classes\ZanHTML\shell\open\command") "T5: HKLM ZanHTML"
  Assert-Eq (Get-ItemPropertyValue "HKLM:\SOFTWARE\RegisteredApplications" "Zan") "Software\Clients\StartMenuInternet\Zan\Capabilities" "T5: HKLM RegisteredApplications"
  Assert-True (-not (Test-Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan")) "T5: HKCU Uninstall must not exist"

  # Verify public Start Menu & Desktop shortcuts
  $wsh = New-Object -ComObject WScript.Shell
  $smLnk = "C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Zan\Zan.lnk"
  $smUninstLnk = "C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Zan\Uninstall Zan.lnk"
  $deskLnk = "C:\Users\Public\Desktop\Zan.lnk"
  Assert-Eq ($wsh.CreateShortcut($smLnk).TargetPath) (Join-Path $installDir "ZanLauncher.exe") "T5: Start Menu shortcut target"
  Assert-Eq ($wsh.CreateShortcut($smUninstLnk).TargetPath) (Join-Path $installDir "Uninstall.exe") "T5: Uninstall shortcut target"
  Assert-Eq ($wsh.CreateShortcut($deskLnk).TargetPath) (Join-Path $installDir "ZanLauncher.exe") "T5: Desktop shortcut target"
  Write-Host "PASS T5: clean PF64 install, HKLM64, and public shortcuts verified"

  # T5b: the release root zan-updater.exe (not the E2E build) refuses a test-key envelope with an unsigned Setup.
  $env:ZAN_WIN_E2E_SETUP47 = $setup47
  try {
    & python -X utf8 $machineE2e release-refuses --tool $releaseTool
    Assert-Eq $LASTEXITCODE 0 "T5b: the release updater refuses test keys and unsigned Setups"
  } finally {
    Remove-Item Env:ZAN_WIN_E2E_SETUP47 -ErrorAction SilentlyContinue
  }
  Write-Host "PASS T5b: the release root updater trusts no test key and runs no unsigned Setup"

  # T6: Real standard-user ACL enforcement (write/rename/delete fail) + standard-user launch with own Profile
  $waitClock = [Diagnostics.Stopwatch]::StartNew()
  $stdSetup = Wait-StdUserSetup
  $stdWarmup = $stdSetup.Proc
  $stdWarmup.WaitForExit()
  Write-Host ("setup: standard user $stdUser (netapi32): Add-Type {0} ms, NetUserAdd+group {1} ms, profile logon {2} ms" -f $stdSetup.AddTypeMs, $stdSetup.UserMs, $stdSetup.LogonMs)
  Write-Host ("standard-user profile warmup: exit {0}, {1:N1}s since start, T6 waited {2} ms for it" -f $stdWarmup.ExitCode, ((Get-Date) - $stdWarmupStarted).TotalSeconds, $waitClock.ElapsedMilliseconds)
  if ($stdWarmup.ExitCode -ne 0) {
    if (Test-Path $stdWarmupErr) { Write-Host (Get-Content $stdWarmupErr -Raw) }
    throw "ASSERTION FAILED (T6: standard user profile warmup failed): exit=$($stdWarmup.ExitCode)"
  }
  Remove-Item $stdWarmupErr -Force -ErrorAction SilentlyContinue

  $stdResultFile = Join-Path $env:PUBLIC "zan-std-test-result.txt"
  if (Test-Path $stdResultFile) { Remove-Item $stdResultFile -Force }
  $stdScript = Join-Path $env:PUBLIC "zan-std-test.ps1"
  @"
`$ErrorActionPreference = 'Stop'
`$env:USERPROFILE = 'C:\Users\$stdUser'
`$env:LOCALAPPDATA = 'C:\Users\$stdUser\AppData\Local'
`$inst = '$installDir'
`$log = @()
foreach (`$op in @(
  @{ Name='write-root'; Action={ [IO.File]::WriteAllText((Join-Path `$inst 'unauth.tmp'), 'x') } },
  @{ Name='write-app'; Action={ [IO.File]::WriteAllText((Join-Path `$inst 'Application\unauth.tmp'), 'x') } },
  @{ Name='rename-chrome'; Action={ Rename-Item (Join-Path `$inst 'Application\chrome.exe') 'chrome.hijack.exe' } },
  @{ Name='delete-ver'; Action={ Remove-Item (Join-Path `$inst 'Application\zan-version.json') -Force } },
  @{ Name='svc-config'; Action={ & sc.exe config ZanUpdateService start= auto 2>&1 | Out-Null; if (`$LASTEXITCODE -ne 0) { throw "denied" } } },
  @{ Name='svc-sdset'; Action={ & sc.exe sdset ZanUpdateService 'D:(A;;GA;;;WD)' 2>&1 | Out-Null; if (`$LASTEXITCODE -ne 0) { throw "denied" } } },
  @{ Name='svc-delete'; Action={ & sc.exe delete ZanUpdateService 2>&1 | Out-Null; if (`$LASTEXITCODE -ne 0) { throw "denied" } } }
)) {
  `$denied = `$false
  try { & `$op.Action } catch { `$denied = `$true }
  if (-not `$denied) { throw "Standard user unexpectedly succeeded in `$(`$op.Name)" }
  `$log += "DENIED:`$(`$op.Name)"
}
$seedLastCheck
`$lp = Start-Process -FilePath (Join-Path `$inst 'ZanLauncher.exe') -Wait -PassThru -NoNewWindow
if (`$lp.ExitCode -ne 0) { throw "Standard-user ZanLauncher exited `$(`$lp.ExitCode)" }
`$probePath = Join-Path `$env:LOCALAPPDATA 'Zan\User Data\chrome-probe.json'
`$dl = (Get-Date).AddSeconds(10)
while (-not (Test-Path `$probePath) -and (Get-Date) -lt `$dl) { Start-Sleep -Milliseconds 100 }
if (-not (Test-Path `$probePath)) { throw "Standard-user chrome-probe.json not written at `$probePath" }
`$log += "LAUNCH:OK"
`$log -join [Environment]::NewLine | Set-Content -Path '$stdResultFile' -Encoding UTF8
"@ | Set-Content -Path $stdScript -Encoding UTF8

  $stdErrFile = Join-Path $env:PUBLIC "zan-std-test-err.txt"
  if (Test-Path $stdErrFile) { Remove-Item $stdErrFile -Force }
  $sp = Start-Process -FilePath (Get-Process -Id $PID).Path -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $stdScript) -Credential $cred -LoadUserProfile -WindowStyle Hidden -RedirectStandardError $stdErrFile -Wait -PassThru
  if ($sp.ExitCode -ne 0) {
    if (Test-Path $stdErrFile) { Write-Host (Get-Content $stdErrFile -Raw) }
    throw "ASSERTION FAILED (T6: standard user test script failed): exit=$($sp.ExitCode)"
  }
  Remove-Item $stdErrFile -Force -ErrorAction SilentlyContinue
  $stdOut = Get-Content $stdResultFile -Raw
  foreach ($tok in @("DENIED:write-root", "DENIED:write-app", "DENIED:rename-chrome", "DENIED:delete-ver", "DENIED:svc-config", "DENIED:svc-sdset", "DENIED:svc-delete", "LAUNCH:OK")) {
    Assert-True ($stdOut.Contains($tok)) "T6: missing $tok in standard user output: $stdOut"
  }
  $stdProfileDir = "C:\Users\$stdUser\AppData\Local\Zan\User Data"
  $probeJson = Get-Content (Join-Path $stdProfileDir "chrome-probe.json") -Raw | ConvertFrom-Json
  Assert-Eq $probeJson.exe (Join-Path $installDir "Application\chrome.exe") "T6: launched chrome.exe path"
  Assert-Eq $probeJson.user $stdUser "T6: launched as standard user"
  Assert-Eq $probeJson.ud $stdProfileDir "T6: standard user profile dir"
  Assert-True (Test-Path (Join-Path $stdProfileDir "profile-sentinel.json")) "T6: profile sentinel created"
  Remove-Item $stdScript, $stdResultFile -Force -ErrorAction SilentlyContinue
  Write-Host "PASS T6: standard-user write/rename/delete denied & launch uses standard user Profile"

  # T8: Clean in-place upgrade 0.4.6 -> 0.4.7 in fixed Application\
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T8: upgrade 0.4.6 -> 0.4.7"
  Assert-Eq ([IO.File]::ReadAllText((Join-Path $installDir ".zan-installed"))) "zan=0.4.7`r`nlayout=machine-application-v1`r`n" "T8: clean v1 marker"
  Assert-True (-not (Test-Path (Join-Path $installDir "current.json"))) "T8: no current.json"
  $verNow = (Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version
  Assert-Eq $verNow "0.4.7" "T8: upgraded version"
  Assert-Eq (Get-ItemPropertyValue $uninstKey "DisplayVersion") "0.4.7" "T8: HKLM DisplayVersion updated"
  # setup47 carries the 0.4.7 machine stub (installed as Uninstall.exe); per-version launcher/updater upgrades are verified in T12c -> 0.4.8.
  Assert-ExeVersionResource $setup47 "0.4.7" "T8: setup47" "Zan Setup" "Zan-Setup.exe"
  Assert-ExeVersionResource (Join-Path $installDir "Uninstall.exe") "0.4.7" "T8: Uninstall.exe" "Zan Setup" "Zan-Setup.exe"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.old"))) "T8: Application.old cleaned"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.staging"))) "T8: Application.staging cleaned"
  Write-Host "PASS T8: clean upgrade 0.4.6 -> 0.4.7 succeeded"

  # T9: Crash-point recovery (all 3 swap breakpoints)
  # BP1: Interrupted during staging (Application intact + partial Application.staging)
  New-Item -ItemType Directory -Force -Path (Join-Path $installDir "Application.staging") | Out-Null
  Set-Content -Path (Join-Path $installDir "Application.staging\partial.tmp") -Value "partial" -Encoding UTF8
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T9-BP1: recovery from partial staging"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.staging"))) "T9-BP1: staging cleaned"
  Assert-Eq ((Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version) "0.4.7" "T9-BP1: version 0.4.7"

  # BP2: Interrupted between rename 1 (Application -> Application.old) and rename 2 (Application missing!)
  Rename-Item (Join-Path $installDir "Application") "Application.old"
  New-Item -ItemType Directory -Force -Path (Join-Path $installDir "Application.staging") | Out-Null
  Set-Content -Path (Join-Path $installDir "Application.staging\partial.tmp") -Value "partial" -Encoding UTF8
  # Both root launcher AND launcher inside Application.old must refuse to launch
  $lpBroken = Start-Process -FilePath (Join-Path $installDir "ZanLauncher.exe") -Wait -PassThru -NoNewWindow
  Assert-True ($lpBroken.ExitCode -ne 0) "T9-BP2: root ZanLauncher must refuse to launch Application.old/staging (got $($lpBroken.ExitCode))"
  $lpOld = Start-Process -FilePath (Join-Path $installDir "Application.old\ZanLauncher.exe") -Wait -PassThru -NoNewWindow
  Assert-True ($lpOld.ExitCode -ne 0) "T9-BP2: Application.old\ZanLauncher must refuse portable fallback (got $($lpOld.ExitCode))"

  # BP2-LOCKED: Recovery failure (unremovable partial Application.staging) must exit rc=15,
  # preserve Application.old intact, and NEVER promote unverified Application.old into Application
  New-Item -ItemType Directory -Force -Path (Join-Path $installDir "Application.staging") | Out-Null
  $lockStream = [IO.File]::Open((Join-Path $installDir "Application.staging\locked.tmp"), [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
  try {
    $rc = Invoke-Setup $setup47 "/S"
    Assert-Eq $rc 15 "T9-BP2-LOCKED: failed recovery must exit rc=15"
    Assert-True (Test-Path (Join-Path $installDir "Application.old\chrome.exe")) "T9-BP2-LOCKED: Application.old\chrome.exe must be preserved"
    Assert-True (Test-Path (Join-Path $installDir "Application.old\zan-version.json")) "T9-BP2-LOCKED: Application.old\zan-version.json must be preserved"
    Assert-True (-not (Test-Path (Join-Path $installDir "Application\chrome.exe"))) "T9-BP2-LOCKED: unverified Application.old must not be promoted into Application"
    $lpStillRefused = Start-Process -FilePath (Join-Path $installDir "ZanLauncher.exe") -Wait -PassThru -NoNewWindow
    Assert-True ($lpStillRefused.ExitCode -ne 0) "T9-BP2-LOCKED: launcher must refuse to start unverified old payload"
  } finally {
    $lockStream.Dispose()
  }
  Remove-Item -LiteralPath (Join-Path $installDir "Application.staging") -Recurse -Force

  # Now retry Setup after lock released -> converges cleanly
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T9-BP2: recovery when Application missing and Application.old exists"
  Assert-True (Test-Path (Join-Path $installDir "Application\chrome.exe")) "T9-BP2: Application restored/committed"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.old"))) "T9-BP2: Application.old cleaned"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.staging"))) "T9-BP2: Application.staging cleaned"

  # BP3: Interrupted after rename 2 before removing Application.old
  Copy-Item -Recurse (Join-Path $installDir "Application") (Join-Path $installDir "Application.old")
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T9-BP3: recovery with leftover Application.old"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.old"))) "T9-BP3: Application.old cleaned"
  Write-Host "PASS T9: all upgrade crash-point recovery states & locked-old preservation verified"

  # T10a: Uninstall & Setup reject safe dirs when an existing file has an independent writable ACL,
  # preserving original file, tree, shortcuts, and HKLM keys untouched
  $launcherFile = Join-Path $installDir "ZanLauncher.exe"
  & "$env:SystemRoot\System32\icacls.exe" $launcherFile /grant "*S-1-5-32-545:(M)" /Q | Out-Null
  Assert-Eq $LASTEXITCODE 0 "icacls grant Users M on existing ZanLauncher.exe"
  $rcFileAcl = Invoke-Setup $setup47 "/S"
  Assert-Eq $rcFileAcl 13 "T10a-setup: Setup with unsafe existing root file ACL must fail with rc=13"
  $uninstExe = Join-Path $installDir "Uninstall.exe"
  $upFileAcl = Start-Process -FilePath $uninstExe -ArgumentList "/S _?=$installDir" -Wait -PassThru -NoNewWindow
  Assert-Eq $upFileAcl.ExitCode 13 "T10a-uninst-file: Uninstall with unsafe existing root file ACL must fail with rc=13"
  Assert-True (Test-Path $uninstKey) "T10a-file: HKLM Uninstall key must remain"
  Assert-True (Test-Path $smLnk) "T10a-file: Start Menu shortcut must remain"
  Assert-True (Test-Path $launcherFile) "T10a-file: ZanLauncher.exe must remain"
  & "$env:SystemRoot\System32\icacls.exe" $launcherFile /remove:g "*S-1-5-32-545" /Q | Out-Null
  Assert-Eq $LASTEXITCODE 0 "icacls restore ZanLauncher.exe ACL"

  & "$env:SystemRoot\System32\icacls.exe" (Join-Path $installDir "Application") /grant "*S-1-5-32-545:(OI)(CI)M" /Q | Out-Null
  Assert-Eq $LASTEXITCODE 0 "icacls grant Users M before uninstall negative test"
  $upBad = Start-Process -FilePath $uninstExe -ArgumentList "/S _?=$installDir" -Wait -PassThru -NoNewWindow
  Assert-Eq $upBad.ExitCode 13 "T10a: uninstall with unsafe child ACL must fail with rc=13"
  Assert-True (Test-Path $uninstKey) "T10a: HKLM Uninstall key must remain after refused uninstall"
  Assert-True (Test-Path $smLnk) "T10a: Start Menu shortcut must remain after refused uninstall"
  Assert-True (Test-Path (Join-Path $installDir "Application\chrome.exe")) "T10a: Application tree must remain after refused uninstall"
  & "$env:SystemRoot\System32\icacls.exe" (Join-Path $installDir "Application") /remove:g "*S-1-5-32-545" /Q | Out-Null
  Assert-Eq $LASTEXITCODE 0 "icacls restore Application ACL"
  Write-Host "PASS T10a: setup & uninstall rejected unsafe file/child ACLs before mutating registry/shortcuts/files"

  # T10b-LOCKED: Uninstall with a locked resource file inside Application must fail rc=15,
  # keeping HKLM Uninstall entry, shortcuts, marker, Uninstall.exe, and Profile intact for retry
  $lockedRes = Join-Path $installDir "Application\resource.pak"
  $resLock = [IO.File]::Open($lockedRes, [IO.FileMode]::OpenOrCreate, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
  try {
    $upLocked = Start-Process -FilePath $uninstExe -ArgumentList "/S _?=$installDir" -Wait -PassThru -NoNewWindow
    Assert-Eq $upLocked.ExitCode 15 "T10b-LOCKED: uninstall with locked resource must fail with rc=15"
    Assert-True (Test-Path $uninstKey) "T10b-LOCKED: HKLM Uninstall key must remain for retry"
    Assert-True (Test-Path $smLnk) "T10b-LOCKED: Start Menu shortcut must remain for retry"
    Assert-True (Test-Path (Join-Path $installDir ".zan-installed")) "T10b-LOCKED: .zan-installed must remain for retry"
    Assert-True (Test-Path $uninstExe) "T10b-LOCKED: Uninstall.exe must remain for retry"
    Assert-True (Test-Path (Join-Path $stdProfileDir "profile-sentinel.json")) "T10b-LOCKED: standard user Profile must remain"
  } finally {
    $resLock.Dispose()
  }
  Write-Host "PASS T10b-LOCKED: locked-file uninstall failed rc=15 while preserving retry entry & Profile"

  # T10b-ROOT-LOCKED: Uninstall with a locked root payload file (zan.ico) must also fail rc=15,
  # keeping HKLM Uninstall entry, shortcuts, marker, Uninstall.exe, and Profile intact for retry
  $lockedIco = Join-Path $installDir "zan.ico"
  $icoLock = [IO.File]::Open($lockedIco, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
  try {
    $upRootLocked = Start-Process -FilePath $uninstExe -ArgumentList "/S _?=$installDir" -Wait -PassThru -NoNewWindow
    Assert-Eq $upRootLocked.ExitCode 15 "T10b-ROOT-LOCKED: uninstall with locked zan.ico must fail with rc=15"
    Assert-True (Test-Path $uninstKey) "T10b-ROOT-LOCKED: HKLM Uninstall key must remain for retry"
    Assert-True (Test-Path $smLnk) "T10b-ROOT-LOCKED: Start Menu shortcut must remain for retry"
    Assert-True (Test-Path (Join-Path $installDir ".zan-installed")) "T10b-ROOT-LOCKED: .zan-installed must remain for retry"
    Assert-True (Test-Path $uninstExe) "T10b-ROOT-LOCKED: Uninstall.exe must remain for retry"
    Assert-True (Test-Path (Join-Path $stdProfileDir "profile-sentinel.json")) "T10b-ROOT-LOCKED: standard user Profile must remain"
  } finally {
    $icoLock.Dispose()
  }
  Write-Host "PASS T10b-ROOT-LOCKED: locked root zan.ico uninstall failed rc=15 while preserving retry entry & Profile"

  # T10b: Retry admin uninstall after lock released removes all machine artifacts and preserves standard-user Profile
  Start-Process -FilePath $uninstExe -ArgumentList "/S" -NoNewWindow | Out-Null
  $deadline = (Get-Date).AddSeconds(30)
  while ((Test-Path $installDir) -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 250
  }
  if (Test-Path $installDir) {
    $leftovers = @(Get-ChildItem -LiteralPath $installDir -Recurse -Force -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
    $leftoverSummary = if ($leftovers.Count -gt 0) { $leftovers -join ", " } else { "(empty directory)" }
    Assert-True $false "T10b: $installDir must be completely removed after uninstall; remaining: $leftoverSummary"
  }
  Assert-True ($null -eq (Get-Service ZanUpdateService -ErrorAction SilentlyContinue)) "T10b: ZanUpdateService must be removed after uninstall"
  Assert-True (-not (Test-Path -LiteralPath $t5InboxDir)) "T10b: update inbox dir must be removed after uninstall"
  Assert-True (-not (Test-Path $uninstKey)) "T10b: HKLM Uninstall key must be removed"
  Assert-True (-not (Test-Path "HKLM:\SOFTWARE\Clients\StartMenuInternet\Zan")) "T10b: HKLM StartMenuInternet must be removed"
  Assert-True (-not (Test-Path "HKLM:\SOFTWARE\Classes\ZanHTML")) "T10b: HKLM ZanHTML must be removed"
  Assert-True (-not (Test-Path $smLnk)) "T10b: Start Menu shortcut must be removed"
  Assert-True (-not (Test-Path $deskLnk)) "T10b: Desktop shortcut must be removed"
  Assert-True (Test-Path (Join-Path $stdProfileDir "profile-sentinel.json")) "T10b: standard user Profile must be preserved"
  Write-Host "PASS T10b: admin uninstall removed all machine state and preserved user Profile"

  # T11: First-install interrupted mid-staging (empty PF64 with only .zan-staging.tmp or .zan-staging)
  # T11a: .zan-staging.tmp + foreign file MUST still be rejected (rc=14)
  New-Item -ItemType Directory -Force -Path $installDir | Out-Null
  New-Item -ItemType File -Force -Path (Join-Path $installDir ".zan-staging.tmp") | Out-Null
  Set-Content -Path (Join-Path $installDir "foreign.txt") -Value "keep" -Encoding UTF8
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 14 "T11a: .zan-staging.tmp with foreign file must be rejected with rc=14"
  Remove-Item (Join-Path $installDir "foreign.txt") -Force

  # T11b: Only 0-byte .zan-staging.tmp (interrupted before MoveFileExW) recovers cleanly
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T11b: recovery from 0-byte .zan-staging.tmp interruption"
  Assert-True (Test-Path (Join-Path $installDir "Application\chrome.exe")) "T11b: Application installed"
  Assert-True (-not (Test-Path (Join-Path $installDir ".zan-staging.tmp"))) "T11b: .zan-staging.tmp cleaned"
  Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -NoNewWindow | Out-Null
  $deadline = (Get-Date).AddSeconds(30)
  while ((Test-Path $installDir) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
  Assert-True (-not (Test-Path $installDir)) "T11b: cleanup uninstall"

  # T11c: Full .zan-staging + partial Application.staging recovers cleanly
  New-Item -ItemType Directory -Force -Path (Join-Path $installDir "Application.staging") | Out-Null
  Set-Content -Path (Join-Path $installDir ".zan-staging") -Value "zan=0.4.6`r`nlayout=machine-application-v1`r`n" -Encoding UTF8
  Set-Content -Path (Join-Path $installDir "Application.staging\partial.tmp") -Value "partial" -Encoding UTF8
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T11c: recovery from interrupted first install (staging-only)"
  Assert-True (Test-Path (Join-Path $installDir "Application\chrome.exe")) "T11c: Application installed"
  Assert-True (-not (Test-Path (Join-Path $installDir "Application.staging"))) "T11c: Application.staging cleaned"
  Assert-True (-not (Test-Path (Join-Path $installDir ".zan-staging"))) "T11c: .zan-staging cleaned"
  # Final cleanup uninstall
  Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -NoNewWindow | Out-Null
  $deadline = (Get-Date).AddSeconds(30)
  while ((Test-Path $installDir) -and (Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds 250
  }
  Assert-True (-not (Test-Path $installDir)) "T11c: final cleanup uninstall"
  Write-Host "PASS T11: first-install .zan-staging.tmp & staging-only interruptions recovered cleanly"

  # T12: Real PF64 root zan-updater.exe process self-replacement E2E (0.4.6 -> 0.4.7 -> 0.4.8)
  # + non-admin denial + remote-input rejection before ProgramData creation
  $progDataZan = Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::CommonApplicationData)) "Zan"
  Remove-IfExists $progDataZan

  Wait-Builds @($e2ePipeline)
  Write-Host (Get-Content -Raw -LiteralPath "$($e2ePipeline.Log).out.txt" -ErrorAction SilentlyContinue)
  $e2eSetups = @{}
  foreach ($v in $e2eVersions) {
    $e2eSetups[$v] = Get-SetupOut $v "-e2e"
    Assert-True (Test-Path -LiteralPath $e2eSetups[$v]) "e2e pipeline: missing $($e2eSetups[$v])"
  }
  $rc = Invoke-Setup $e2eSetups["0.4.6"] "/S"
  Assert-Eq $rc 0 "T12: install 0.4.6 e2e bundle"

  # T7: Running Application\chrome.exe, standalone chrome_crashpad_handler.exe, or zan-sync.exe blocks repair/upgrade/uninstall with rc=3 without damaging 0.4.6 or ZanUpdateService.
  foreach ($busyExeName in @("chrome.exe", "chrome_crashpad_handler.exe", "zan-sync.exe")) {
    $appBusy = Join-Path $installDir "Application\$busyExeName"
    $heldProc = Start-Process -FilePath $appBusy -ArgumentList "--hold-lock" -PassThru -NoNewWindow
    Start-Sleep -Milliseconds 400
    Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 3 "T7 ($busyExeName): busy same-version repair"
    Assert-Eq (Invoke-Setup $e2eSetups["0.4.7"] "/S") 3 "T7 ($busyExeName): busy upgrade blocked"
    Assert-Eq ((Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version) "0.4.6" "T7 ($busyExeName): 0.4.6 untouched"
    Assert-True (-not $heldProc.HasExited -and (Test-Path $appBusy)) "T7 ($busyExeName): running process survived"
    $busy = Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -Wait -PassThru -NoNewWindow
    Assert-Eq $busy.ExitCode 3 "T7 ($busyExeName): running process blocks uninstall"
    Assert-True (Test-Path (Join-Path $installDir "Application\chrome.exe")) "T7 ($busyExeName): Application tree intact"
    Assert-True ($null -ne (Get-Service ZanUpdateService -ErrorAction SilentlyContinue)) "T7 ($busyExeName): ZanUpdateService preserved"
    Stop-Process -Id $heldProc.Id -Force
    $heldProc.WaitForExit(5000) | Out-Null
    $heldProc = $null
  }
  Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 0 "T7: same-version repair succeeds after busy process exits"
  Assert-Eq ((Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version) "0.4.6" "T7: 0.4.6 intact after post-exit repair"
  Assert-True ($null -ne (Get-Service ZanUpdateService -ErrorAction SilentlyContinue)) "T7: ZanUpdateService present after post-exit repair"
  Write-Host "PASS T7: busy chrome.exe, chrome_crashpad_handler.exe, and zan-sync.exe blocked repair/upgrade/uninstall (rc=3) with 0.4.6 and service preserved, then retry succeeded"

  $rootUpdater = Join-Path $installDir "zan-updater.exe"
  $rootLauncher = Join-Path $installDir "ZanLauncher.exe"
  Assert-True (Test-Path $rootUpdater) "T12: root zan-updater.exe must be installed outside Application\"

  # Reset ProgramData\Zan so T12a/T12b verify machine-apply creates it only after privilege and path checks.
  Remove-IfExists $progDataZan
  # T12a: Standard user invoking root zan-updater.exe machine-apply MUST exit 5 with zero ProgramData side effects
  $nonAdminProc = Start-Process -FilePath $rootUpdater -ArgumentList "machine-apply --envelope C:\nonexistent.json --installer C:\nonexistent.exe" -Credential $cred -WorkingDirectory $installDir -Wait -PassThru -NoNewWindow
  Assert-Eq $nonAdminProc.ExitCode 5 "T12a: non-admin machine-apply must exit 5"
  Assert-True (-not (Test-Path $progDataZan)) "T12a: non-admin machine-apply must not create ProgramData\Zan"

  # T12b: Admin invoking machine-apply with UNC/remote paths MUST fail BEFORE creating ProgramData\Zan
  $uncProc = Start-Process -FilePath $rootUpdater -ArgumentList 'machine-apply --envelope \\localhost\c$\bad.json --installer \\localhost\c$\bad.exe' -WorkingDirectory $installDir -Wait -PassThru -NoNewWindow
  Assert-Eq $uncProc.ExitCode 1 "T12b: UNC input must fail with exit 1"
  Assert-True (-not (Test-Path $progDataZan)) "T12b: invalid/remote input must not create ProgramData\Zan"

  # T12c: Real running root zan-updater.exe self-replacement (0.4.6 -> 0.4.7 -> downgrade reject -> 0.4.7 -> 0.4.8)
  # including live ZanLauncher.exe handle hold on each upgrade to verify .old swap while running
  $env:ZAN_WIN_E2E_SETUP47 = $e2eSetups["0.4.7"]
  $env:ZAN_WIN_E2E_SETUP48 = $e2eSetups["0.4.8"]
  try {
    & python -X utf8 $machineE2e self-replace --tool $releaseTool
    Assert-Eq $LASTEXITCODE 0 "T12c: real root zan-updater.exe self-replacement 0.4.6 -> 0.4.7 -> 0.4.8 E2E"
  } finally {
    Remove-Item Env:ZAN_WIN_E2E_SETUP47 -ErrorAction SilentlyContinue
    Remove-Item Env:ZAN_WIN_E2E_SETUP48 -ErrorAction SilentlyContinue
  }
  Assert-ExeVersionResource $e2eSetups["0.4.7"] "0.4.7" "T12c: setup47-e2e" "Zan Setup" "Zan-Setup.exe"
  Assert-ExeVersionResource $e2eSetups["0.4.8"] "0.4.8" "T12c: setup48-e2e" "Zan Setup" "Zan-Setup.exe"
  Assert-ExeVersionResource (Join-Path $installDir "ZanLauncher.exe") "0.4.8" "T12c: upgraded ZanLauncher.exe" "Zan" "ZanLauncher.exe"
  Assert-ExeVersionResource (Join-Path $installDir "zan-updater.exe") "0.4.8" "T12c: upgraded zan-updater.exe" "Zan Updater" "zan-updater.exe"
  Assert-ExeVersionResource (Join-Path $installDir "Application\zan-updater.exe") "0.4.8" "T12c: upgraded Application\zan-updater.exe" "Zan Updater" "zan-updater.exe"
  Assert-ExeVersionResource (Join-Path $installDir "Uninstall.exe") "0.4.8" "T12c: upgraded Uninstall.exe" "Zan Setup" "Zan-Setup.exe"

  # T12d: Clean uninstall removes all root binaries, .old backups, and Application\ with zero residuals
  Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -NoNewWindow | Out-Null
  $deadline = (Get-Date).AddSeconds(30)
  while ((Test-Path $installDir) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
  Assert-True (-not (Test-Path $installDir)) "T12d: cleanup uninstall must remove entire PF64 installDir"
  # Preserve the protected staging parent for the legacy handoff in T15a.
  Write-Host "PASS T12: real root zan-updater.exe self-replacement E2E (0.4.6 -> 0.4.7 -> 0.4.8) verified"

  # T13: Safe legacy per-user cleanup via unprivileged PF64 ZanLauncher.exe under disposable standard user ($cred)
  # Never reads or writes the runner's own Profile, Desktop, Start Menu, or HKCU.
  $rc = Invoke-Setup $setup47 "/S"
  Assert-Eq $rc 0 "T13: install PF64 0.4.7"

  $t13Script = Join-Path $env:PUBLIC "zan-t13-std-cleanup.ps1"
  $t13Out = Join-Path $env:PUBLIC "zan-t13-std-out.txt"
  $t13Err = Join-Path $env:PUBLIC "zan-t13-std-err.txt"
  Remove-Item $t13Script, $t13Out, $t13Err -Force -ErrorAction SilentlyContinue
  @"
`$ErrorActionPreference = 'Stop'
function Write-NoBom([string]`$p, [string]`$s) { [IO.File]::WriteAllText(`$p, `$s, [Text.UTF8Encoding]::new(`$false)) }
function Assert-True([bool]`$c, [string]`$m) { if (-not `$c) { throw "T13 FAILED: `$m" } }
function Assert-Eq(`$a, `$b, [string]`$m) { if (`$a -ne `$b) { throw "T13 FAILED (`$m): got '`$a' want '`$b'" } }
function Get-Sha256([string]`$p) { [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash([IO.File]::ReadAllBytes(`$p))) }
function Remove-Safe([string]`$p) {
  if (Test-Path -LiteralPath `$p) {
    `$it = Get-Item -LiteralPath `$p -Force
    if (`$it.Attributes -band [IO.FileAttributes]::ReparsePoint) { cmd /c rmdir "`$p" | Out-Null }
    else { Remove-Item -LiteralPath `$p -Recurse -Force }
  }
}

`$inst = '$installDir'
`$launcher = Join-Path `$inst 'ZanLauncher.exe'
`$stdRoot = 'C:\Users\$stdUser'
`$local = Join-Path `$stdRoot 'AppData\Local'
`$roaming = Join-Path `$stdRoot 'AppData\Roaming'
`$desktop = Join-Path `$stdRoot 'Desktop'
`$programs = Join-Path `$roaming 'Microsoft\Windows\Start Menu\Programs'
`$env:USERPROFILE = `$stdRoot
`$env:LOCALAPPDATA = `$local
`$env:APPDATA = `$roaming
foreach (`$d in @(`$local, `$desktop, `$programs)) {
  Assert-True (`$d.StartsWith(`$stdRoot + '\', [StringComparison]::OrdinalIgnoreCase)) "path `$d must stay inside `$stdRoot"
  New-Item -ItemType Directory -Force -Path `$d | Out-Null
}
`$legacy = Join-Path `$local 'Programs\Zan'
`$userPrefs = Join-Path `$local 'Zan\User Data\Default\Preferences'
`$deskLnk = Join-Path `$desktop 'Zan.lnk'
`$smDir = Join-Path `$programs 'Zan'
`$smLnk = Join-Path `$smDir 'Zan.lnk'
`$smUninstLnk = Join-Path `$smDir 'Uninstall Zan.lnk'
`$smFlatLnk = Join-Path `$programs 'Zan.lnk'
`$hkcuUninst = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan'
`$hkcuClient = 'HKCU:\Software\Clients\StartMenuInternet\Zan'
`$hkcuProgId = 'HKCU:\Software\Classes\ZanHTML'
`$hkcuRegApps = 'HKCU:\Software\RegisteredApplications'
`$scratch = Join-Path `$local 'ZanT13Scratch'
`$wsh = New-Object -ComObject WScript.Shell

# Pre-flight: assert disposable user has NO pre-existing legacy paths or Preferences before seeding
foreach (`$p in @(`$legacy, `$userPrefs, `$deskLnk, `$smDir, `$smFlatLnk, `$hkcuUninst, `$hkcuClient, `$hkcuProgId)) {
  Assert-True (-not (Test-Path `$p)) "pre-flight: unexpected pre-existing path `$p"
}
Assert-True (`$null -eq (Get-ItemProperty -Path `$hkcuRegApps -Name 'Zan' -ErrorAction SilentlyContinue)) 'pre-flight: unexpected HKCU RegisteredApplications\Zan'

New-Item -ItemType Directory -Force -Path (Split-Path `$userPrefs -Parent) | Out-Null
New-Item -ItemType Directory -Force -Path `$scratch | Out-Null
[IO.File]::WriteAllBytes(`$userPrefs, [Text.Encoding]::UTF8.GetBytes('{"profile":"disposable","keep":"0123456789"}' + "`n"))
`$prefsHash = Get-Sha256 `$userPrefs
$seedLastCheck

# T13a: Owned payloads + matching shortcuts + matching HKCU cleaned; unrelated notes.txt & external Desktop Zan.lnk & User Data preserved
New-Item -ItemType Directory -Force -Path (Join-Path `$legacy 'app-0.4.5\locales') | Out-Null
Write-NoBom (Join-Path `$legacy '.zan-installed') "zan=0.4.5`r`nlayout=versioned-v1`r`n"
Write-NoBom (Join-Path `$legacy 'current.json') '{"version":"0.4.5","appDir":"app-0.4.5"}'
Set-Content -Path (Join-Path `$legacy 'ZanLauncher.exe') -Value 'stub' -Encoding UTF8
Set-Content -Path (Join-Path `$legacy 'Uninstall.exe') -Value 'stub' -Encoding UTF8
Set-Content -Path (Join-Path `$legacy 'notes.txt') -Value 'keep-notes' -Encoding UTF8
Set-Content -Path (Join-Path `$legacy 'app-0.4.5\chrome.exe') -Value 'stub' -Encoding UTF8
Set-Content -Path (Join-Path `$legacy 'app-0.4.5\locales\en-US.pak') -Value 'stub' -Encoding UTF8
New-Item -ItemType Directory -Force -Path `$smDir | Out-Null
`$extExe = Join-Path `$scratch 'OtherApp.exe'
Set-Content -Path `$extExe -Value 'other' -Encoding UTF8
`$s1 = `$wsh.CreateShortcut(`$deskLnk); `$s1.TargetPath = `$extExe; `$s1.Save()
`$s2 = `$wsh.CreateShortcut(`$smLnk); `$s2.TargetPath = (Join-Path `$legacy 'ZanLauncher.exe'); `$s2.Save()
`$s3 = `$wsh.CreateShortcut(`$smUninstLnk); `$s3.TargetPath = (Join-Path `$legacy 'Uninstall.exe'); `$s3.Save()
`$s4 = `$wsh.CreateShortcut(`$smFlatLnk); `$s4.TargetPath = (Join-Path `$legacy 'ZanLauncher.exe'); `$s4.Save()
New-Item -Path `$hkcuUninst -Force | Out-Null
Set-ItemProperty -Path `$hkcuUninst -Name 'DisplayName' -Value 'Zan'
Set-ItemProperty -Path `$hkcuUninst -Name 'InstallLocation' -Value `$legacy
New-Item -Path "`$hkcuClient\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "`$hkcuClient\shell\open\command" -Name '(default)' -Value ('"' + (Join-Path `$legacy 'ZanLauncher.exe') + '"')
New-Item -Path "`$hkcuProgId\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "`$hkcuProgId\shell\open\command" -Name '(default)' -Value ('"' + (Join-Path `$legacy 'ZanLauncher.exe') + '" --single-argument %1')
New-Item -Path `$hkcuRegApps -Force | Out-Null
Set-ItemProperty -Path `$hkcuRegApps -Name 'Zan' -Value 'Software\Clients\StartMenuInternet\Zan\Capabilities'

`$p1 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
Assert-Eq `$p1.ExitCode 0 'T13a: launcher exit 0'
foreach (`$g in @('app-0.4.5', 'ZanLauncher.exe', 'Uninstall.exe', 'current.json', '.zan-installed', '.install.lock')) {
  Assert-True (-not (Test-Path (Join-Path `$legacy `$g))) "T13a: `$g must be removed"
}
Assert-True (Test-Path (Join-Path `$legacy 'notes.txt')) 'T13a: unrelated notes.txt must survive'
Assert-True (Test-Path `$deskLnk) 'T13a: external Desktop Zan.lnk must survive'
Assert-True (-not (Test-Path `$smDir)) 'T13a: legacy Start Menu Zan dir must be removed'
Assert-True (-not (Test-Path `$smFlatLnk)) 'T13a: legacy flat Start Menu Zan.lnk must be removed'
Assert-True (-not (Test-Path `$hkcuUninst)) 'T13a: HKCU Uninstall\Zan must be removed'
Assert-True (-not (Test-Path `$hkcuClient)) 'T13a: HKCU StartMenuInternet\Zan must be removed'
Assert-True (-not (Test-Path `$hkcuProgId)) 'T13a: HKCU Classes\ZanHTML must be removed'
Assert-True (`$null -eq (Get-ItemProperty -Path `$hkcuRegApps -Name 'Zan' -ErrorAction SilentlyContinue)) 'T13a: HKCU RegisteredApplications\Zan must be removed'
Assert-Eq (Get-Sha256 `$userPrefs) `$prefsHash 'T13a: Preferences byte-identical'
Remove-Item `$deskLnk -Force
Remove-Safe `$legacy

# T13b: Unmarked directory with live ZanLauncher.exe + pointing shortcut & HKCU open command + forged HKCU InstallLocation -> all untouched
New-Item -ItemType Directory -Force -Path `$legacy | Out-Null
Set-Content -Path (Join-Path `$legacy 'ZanLauncher.exe') -Value 'unmarked' -Encoding UTF8
Set-Content -Path (Join-Path `$legacy 'current.json') -Value '{"version":"0.4.5","appDir":"app-0.4.5"}' -Encoding UTF8
`$sLive = `$wsh.CreateShortcut(`$deskLnk); `$sLive.TargetPath = (Join-Path `$legacy 'ZanLauncher.exe'); `$sLive.Save()
New-Item -Path "`$hkcuClient\shell\open\command" -Force | Out-Null
Set-ItemProperty -Path "`$hkcuClient\shell\open\command" -Name '(default)' -Value ('"' + (Join-Path `$legacy 'ZanLauncher.exe') + '"')
`$extCanary = Join-Path `$scratch 'ExternalCanary'
New-Item -ItemType Directory -Force -Path `$extCanary | Out-Null
Set-Content -Path (Join-Path `$extCanary 'keep.txt') -Value 'keep' -Encoding UTF8
New-Item -Path `$hkcuUninst -Force | Out-Null
Set-ItemProperty -Path `$hkcuUninst -Name 'DisplayName' -Value 'Zan'
Set-ItemProperty -Path `$hkcuUninst -Name 'InstallLocation' -Value `$extCanary
`$p2 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
Assert-Eq `$p2.ExitCode 0 'T13b: launcher exit 0'
Assert-True (Test-Path (Join-Path `$legacy 'ZanLauncher.exe')) 'T13b: unmarked dir untouched'
Assert-True (Test-Path `$deskLnk) 'T13b: shortcut to live unmarked ZanLauncher.exe untouched'
Assert-True (Test-Path "`$hkcuClient\shell\open\command") 'T13b: HKCU client command to live unmarked ZanLauncher.exe untouched'
Assert-True (Test-Path (Join-Path `$extCanary 'keep.txt')) 'T13b: external canary untouched'
Assert-True (Test-Path `$hkcuUninst) 'T13b: foreign HKCU Uninstall untouched'
Remove-Item `$deskLnk -Force
Remove-Item `$hkcuClient -Recurse -Force
Remove-Item `$hkcuUninst -Recurse -Force
Remove-Safe `$legacy

# T13c: Top-level & nested junctions skipped without deleting target canaries
`$jTop = Join-Path `$scratch 'jTop'
New-Item -ItemType Directory -Force -Path `$jTop | Out-Null
Write-NoBom (Join-Path `$jTop '.zan-installed') "zan=0.4.5`r`nlayout=versioned-v1`r`n"
Set-Content -Path (Join-Path `$jTop 'canary.txt') -Value 'keep' -Encoding UTF8
cmd /c mklink /J "`$legacy" "`$jTop" | Out-Null
Assert-Eq `$LASTEXITCODE 0 'T13c-1: mklink /J'
`$p3 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
Assert-Eq `$p3.ExitCode 0 'T13c-1: launcher exit 0'
Assert-True (Test-Path (Join-Path `$jTop 'canary.txt')) 'T13c-1: top-level junction target intact'
Remove-Safe `$legacy

`$jNested = Join-Path `$scratch 'jNested'
New-Item -ItemType Directory -Force -Path `$jNested | Out-Null
Set-Content -Path (Join-Path `$jNested 'canary.txt') -Value 'keep' -Encoding UTF8
New-Item -ItemType Directory -Force -Path `$legacy | Out-Null
Write-NoBom (Join-Path `$legacy '.zan-installed') "zan=0.4.5`r`nlayout=versioned-v1`r`n"
Set-Content -Path (Join-Path `$legacy 'Uninstall.exe') -Value 'u' -Encoding UTF8
cmd /c mklink /J "`$(Join-Path `$legacy 'app-0.4.5')" "`$jNested" | Out-Null
Assert-Eq `$LASTEXITCODE 0 'T13c-2: mklink /J nested'
`$p4 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
Assert-Eq `$p4.ExitCode 0 'T13c-2: launcher exit 0'
Assert-True (Test-Path (Join-Path `$jNested 'canary.txt')) 'T13c-2: nested junction target intact'
Assert-True (Test-Path (Join-Path `$legacy '.zan-installed')) 'T13c-2: marker preserved when junction skipped'
Remove-Safe (Join-Path `$legacy 'app-0.4.5')
Remove-Safe `$legacy

# T13d: Locked legacy chrome.exe skips entire cleanup (unlocked pak, ZanLauncher.exe, current.json, marker, Uninstall.exe, HKCU all preserved); retry after unlock converges cleanly
New-Item -ItemType Directory -Force -Path (Join-Path `$legacy 'app-0.4.5\locales') | Out-Null
Write-NoBom (Join-Path `$legacy '.zan-installed') "zan=0.4.5`r`nlayout=versioned-v1`r`n"
Write-NoBom (Join-Path `$legacy 'current.json') '{"version":"0.4.5","appDir":"app-0.4.5"}'
Set-Content -Path (Join-Path `$legacy 'ZanLauncher.exe') -Value 'stub' -Encoding UTF8
Set-Content -Path (Join-Path `$legacy 'Uninstall.exe') -Value 'u' -Encoding UTF8
`$lockedChrome = Join-Path `$legacy 'app-0.4.5\chrome.exe'
`$unlockedPak = Join-Path `$legacy 'app-0.4.5\locales\en-US.pak'
Set-Content -Path `$lockedChrome -Value 'locked' -Encoding UTF8
Set-Content -Path `$unlockedPak -Value 'pak' -Encoding UTF8
New-Item -Path `$hkcuUninst -Force | Out-Null
Set-ItemProperty -Path `$hkcuUninst -Name 'DisplayName' -Value 'Zan'
Set-ItemProperty -Path `$hkcuUninst -Name 'InstallLocation' -Value `$legacy
`$lk = [IO.File]::Open(`$lockedChrome, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
try {
  `$p5 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
  Assert-Eq `$p5.ExitCode 0 'T13d-locked: launcher exit 0'
  foreach (`$keep in @('app-0.4.5\locales\en-US.pak', 'ZanLauncher.exe', 'current.json', '.zan-installed', 'Uninstall.exe')) {
    Assert-True (Test-Path (Join-Path `$legacy `$keep)) "T13d-locked: `$keep preserved"
  }
  Assert-True (Test-Path `$hkcuUninst) 'T13d-locked: HKCU Uninstall preserved'
} finally {
  `$lk.Dispose()
}
`$p6 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
Assert-Eq `$p6.ExitCode 0 'T13d-retry: launcher exit 0'
Assert-True (-not (Test-Path `$legacy)) 'T13d-retry: empty legacy dir removed'
Assert-True (-not (Test-Path `$hkcuUninst)) 'T13d-retry: HKCU Uninstall removed'
Assert-Eq (Get-Sha256 `$userPrefs) `$prefsHash 'T13d: Preferences byte-identical'

# T13e: Orphaned Start Menu shortcut (no LegacyDir/HKCU) cleaned; Desktop shortcut pointing to unrelated file inside LegacyDir preserved
New-Item -ItemType Directory -Force -Path `$smDir | Out-Null
`$sOrph = `$wsh.CreateShortcut(`$smLnk); `$sOrph.TargetPath = (Join-Path `$legacy 'ZanLauncher.exe'); `$sOrph.Save()
`$sUnrel = `$wsh.CreateShortcut(`$deskLnk); `$sUnrel.TargetPath = (Join-Path `$legacy 'notes.txt'); `$sUnrel.Save()
`$p7 = Start-Process -FilePath `$launcher -Wait -PassThru -NoNewWindow
Assert-Eq `$p7.ExitCode 0 'T13e: launcher exit 0'
Assert-True (-not (Test-Path `$smLnk)) 'T13e: orphaned Start Menu Zan.lnk removed'
Assert-True (-not (Test-Path `$smDir)) 'T13e: empty Start Menu dir removed'
Assert-True (Test-Path `$deskLnk) 'T13e: Desktop Zan.lnk pointing to LegacyDir\notes.txt preserved'
Remove-Item `$deskLnk -Force
Remove-Safe `$scratch
Set-Content -Path '$t13Out' -Value 'PASS_T13_ALL' -Encoding UTF8
"@ | Set-Content -Path $t13Script -Encoding UTF8

  $t13Proc = Start-Process -FilePath (Get-Process -Id $PID).Path -ArgumentList @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $t13Script) -Credential $cred -LoadUserProfile -WindowStyle Hidden -RedirectStandardError $t13Err -Wait -PassThru
  if ($t13Proc.ExitCode -ne 0) {
    if (Test-Path $t13Err) { Write-Host (Get-Content $t13Err -Raw) }
    throw "ASSERTION FAILED (T13 disposable standard user cleanup failed): exit=$($t13Proc.ExitCode)"
  }
  Assert-Eq ((Get-Content $t13Out -Raw).Trim()) "PASS_T13_ALL" "T13: disposable user output marker"
  Remove-Item $t13Script, $t13Out, $t13Err -Force -ErrorAction SilentlyContinue
  Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -NoNewWindow | Out-Null
  $deadline = (Get-Date).AddSeconds(30)
  while ((Test-Path $installDir) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
  Assert-True (-not (Test-Path $installDir)) "T13: final cleanup uninstall"
  Write-Host "PASS T13: unprivileged PF64 ZanLauncher.exe legacy per-user cleanup (a/b/c/d/e) verified under disposable standard user"

  function Uninstall-AndWait([string]$what) {
    $p = Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -Wait -PassThru -NoNewWindow
    Assert-Eq $p.ExitCode 0 "${what}: uninstall exit code"
    $deadline = (Get-Date).AddSeconds(30)
    while ((Test-Path $installDir) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 250 }
    Assert-True (-not (Test-Path $installDir)) "${what}: $installDir must be removed"
    Assert-True (-not (Test-Path $uninstKey)) "${what}: HKLM Uninstall key must be removed"
    Assert-True (-not (Test-Path $smLnk)) "${what}: Start Menu shortcut must be removed"
    Assert-True (-not (Test-Path $deskLnk)) "${what}: Desktop shortcut must be removed"
  }

  # T15c: the SFX takes the machine installer mutex
  $mutex = New-Object System.Threading.Mutex($true, "Global\ZanMachineInstallerLock")
  try {
    Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 4 "T15c: setup while another installer holds the mutex"
    Assert-True (-not (Test-Path $installDir)) "T15c: refused setup must not create $installDir"
  } finally {
    $mutex.ReleaseMutex()
    $mutex.Dispose()
  }
  Write-Host "PASS T15c: concurrent installer refused with rc=4"

  # T16: the real root zan-updater.exe machine-apply and the SFX Setups through the install-state rows:
  # resume a half install, refuse 6-committed/8-half/7-candidate (both machine-apply and Setup by hand),
  # record an unrecorded finished install without running Setup, refuse its replay.
  Remove-IfExists $progDataZan
  Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 0 "T16: install 0.4.6 e2e bundle"
  $env:ZAN_WIN_E2E_SFX47 = $e2eSetups["0.4.7"]
  $env:ZAN_WIN_E2E_SFX48 = $e2eSetups["0.4.8"]
  try {
    & python -X utf8 $machineE2e apply-rows --tool $releaseTool
    Assert-Eq $LASTEXITCODE 0 "T16: machine-apply install-state rows E2E"
  } finally {
    Remove-Item Env:ZAN_WIN_E2E_SFX47 -ErrorAction SilentlyContinue
    Remove-Item Env:ZAN_WIN_E2E_SFX48 -ErrorAction SilentlyContinue
  }
  Uninstall-AndWait "T16"
  Remove-IfExists $progDataZan
  Write-Host "PASS T16: machine-apply resume / conflict / receipt / replay rows on the real root"

  # T17: real root zan-updater.exe machine-apply --delta (0.4.6 -> 0.4.7 -> replay reject -> 0.4.7 -> 0.4.8)
  Remove-IfExists $progDataZan
  Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 0 "T17: install 0.4.6 e2e bundle"
  $env:ZAN_WIN_E2E_DELTA_STAGE47 = Join-Path $work "stage-0.4.7-e2e"
  $env:ZAN_WIN_E2E_DELTA_STAGE48 = Join-Path $work "stage-0.4.8-e2e"
  try {
    & python -X utf8 $machineE2e delta --tool $releaseTool
    Assert-Eq $LASTEXITCODE 0 "T17: real root zan-updater.exe machine-apply --delta 0.4.6 -> 0.4.7 -> 0.4.8 E2E"
  } finally {
    Remove-Item Env:ZAN_WIN_E2E_DELTA_STAGE47 -ErrorAction SilentlyContinue
    Remove-Item Env:ZAN_WIN_E2E_DELTA_STAGE48 -ErrorAction SilentlyContinue
  }
  Uninstall-AndWait "T17"
  Remove-IfExists $progDataZan
  Write-Host "PASS T17: real root zan-updater.exe machine-apply --delta (0.4.6 -> 0.4.7 -> 0.4.8) and preserved Uninstall.exe verified"

  # T18: a staged 0.4.7 nobody restarted for: starting ZanLauncher.exe alone (no browser running, no click in
  # it) hands the launch to `zan-updater relaunch`, which applies it and starts the 0.4.7 browser with the link.
  Remove-IfExists $progDataZan
  Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 0 "T18: install 0.4.6 e2e bundle"
  # T18a: standard user cold start:
  #   1) with ZanUpdateService present -> applies 0.4.6 -> 0.4.7 with 0 UAC and launches 0.4.7;
  #   2) with ZanUpdateService disabled (simulating v0.5.27 or admin-disabled service) -> falls back to UAC (rc=1223) and opens 0.4.7.
  $coldDir = Join-Path $env:PUBLIC "zan-cold-start-std"
  Remove-IfExists $coldDir
  New-Item -ItemType Directory -Path $coldDir | Out-Null
  Copy-Item -LiteralPath $machineE2e, $releaseTool, $e2eSetups["0.4.7"], $e2eSetups["0.4.8"] -Destination $coldDir
  $stdKeyFile = Join-Path $coldDir "test-rel-1.key"
  $stdKeyJson = (& $releaseTool keygen --out-priv $stdKeyFile --key-id "test-rel-1" | Out-String) | ConvertFrom-Json
  Assert-Eq $LASTEXITCODE 0 "T18a: keygen for standard-user 0-UAC apply"
  $e2ePinKey = "HKLM:\SOFTWARE\ZanUpdaterE2E"
  New-Item -Path $e2ePinKey -Force | Out-Null
  Set-ItemProperty -Path $e2ePinKey -Name "TestKey" -Value $stdKeyJson.publicKey
  try {
    $coldArgs = @("-X", "utf8", (Join-Path $coldDir "win_machine_e2e.py"), "launch-apply-std",
      "--tool", (Join-Path $coldDir "zan-release-tool.exe"), "--home", "C:\Users\$stdUser",
      "--setup", (Join-Path $coldDir (Split-Path $e2eSetups["0.4.7"] -Leaf)),
      "--key-file", $stdKeyFile, "--public-key", $stdKeyJson.publicKey, "--target-version", "0.4.7")
    $coldProc = Start-Process -FilePath (Get-Command python).Source -ArgumentList $coldArgs -Credential $cred -LoadUserProfile -WindowStyle Hidden -WorkingDirectory $coldDir -RedirectStandardOutput "$coldDir\out.txt" -RedirectStandardError "$coldDir\err.txt" -PassThru
    $null = $coldProc.Handle
    $coldDone = $coldProc.WaitForExit(300000)
    foreach ($f in "out.txt", "err.txt") { if (Test-Path "$coldDir\$f") { Write-Host (Get-Content "$coldDir\$f" -Raw) } }
    if (-not $coldDone) {
      $left = @(Get-CimInstance Win32_Process | Where-Object { $_.Name -in "zan-updater.exe", "zan-setup-ui.exe", "ZanLauncher.exe" -or $_.ProcessId -eq $coldProc.Id })
      foreach ($p in $left) { Write-Host "T18a left: $($p.ProcessId) $($p.CommandLine)"; Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
      throw "ASSERTION FAILED (T18a): the standard-user 0-UAC cold start did not finish in 300 s"
    }
    Assert-Eq $coldProc.ExitCode 0 "T18a: standard-user ZanLauncher.exe 0-UAC apply via ZanUpdateService"
    Assert-Eq ((Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version) "0.4.7" "T18a: standard user upgraded to 0.4.7 with 0 UAC"
    Assert-Eq ([string](Get-Service ZanUpdateService).Status) "Stopped" "T18a: ZanUpdateService exited back to Stopped"

    # T18a-fallback: disable service -> standard user falls back to ShellExecuteExW("runas") and still opens 0.4.7.
    # On headless Windows CI, default ConsentPromptBehaviorUser=3 launches consent.exe and stalls 120s until timeout;
    # temporarily setting ConsentPromptBehaviorUser=0 (restored in finally) makes ShellExecuteExW("runas") return
    # ERROR_ACCESS_DISABLED_BY_POLICY (1260) immediately while exercising the full service-disabled -> UAC fallback path.
    & sc.exe config ZanUpdateService start= disabled | Out-Null
    Assert-Eq $LASTEXITCODE 0 "T18a-fallback: disable ZanUpdateService"
    $uacArgs = @("-X", "utf8", (Join-Path $coldDir "win_machine_e2e.py"), "launch-apply-std",
      "--tool", (Join-Path $coldDir "zan-release-tool.exe"), "--home", "C:\Users\$stdUser",
      "--setup", (Join-Path $coldDir (Split-Path $e2eSetups["0.4.8"] -Leaf)),
      "--key-file", $stdKeyFile, "--public-key", $stdKeyJson.publicKey, "--target-version", "0.4.8", "--expect-uac-policy-denied")
    $uacPolicyKey = "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"
    $uacPolicyProp = Get-ItemProperty -Path $uacPolicyKey -Name "ConsentPromptBehaviorUser" -ErrorAction SilentlyContinue
    $hadConsentPromptBehaviorUser = ($null -ne $uacPolicyProp) -and ($null -ne $uacPolicyProp.PSObject.Properties["ConsentPromptBehaviorUser"])
    $origConsentPromptBehaviorUser = if ($hadConsentPromptBehaviorUser) { $uacPolicyProp.ConsentPromptBehaviorUser } else { $null }
    try {
      New-ItemProperty -Path $uacPolicyKey -Name "ConsentPromptBehaviorUser" -Value 0 -PropertyType DWord -Force | Out-Null
      $origLabel = if ($hadConsentPromptBehaviorUser) { "$origConsentPromptBehaviorUser" } else { "<absent>" }
      Write-Host "T18a-fallback: set ConsentPromptBehaviorUser=0 (was $origLabel) to auto-deny elevation without headless consent.exe 120s wait"
      $uacProc = Start-Process -FilePath (Get-Command python).Source -ArgumentList $uacArgs -Credential $cred -LoadUserProfile -WindowStyle Hidden -WorkingDirectory $coldDir -RedirectStandardOutput "$coldDir\uac-out.txt" -RedirectStandardError "$coldDir\uac-err.txt" -PassThru
      $null = $uacProc.Handle
      $uacDone = $uacProc.WaitForExit(300000)
      foreach ($f in "uac-out.txt", "uac-err.txt") { if (Test-Path "$coldDir\$f") { Write-Host (Get-Content "$coldDir\$f" -Raw) } }
      if (-not $uacDone) {
        $left = @(Get-CimInstance Win32_Process | Where-Object { $_.Name -in "zan-updater.exe", "zan-setup-ui.exe", "ZanLauncher.exe" -or $_.ProcessId -eq $uacProc.Id })
        foreach ($p in $left) { Write-Host "T18a-fallback left: $($p.ProcessId) $($p.CommandLine)"; Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
        throw "ASSERTION FAILED (T18a-fallback): the standard-user UAC fallback cold start did not finish in 300 s"
      }
      Assert-Eq $uacProc.ExitCode 0 "T18a-fallback: standard-user UAC fallback when service disabled"
      Assert-Eq ((Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version) "0.4.7" "T18a-fallback: 0.4.7 stays when UAC cancelled"
    } finally {
      if ($hadConsentPromptBehaviorUser) {
        New-ItemProperty -Path $uacPolicyKey -Name "ConsentPromptBehaviorUser" -Value ([int]$origConsentPromptBehaviorUser) -PropertyType DWord -Force | Out-Null
      } else {
        Remove-ItemProperty -Path $uacPolicyKey -Name "ConsentPromptBehaviorUser" -ErrorAction SilentlyContinue
      }
    }
  } finally {
    Remove-Item -Path $e2ePinKey -Recurse -Force -ErrorAction SilentlyContinue
  }
  Remove-IfExists $coldDir
  Remove-StdUserDirIfExists "C:\Users\$stdUser\AppData\Local\ZanColdStartStd"
  Remove-StdUserDirIfExists "C:\Users\$stdUser\AppData\Local\ZanColdStartStdUac"
  Write-Host "PASS T18a: standard user applied 0.4.6 -> 0.4.7 with 0 UAC via ZanUpdateService, and fell back to UAC when service disabled"

  # Reset cleanly to 0.4.6 with ZanUpdateService enabled for T18.
  Uninstall-AndWait "T18a-reset"
  Remove-IfExists $progDataZan
  Assert-Eq (Invoke-Setup $e2eSetups["0.4.6"] "/S") 0 "T18: reinstall clean 0.4.6 e2e bundle"

  $env:ZAN_WIN_E2E_SFX47 = $e2eSetups["0.4.7"]
  try {
    & python -X utf8 $machineE2e launch-apply --tool $releaseTool
    Assert-Eq $LASTEXITCODE 0 "T18: ZanLauncher.exe cold start applies the staged 0.4.7 E2E"
  } finally {
    Remove-Item Env:ZAN_WIN_E2E_SFX47 -ErrorAction SilentlyContinue
  }
  Uninstall-AndWait "T18"
  Remove-IfExists $progDataZan
  Write-Host "PASS T18: ZanLauncher.exe cold start applied the staged update and started the new browser"

  # T14: Authenticode-signed SFX (2-tier test CA -> leaf cert, signtool): the installer reads its payload back
  # behind the certificate table and installs the separately signed Uninstall.exe it carries.
  # Importing the test CA into LocalMachine\Root also lets real LocalSystem ZanUpdateService verify signatures in T15a.
  $machineStub = Get-MachineStub "0.4.8"
  $caCert = New-SelfSignedCertificate -Type Custom -KeyUsage CertSign,CRLSign -Subject "CN=Zan CI Test Root CA" -KeyExportPolicy Exportable -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddDays(1)
  $caCerPath = Join-Path $work "zan-ci-test-ca.cer"
  Export-Certificate -Cert $caCert -FilePath $caCerPath -Force | Out-Null
  Import-Certificate -FilePath $caCerPath -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
  $signCert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=Zan CI Test Signing" -Signer $caCert -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddDays(1)
  $signtool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\signtool.exe" | Sort-Object FullName | Select-Object -Last 1
  Assert-True ($null -ne $signtool) "T14: signtool.exe not found"
  function Invoke-SignTool([string]$file) {
    & $signtool.FullName sign /fd SHA256 /sha1 $signCert.Thumbprint $file | Out-Host
    Assert-Eq $LASTEXITCODE 0 "T14: signtool sign $file"
  }
  function Build-SignedSfxSetup([string]$ver, [string]$Stub = $machineStub) {
    $stage = New-Stage $ver "" "" "-signed"
    $uninst = Join-Path $work "Uninstall-$ver.exe"
    Copy-Item $Stub $uninst
    Invoke-SignTool $uninst
    $outExe = Join-Path $work "Zan-Setup-$ver-signed-win32-x64.exe"
    & $releaseTool setup-pack --stub $Stub --src $stage --version $ver --out $outExe --uninstaller $uninst | Out-Host
    Assert-Eq $LASTEXITCODE 0 "T14: pack signed $ver"
    Invoke-SignTool $outExe
    & $releaseTool setup-pack --verify $outExe --version $ver --require-signature | Out-Host
    Assert-Eq $LASTEXITCODE 0 "T14: verify signed $ver"
    return $outExe
  }
  $signed47 = Build-SignedSfxSetup "0.4.7"
  $signed48 = Build-SignedSfxSetup "0.4.8"
  foreach ($step in @(@{ Exe = $signed47; Ver = "0.4.7" }, @{ Exe = $signed48; Ver = "0.4.8" })) {
    Assert-Eq (Get-AuthenticodeSignature $step.Exe).SignerCertificate.Thumbprint $signCert.Thumbprint "T14: $($step.Ver) installer signer"
    Assert-Eq (Invoke-Setup $step.Exe "/S") 0 "T14: signed $($step.Ver) install"
    Assert-Eq ((Get-Content (Join-Path $installDir "Application\zan-version.json") -Raw | ConvertFrom-Json).version) $step.Ver "T14: version $($step.Ver)"
    Assert-Eq (Get-AuthenticodeSignature (Join-Path $installDir "Uninstall.exe")).SignerCertificate.Thumbprint $signCert.Thumbprint "T14: installed Uninstall.exe signer ($($step.Ver))"
    Assert-True (-not (Test-Path (Join-Path $installDir "Application\Uninstall.exe"))) "T14: Uninstall.exe must not stay in Application ($($step.Ver))"
  }
  Uninstall-AndWait "T14"
  Write-Host "PASS T14: signed (signtool) SFX install 0.4.7 -> upgrade 0.4.8 -> signed Uninstall.exe removal"

  # T15a: REAL v0.5.14 (01999a6c) ZanUpdateService end-to-end full-Setup handoff (both exited & running browser)
  # plus P2-4 locked legacy inbox uninstall retry (preserves UpdateInboxName until unlocked).
  $v0514UpdaterBin = Join-Path $work "zan-updater-v0514-e2e.exe"
  Invoke-SignTool $v0514UpdaterBin
  # T15a(running) only checks rc=3 while app-0.5.14\chrome.exe is locked; use the 450 ms E2E stub
  # (still signed and verified via --require-signature) instead of waiting the 15 s production idle timeout.
  $signed0515 = Build-SignedSfxSetup "0.5.15" -Stub (Get-MachineStub "0.4.8" "-e2e")
  $quotedUninst = '"' + (Join-Path $installDir "Uninstall.exe") + '"'

  function Seed-RealV0514([string]$inboxHex) {
    Remove-IfExists $installDir
    Remove-IfExists $progDataZan
    $updaterData = Join-Path $progDataZan "Updater"
    New-Item -ItemType Directory -Force -Path $updaterData | Out-Null
    & icacls.exe $progDataZan /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" | Out-Null
    & icacls.exe $updaterData /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" | Out-Null
    $legacyApp = Join-Path $installDir "app-0.5.14"
    New-Item -ItemType Directory -Force -Path $legacyApp | Out-Null
    Copy-Item $chromeBin (Join-Path $legacyApp "chrome.exe")
    Copy-Item $chromeBin (Join-Path $legacyApp "chrome_crashpad_handler.exe")
    Copy-Item $v0514UpdaterBin (Join-Path $legacyApp "zan-updater.exe")
    [IO.File]::WriteAllText((Join-Path $legacyApp "zan-version.json"), '{"version":"0.5.14","platform":"win32-x64"}', [Text.UTF8Encoding]::new($false))
    Copy-Item $launcherBin (Join-Path $installDir "ZanLauncher.exe")
    Copy-Item $v0514UpdaterBin (Join-Path $installDir "zan-updater.exe")
    Copy-Item (Join-Path $repoRoot "scripts\release\zan.ico") (Join-Path $installDir "zan.ico")
    [IO.File]::WriteAllText((Join-Path $installDir ".zan-installed"), "zan=0.5.14`r`nlayout=machine-versioned-v2`r`napp=app-0.5.14`r`nowned=app-0.5.14`r`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $installDir "current.json"), '{"version":"0.5.14","appDir":"app-0.5.14","updatedAt":"2026-12-20T00:00:00Z"}', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $installDir "updater-status.json"), '{"state":"up_to_date"}', [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText((Join-Path $installDir "Uninstall.exe"), "LEGACY-V0514-UNINSTALLER-PLACEHOLDER", [Text.UTF8Encoding]::new($false))
    $inboxName = "ZanUpdateInbox-$inboxHex"
    $inboxDir = Join-Path $env:ProgramData $inboxName
    Remove-IfExists $inboxDir
    New-Item -ItemType Directory -Force -Path $inboxDir | Out-Null
    & icacls.exe $inboxDir /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" | Out-Null
    [IO.File]::WriteAllText((Join-Path $inboxDir "stale.tmp"), "stale", [Text.UTF8Encoding]::new($false))
    & sc.exe delete ZanUpdateService 2>&1 | Out-Null
    Start-Sleep -Milliseconds 300
    & sc.exe create ZanUpdateService binPath= "`"$(Join-Path $installDir 'zan-updater.exe')`" service-run" start= demand | Out-Null
    Assert-Eq $LASTEXITCODE 0 "T15a: create real v0.5.14 ZanUpdateService"
    & schtasks.exe /Create /F /TN ZanUpdateTaskMachine /SC ONLOGON /TR "`"$(Join-Path $installDir 'zan-updater.exe')`" service-tick" /RU SYSTEM | Out-Null
    Assert-Eq $LASTEXITCODE 0 "T15a: create legacy ZanUpdateTaskMachine"
    New-Item -Path $uninstKey -Force | Out-Null
    Set-ItemProperty -Path $uninstKey -Name "DisplayName" -Value "Zan"
    Set-ItemProperty -Path $uninstKey -Name "DisplayVersion" -Value "0.5.14"
    Set-ItemProperty -Path $uninstKey -Name "InstallLocation" -Value $installDir
    Set-ItemProperty -Path $uninstKey -Name "UninstallString" -Value $quotedUninst
    Set-ItemProperty -Path $uninstKey -Name "QuietUninstallString" -Value "$quotedUninst /S"
    Set-ItemProperty -Path $uninstKey -Name "UpdateInboxName" -Value $inboxName
    New-Item -ItemType Directory -Force -Path (Split-Path $smLnk -Parent) | Out-Null
    $sSm = $wsh.CreateShortcut($smLnk); $sSm.TargetPath = (Join-Path $installDir "ZanLauncher.exe"); $sSm.Save()
    $sUn = $wsh.CreateShortcut($smUninstLnk); $sUn.TargetPath = (Join-Path $installDir "Uninstall.exe"); $sUn.Save()
    $sDk = $wsh.CreateShortcut($deskLnk); $sDk.TargetPath = (Join-Path $installDir "ZanLauncher.exe"); $sDk.Save()
    return @{ AppDir = $legacyApp; Inbox = $inboxDir; InboxName = $inboxName }
  }

  # T15a Scenario 1: Real v0.5.14 ZanUpdateService full-Setup handoff with browser exited (no 2nd Setup/Uninstall).
  $v1 = Seed-RealV0514 ("a" * 32)
  $env:ZAN_WIN_E2E_SETUP_TARGET = $signed0515
  $env:ZAN_WIN_E2E_TARGET_VERSION = "0.5.15"
  $env:ZAN_WIN_E2E_LEGACY_APP = "app-0.5.14"
  $env:ZAN_WIN_E2E_EXPECT_LEGACY_BUSY = "0"
  try {
    & python -X utf8 $machineE2e v0514-handoff --tool $releaseTool
    Assert-Eq $LASTEXITCODE 0 "T15a: migrate ADR-010 -> fixed Application (real v0.5.14 service, browser exited)"
  } finally {
    Remove-Item Env:ZAN_WIN_E2E_SETUP_TARGET, Env:ZAN_WIN_E2E_TARGET_VERSION, Env:ZAN_WIN_E2E_LEGACY_APP, Env:ZAN_WIN_E2E_EXPECT_LEGACY_BUSY -ErrorAction SilentlyContinue
  }
  & schtasks.exe /Query /TN ZanUpdateTaskMachine 2>&1 | Out-Null
  Assert-True ($LASTEXITCODE -ne 0) "T15a(exited): ZanUpdateTaskMachine removed"
  $v1Svc = Get-Service ZanUpdateService -ErrorAction SilentlyContinue
  Assert-True ($null -ne $v1Svc) "T15a(exited): ZanUpdateService kept and updated"
  Assert-Eq ([string]$v1Svc.StartType) "Manual" "T15a(exited): ZanUpdateService StartType Manual"
  Assert-Eq ([string]$v1Svc.Status) "Stopped" "T15a(exited): ZanUpdateService Stopped"
  $v1InboxName = Get-ItemPropertyValue -Path $uninstKey -Name "UpdateInboxName"
  Assert-True ($v1InboxName -match '^ZanUpdateInbox-[0-9a-f]{32}$') "T15a(exited): UpdateInboxName valid: $v1InboxName"
  $v1InboxDir = Join-Path $env:ProgramData $v1InboxName
  Assert-True (Test-Path -LiteralPath $v1InboxDir) "T15a(exited): inbox dir exists: $v1InboxDir"

  # P2-4: Locked inbox blocks uninstall with rc=3 and preserves UpdateInboxName; unlock + retry cleans everything.
  $lockedInboxName = "ZanUpdateInbox-" + ("c" * 32)
  $lockedInboxDir = Join-Path $env:ProgramData $lockedInboxName
  Remove-IfExists $lockedInboxDir
  New-Item -ItemType Directory -Force -Path $lockedInboxDir | Out-Null
  & icacls.exe $lockedInboxDir /inheritance:r /grant:r "*S-1-5-18:(OI)(CI)F" "*S-1-5-32-544:(OI)(CI)F" | Out-Null
  $lockedChild = Join-Path $lockedInboxDir "locked-req.tmp"
  [IO.File]::WriteAllText($lockedChild, "busy", [Text.UTF8Encoding]::new($false))
  Set-ItemProperty -Path $uninstKey -Name "UpdateInboxName" -Value $lockedInboxName
  $lockedInboxHandle = [IO.File]::Open($lockedChild, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
  try {
    $unBusy = Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -Wait -PassThru -NoNewWindow
    Assert-Eq $unBusy.ExitCode 3 "P2-4: locked inbox must block uninstall with rc=3"
    Assert-Eq (Get-ItemPropertyValue -Path $uninstKey -Name "UpdateInboxName") $lockedInboxName "P2-4: UpdateInboxName preserved when inbox locked"
    Assert-True (Test-Path (Join-Path $installDir "Application\chrome.exe")) "P2-4: Application intact when inbox locked"
    Write-Host "PASS P2-4(locked): uninstall returned rc=3 and preserved UpdateInboxName=$lockedInboxName"
  } finally {
    $lockedInboxHandle.Dispose()
    $lockedInboxHandle = $null
  }
  Uninstall-AndWait "T15a(exited+P2-4-retry)"
  Assert-True (-not (Test-Path $lockedInboxDir)) "P2-4: unlocked inbox removed on retry"
  Remove-IfExists $v1InboxDir
  Write-Host "PASS P2-4(unlocked-retry): uninstall returned rc=0 and removed $lockedInboxDir + HKLM Uninstall key"

  # T15a Scenario 2: Real v0.5.14 ZanUpdateService full-Setup handoff while app-0.5.14\chrome.exe is RUNNING.
  $v2 = Seed-RealV0514 ("b" * 32)
  $heldProc = Start-Process -FilePath (Join-Path $v2.AppDir "chrome.exe") -ArgumentList "--hold-lock" -PassThru -NoNewWindow
  try {
    Start-Sleep -Milliseconds 400
    $env:ZAN_WIN_E2E_SETUP_TARGET = $signed0515
    $env:ZAN_WIN_E2E_TARGET_VERSION = "0.5.15"
    $env:ZAN_WIN_E2E_LEGACY_APP = "app-0.5.14"
    $env:ZAN_WIN_E2E_EXPECT_LEGACY_BUSY = "1"
    try {
      & python -X utf8 $machineE2e v0514-handoff --tool $releaseTool
      Assert-Eq $LASTEXITCODE 0 "T15a(running): real v0.5.14 service handoff succeeded while app-0.5.14\chrome.exe running"
    } finally {
      Remove-Item Env:ZAN_WIN_E2E_SETUP_TARGET, Env:ZAN_WIN_E2E_TARGET_VERSION, Env:ZAN_WIN_E2E_LEGACY_APP, Env:ZAN_WIN_E2E_EXPECT_LEGACY_BUSY -ErrorAction SilentlyContinue
    }
    Assert-True (-not $heldProc.HasExited) "T15a(running): running app-0.5.14\chrome.exe survived handoff"
    $busyUn = Start-Process -FilePath (Join-Path $installDir "Uninstall.exe") -ArgumentList "/S" -Wait -PassThru -NoNewWindow
    Assert-Eq $busyUn.ExitCode 3 "T15a(running): uninstall blocked while legacy app-0.5.14 busy"
  } finally {
    if ($heldProc) {
      Stop-Process -Id $heldProc.Id -Force -ErrorAction SilentlyContinue
      $heldProc.WaitForExit(5000) | Out-Null
      $heldProc = $null
    }
  }
  Uninstall-AndWait "T15a(running-cleanup)"
  Remove-IfExists $progDataZan
  Write-Host "PASS T15a: real v0.5.14 (01999a6c) ZanUpdateService handoff (exited + running) & P2-4 locked inbox retry verified"
  Write-Host "ALL_PF64_MACHINE_INSTALLER_TESTS_PASSED"
} finally {
  # Each cleanup on its own: one that throws never skips the next, above all the user's removal.
  # The user is not deleted under a setup still creating it, nor its logon left running.
  try {
    if ($stdSetupPs) { $null = Wait-StdUserSetup }
  } catch { Write-Host "::warning title=Standard user setup::$($_.Exception.Message)" }
  try {
    if ($stdSetupResult -and $stdSetupResult.Proc) { $buildProcs += $stdSetupResult.Proc }
    foreach ($bp in $buildProcs) {
      if (-not $bp.HasExited -and $bp.Id -gt 0) {
        & taskkill.exe /T /F /PID $bp.Id 2>&1 | Out-Null
      }
    }
    if ($heldProc -and -not $heldProc.HasExited) {
      Stop-Process -Id $heldProc.Id -Force -ErrorAction SilentlyContinue
    }
  } catch { Write-Host "::warning title=Process cleanup::$($_.Exception.Message)" }
  try {
    if ($lockedInboxHandle) { $lockedInboxHandle.Dispose() }
    & sc.exe delete ZanUpdateService 2>&1 | Out-Null
    & schtasks.exe /Delete /F /TN ZanUpdateTaskMachine 2>&1 | Out-Null
    $global:LASTEXITCODE = 0
    if ($signCert) {
      Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($signCert.Thumbprint)" -ErrorAction SilentlyContinue
    }
    if ($caCert) {
      Remove-Item -LiteralPath "Cert:\LocalMachine\Root\$($caCert.Thumbprint)" -ErrorAction SilentlyContinue
      Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($caCert.Thumbprint)" -ErrorAction SilentlyContinue
    }
  } catch { Write-Host "::warning title=Certificate cleanup::$($_.Exception.Message)" }
  try {
    Remove-IfExists $installDir
    $progDataCleanup = Join-Path ([Environment]::GetFolderPath([Environment+SpecialFolder]::CommonApplicationData)) "Zan"
    Remove-IfExists $progDataCleanup
  } catch { Write-Host "::warning title=Install cleanup::$($_.Exception.Message)" }
  try {
    if ($stdWarmupErr) {
      Remove-Item $stdWarmupErr -Force -ErrorAction SilentlyContinue
    }
  } catch { Write-Host "::warning title=Warmup log cleanup::$($_.Exception.Message)" }
  try {
    if ($stdUserCreated) { Remove-StdUser $stdUser }
  } catch { Write-Host "::warning title=Standard user::$($_.Exception.Message)" }
  try {
    if ($secPass) { $secPass.Dispose() }
  } catch { Write-Host "::warning title=Standard user password::$($_.Exception.Message)" }
  Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}

