# Match the highest versions used by WIN_TC_ID. Release packaging keeps vcvars64.bat.
function Get-LatestToolVersion([string]$root) {
  Get-ChildItem -LiteralPath $root -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -as [version] } |
    Sort-Object { [version]$_.Name } -Descending |
    Select-Object -First 1 -ExpandProperty Name
}

function Use-DirectMsvc([string]$vs) {
  $sdkRoot = "${env:ProgramFiles(x86)}\Windows Kits\10"
  $msvcVer = Get-LatestToolVersion "$vs\VC\Tools\MSVC"
  $sdkVer = Get-LatestToolVersion "$sdkRoot\Include"
  if (-not $msvcVer -or -not $sdkVer) { return $false }

  $msvcDir = "$vs\VC\Tools\MSVC\$msvcVer"
  $msvcBin = "$msvcDir\bin\Hostx64\x64"
  $sdkBin = "$sdkRoot\bin\$sdkVer\x64"
  $sdkInc = "$sdkRoot\Include\$sdkVer"
  $sdkLib = "$sdkRoot\Lib\$sdkVer"
  $includes = @("$msvcDir\include", "$sdkInc\ucrt", "$sdkInc\um", "$sdkInc\shared")
  $libs = @("$msvcDir\lib\x64", "$sdkLib\ucrt\x64", "$sdkLib\um\x64")
  foreach ($dir in $includes + $libs + @($msvcBin, $sdkBin)) {
    if (-not (Test-Path -LiteralPath $dir -PathType Container)) { return $false }
  }
  foreach ($tool in @("$msvcBin\cl.exe", "$msvcBin\link.exe", "$msvcBin\lib.exe", "$sdkBin\rc.exe", "$sdkBin\signtool.exe")) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { return $false }
  }

  $includes += @("$msvcDir\atlmfc\include", "$sdkInc\winrt", "$sdkInc\cppwinrt") | Where-Object { Test-Path -LiteralPath $_ -PathType Container }
  $libs += @("$msvcDir\atlmfc\lib\x64") | Where-Object { Test-Path -LiteralPath $_ -PathType Container }
  $libPaths = @("$msvcDir\lib\x64", "$msvcDir\atlmfc\lib\x64", "$sdkRoot\UnionMetadata\$sdkVer", "$sdkRoot\References\$sdkVer") |
    Where-Object { Test-Path -LiteralPath $_ -PathType Container }
  $env:VCToolsInstallDir = "$msvcDir\"
  $env:WindowsSdkDir = "$sdkRoot\"
  $env:WindowsSDKVersion = "$sdkVer\"
  $env:INCLUDE = ($includes + $env:INCLUDE | Where-Object { $_ }) -join ';'
  $env:LIB = ($libs + $env:LIB | Where-Object { $_ }) -join ';'
  $env:LIBPATH = (@($libPaths) + $env:LIBPATH | Where-Object { $_ }) -join ';'
  $env:PATH = "$msvcBin;$sdkBin;$env:PATH"
  $env:VSCMD_VER = "direct-$msvcVer"
  return $true
}

# Dot-source in a Windows CI pwsh step after .github/actions/setup-win-pion: Use-PionToolchain
# puts the MSVC environment and the pinned pionc in this process, as the cmd steps set them,
# and Build-CProgram compiles a small C fixture with clang.
function Use-PionToolchain([string]$repoRoot, [switch]$Direct) {
  if (-not $env:VSCMD_VER) {
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "Missing Visual Studio VC Tools" }
    if (-not $Direct -or -not (Use-DirectMsvc $vs)) {
      if ($Direct) { Write-Host "Incomplete MSVC or Windows SDK layout, using vcvars64.bat" }
      foreach ($line in & cmd.exe /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set") {
        if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
      }
      if ($LASTEXITCODE -ne 0) { throw "vcvars64.bat failed ($LASTEXITCODE)" }
    }
  }
  $llvm = "C:\Program Files\LLVM\bin"
  $env:PATH = "$llvm;$env:PATH"
  $env:CC = Join-Path $llvm "clang.exe"
  $env:PION_WIN_ABI = "msvc"
  $env:PIONC = Join-Path $repoRoot ".pion\out\pionc_win_s3.exe"
  $env:PION_QBE = Join-Path $repoRoot ".pion\out\qbe.exe"
  # Cached toolchains restore .pion/std and .pion/runtime (legacy caches used .pion-rt);
  # release/UI jobs that fetch pinned deps also sparse-checkout Pion std (without runtime) in ui\deps\pion.
  $src = @(".pion", ".pion-rt", "ui\deps\pion") | ForEach-Object { Join-Path $repoRoot $_ } | Where-Object { Test-Path (Join-Path $_ "std") } | Select-Object -First 1
  if (-not $src) { throw "No Pion std in .pion, .pion-rt, or ui\deps\pion" }
  $env:PION_SRC = $src
  $cpath = @(".pion", ".pion-rt") | ForEach-Object { Join-Path $repoRoot "$_\runtime" } | Where-Object { Test-Path (Join-Path $_ "pion_rt.c") } | Select-Object -First 1
  if (-not $cpath) { throw "No Pion runtime in .pion or .pion-rt" }
  $env:CPATH = $cpath
  if (-not $env:PION_CACHE_DIR) { $env:PION_CACHE_DIR = Join-Path $env:RUNNER_TEMP "pion-cas" }
  foreach ($tool in @($env:PIONC, $env:PION_QBE, $env:CC)) {
    if (-not (Test-Path -LiteralPath $tool)) { throw "Missing $tool" }
  }
}

function Build-CProgram([string]$source, [string]$out, [switch]$Gui, [string[]]$libs = @()) {
  $argv = @("-O1", "-D_CRT_SECURE_NO_WARNINGS", "-D_WINSOCK_DEPRECATED_NO_WARNINGS", $source, "-o", $out) + $libs
  if ($Gui) { $argv += @("-Xlinker", "/subsystem:windows", "-Xlinker", "/entry:mainCRTStartup") }
  & $env:CC @argv
  if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $out)) { throw "clang $source failed ($LASTEXITCODE)" }
}
