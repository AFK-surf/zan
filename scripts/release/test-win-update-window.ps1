# Exercise the same stdin pipe as zan-updater relaunch. DONE exits promptly, ERROR lingers for 8 s.
$ErrorActionPreference = 'Stop'
$uiExe = (Resolve-Path "out\zan-setup-ui.exe").Path
foreach ($case in @(@{ Last = "DONE`tC:\Program Files\Zan\ZanLauncher.exe"; Within = 5000 }, @{ Last = "ERROR`tAdministrator approval was cancelled."; Within = 15000 })) {
  $psi = [System.Diagnostics.ProcessStartInfo]::new($uiExe)
  $psi.UseShellExecute = $false
  $psi.RedirectStandardInput = $true
  $psi.Environment["ZAN_UPDATE_UI"] = "1"
  $psi.Environment["ZAN_UPDATE_VERSION"] = "0.5.8"
  $p = [System.Diagnostics.Process]::Start($psi)
  $p.StandardInput.WriteLine("PROGRESS`t-1`tInstalling update`t")
  Start-Sleep -Milliseconds 800
  $p.StandardInput.WriteLine("PROGRESS`t100`tStarting Zan`t")
  $p.StandardInput.WriteLine($case.Last)
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  $p.StandardInput.Close()
  if (-not $p.WaitForExit($case.Within)) { $p.Kill(); throw "update window still running $($case.Within) ms after its pipe ended ($($case.Last))" }
  if ($p.ExitCode -ne 0) { throw "update window exited $($p.ExitCode)" }
  Write-Host "update window gone $($sw.ElapsedMilliseconds) ms after its pipe ended ($($case.Last.Split("`t")[0]))"
}
