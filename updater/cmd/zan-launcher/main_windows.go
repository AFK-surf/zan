//go:build windows

package main

import (
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"syscall"

	"github.com/AFK-surf/zan/updater/internal/manifest"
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

	appDir, activeDirName := resolveActiveAppDir(instDir)

	chromeExe := filepath.Join(appDir, "chrome.exe")
	bundledShell := filepath.Join(appDir, "zan-shell")
	versionFile := filepath.Join(appDir, "zan-version.json")
	updaterExe := filepath.Join(appDir, "zan-updater.exe")

	userDataDir := defaultWinUserDataDir()
	rawCmdLine := platform.GetRawWindowsCommandLine()
	beforeArgs, _ := platform.SplitWindowsCommandLine(rawCmdLine)
	for _, a := range beforeArgs {
		if strings.HasPrefix(a, "--user-data-dir=") {
			userDataDir = strings.TrimPrefix(a, "--user-data-dir=")
			break
		}
	}

	paths := state.NewPaths(userDataDir)
	if activeDirName != "" {
		// P0-3: Only clean old app-* when NO browser instance is running and apply/check locks are free.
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
		os.Exit(127)
	}
	chromePID := cmd.Process.Pid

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

func resolveActiveAppDir(instDir string) (string, string) {
	var ptr platform.WindowsCurrentPointer
	if err := state.ReadJSON(filepath.Join(instDir, "current.json"), &ptr); err == nil && ptr.AppDir != "" {
		cand := filepath.Join(instDir, ptr.AppDir)
		if _, err := os.Stat(filepath.Join(cand, "chrome.exe")); err == nil {
			return cand, ptr.AppDir
		}
	}

	// Fallback: pick highest semver app-<ver>\ containing chrome.exe.
	if entries, err := os.ReadDir(instDir); err == nil {
		type verDir struct {
			name string
			ver  string
		}
		var dirs []verDir
		for _, de := range entries {
			if !de.IsDir() || !strings.HasPrefix(de.Name(), "app-") {
				continue
			}
			ver := strings.TrimPrefix(de.Name(), "app-")
			if _, err := manifest.ParseSemver(ver); err != nil {
				continue
			}
			if _, err := os.Stat(filepath.Join(instDir, de.Name(), "chrome.exe")); err == nil {
				dirs = append(dirs, verDir{name: de.Name(), ver: ver})
			}
		}
		if len(dirs) > 0 {
			sort.Slice(dirs, func(i, j int) bool {
				c, _ := manifest.CompareSemver(dirs[i].ver, dirs[j].ver)
				return c > 0
			})
			return filepath.Join(instDir, dirs[0].name), dirs[0].name
		}
	}

	// Portable flat layout fallback.
	return instDir, ""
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
