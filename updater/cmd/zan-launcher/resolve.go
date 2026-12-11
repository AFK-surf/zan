package main

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

// isSafeChildAppDir ensures current.json's AppDir is a single direct child
// directory name under instDir (no separators, no "." or "..").
func isSafeChildAppDir(name string) bool {
	if name == "" || name == "." || name == ".." {
		return false
	}
	if strings.ContainsAny(name, `/\:`) {
		return false
	}
	return filepath.Base(name) == name
}

// resolveActiveAppDir locates the engine directory containing chrome.exe under instDir.
//
// Resolution order:
//  1. Fixed machine layout (`<root>\Application\zan-version.json`, shared with
//     zan-updater via platform.MachineAppLayoutRoot): strictly validates
//     Application\zan-version.json and Application\chrome.exe and NEVER falls
//     back to app-*, Application.old, or Application.staging.
//  2. Legacy SFX layout (`current.json` present): kept only for the optional
//     ZANSFX02 installer until it migrates to Application\.
//  3. Portable flat layout (`chrome.exe` beside ZanLauncher.exe).
//  4. Otherwise returns an error asking the user to re-run Zan Setup (including
//     interrupted swap states where Application was moved to Application.old).
func resolveActiveAppDir(instDir string, strictCurrent bool) (string, string, bool, error) {
	if platform.IsTempMachineAppDir(instDir) {
		return "", "", true, fmt.Errorf("refusing to launch from temporary directory %s; please re-run Zan Setup", filepath.Base(filepath.Clean(instDir)))
	}
	if root, ok := platform.MachineAppLayoutRoot(instDir); ok {
		appDir, err := platform.ValidateMachineAppDir(root)
		if err != nil {
			return "", "", true, err
		}
		return appDir, platform.MachineAppDirName, true, nil
	}

	ptrPath := filepath.Join(instDir, "current.json")
	if _, statErr := os.Stat(ptrPath); statErr == nil {
		var ptr platform.WindowsCurrentPointer
		readErr := state.ReadJSON(ptrPath, &ptr)
		if readErr == nil && isSafeChildAppDir(ptr.AppDir) {
			if strictCurrent {
				if verErr := installer.ValidateVersion(ptr.Version); verErr != nil {
					return "", "", false, fmt.Errorf("strict current launch: invalid current.json version %q: %w", ptr.Version, verErr)
				}
				expectedDir := "app-" + ptr.Version
				if ptr.AppDir != expectedDir {
					return "", "", false, fmt.Errorf("strict current launch: current.json appDir %q does not match version %q (expected %q)", ptr.AppDir, ptr.Version, expectedDir)
				}
			}
			cand := filepath.Join(instDir, ptr.AppDir)
			if info, err := os.Stat(filepath.Join(cand, "chrome.exe")); err == nil && !info.IsDir() {
				return cand, ptr.AppDir, false, nil
			}
			if strictCurrent {
				return "", "", false, fmt.Errorf("strict current launch: chrome.exe missing in %s", ptr.AppDir)
			}
		} else if strictCurrent {
			if readErr != nil {
				return "", "", false, fmt.Errorf("strict current launch: read current.json: %w", readErr)
			}
			return "", "", false, errors.New("strict current launch: invalid or empty current.json appDir")
		}

		// Legacy SFX fallback: pick highest semver app-<ver>\ containing chrome.exe.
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
				if info, err := os.Stat(filepath.Join(instDir, de.Name(), "chrome.exe")); err == nil && !info.IsDir() {
					dirs = append(dirs, verDir{name: de.Name(), ver: ver})
				}
			}
			if len(dirs) > 0 {
				sort.Slice(dirs, func(i, j int) bool {
					c, _ := manifest.CompareSemver(dirs[i].ver, dirs[j].ver)
					return c > 0
				})
				return filepath.Join(instDir, dirs[0].name), dirs[0].name, false, nil
			}
		}
	}

	// Portable flat layout (chrome.exe directly beside ZanLauncher.exe).
	if !strictCurrent {
		if info, err := os.Stat(filepath.Join(instDir, "chrome.exe")); err == nil && !info.IsDir() {
			return instDir, "", false, nil
		}
	}

	return "", "", true, fmt.Errorf("Zan installation is incomplete (%s/zan-version.json missing); please re-run Zan Setup", platform.MachineAppDirName)
}

// resolveUpdaterExe chooses the zan-updater.exe to spawn alongside the running
// ZanLauncher.exe. In machine layout it checks only the directory containing
// ZanLauncher.exe itself (never climbing to a parent directory, so a portable
// folder named "Application" cannot be hijacked by a sibling parent updater),
// falling back to appDir\zan-updater.exe for SFX/legacy layouts.
func resolveUpdaterExe(exeDir, appDir string, isMachine bool) string {
	if isMachine {
		sibling := filepath.Join(exeDir, "zan-updater.exe")
		if info, err := os.Stat(sibling); err == nil && !info.IsDir() {
			return sibling
		}
	}
	return filepath.Join(appDir, "zan-updater.exe")
}
