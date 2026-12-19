# Dot-source in a Windows CI pwsh step after .github/actions/setup-win-pion: Use-PionToolchain
# puts the MSVC environment and the pinned pionc in this process, as the cmd steps set them,
# and Build-CProgram compiles a small C fixture with clang.
function Use-PionToolchain([string]$repoRoot) {
  if (-not $env:VSCMD_VER) {
    $vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "Missing Visual Studio VC Tools" }
    foreach ($line in & cmd.exe /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set") {
      if ($line -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2]) }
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
