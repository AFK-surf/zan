//go:build windows

package main

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

const createNoWindow = 0x08000000

func main() {
	exe, err := os.Executable()
	if err != nil {
		os.Exit(1)
	}
	if resolved, err := filepath.EvalSymlinks(exe); err == nil {
		exe = resolved
	}
	instDir := filepath.Dir(exe)

	strictCurrent := os.Getenv("ZAN_LAUNCHER_STRICT_CURRENT") == "1"
	appDir, activeDirName, isMachine, err := resolveActiveAppDir(instDir, strictCurrent)
	if err != nil {
		os.Exit(exitCodeEngineSpawnFailed)
	}
	if isMachine {
		instDir = filepath.Dir(appDir)
	}

	chromeExe := filepath.Join(appDir, "chrome.exe")
	bundledShell := filepath.Join(appDir, "zan-shell")
	versionFile := filepath.Join(appDir, "zan-version.json")
	updaterExe := filepath.Join(appDir, "zan-updater.exe")
	if isMachine {
		rootUpdater := filepath.Join(instDir, "zan-updater.exe")
		if info, err := os.Stat(rootUpdater); err == nil && !info.IsDir() {
			updaterExe = rootUpdater
		}
	}

	rawCmdLine := platform.GetRawWindowsCommandLine()
	beforeArgs, _ := platform.SplitWindowsCommandLine(rawCmdLine)
	userDataDir := platform.ExtractUserDataDir(beforeArgs, defaultWinUserDataDir())

	paths := state.NewPaths(userDataDir)
	if !isMachine && activeDirName != "" {
		// Legacy SFX only: clean old app-* when NO browser instance is running and apply/check locks are free.
		platform.CleanupOldWindowsVersions(paths, instDir, activeDirName)
	}
	var bv state.BundleVersion
	_ = state.ReadJSON(versionFile, &bv)
	if bv.Version == "" {
		bv.Version = "0.0.0"
	}

	var shellDir, selectedVer string
	var usedLayerA, incremented bool
	if _, err := os.Stat(bundledShell); err == nil {
		selectedShell, selVer, layerA, inc := platform.ResolveShellSelection(
			paths, bv, bundledShell, platform.OSProbe{},
		)
		selectedVer, usedLayerA, incremented = selVer, layerA, inc
		if mat, err := platform.MaterializeShellRuntime(paths, selectedShell); err == nil {
			shellDir = mat
		} else {
			shellDir = selectedShell
		}
	}

	// P0-3: Build CreateProcessW command line preserving --single-argument tail verbatim.
	fullCmdLine := platform.BuildWindowsChromeCmdLine(chromeExe, shellDir, userDataDir, rawCmdLine)
	cmd := exec.Command(chromeExe)
	cmd.SysProcAttr = &syscall.SysProcAttr{
		CmdLine: fullCmdLine,
	}
	if err := cmd.Start(); err != nil {
		os.Exit(exitCodeEngineSpawnFailed)
	}
	chromePID := cmd.Process.Pid

	// Observe chrome.exe briefly so immediate loader/startup failures (e.g.
	// missing chrome.dll) propagate a non-zero exit code to Zan Setup instead
	// of claiming launch succeeded and spawning background updater work.
	outcome, _, _ := probeEarlyExit(cmd, defaultEarlyCrashWindow)
	if outcome == LaunchEarlyCrash {
		os.Exit(exitCodeEngineEarlyCrash)
	}

	if _, err := os.Stat(updaterExe); err == nil {
		if usedLayerA && incremented {
			spawnDetachedWindows(updaterExe,
				"verify-boot",
				"--user-data-dir", userDataDir,
				"--shell-version", selectedVer,
				"--pid", fmt.Sprintf("%d", chromePID),
			)
		}
		spawnDetachedWindows(updaterExe,
			"check",
			"--user-data-dir", userDataDir,
			"--bundle-dir", appDir,
			"--install-root", instDir,
			"--version-file", versionFile,
			"--startup-delay", "15s",
			"--min-interval", "4h",
		)
	}
}

func defaultWinUserDataDir() string {
	if local := os.Getenv("LOCALAPPDATA"); local != "" {
		return filepath.Join(local, "Zan", "User Data")
	}
	home, _ := os.UserHomeDir()
	return filepath.Join(home, "AppData", "Local", "Zan", "User Data")
}

func spawnDetachedWindows(exe string, args ...string) {
	cmd := exec.Command(exe, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{
		HideWindow:    true,
		CreationFlags: createNoWindow,
	}
	_ = cmd.Start()
}
