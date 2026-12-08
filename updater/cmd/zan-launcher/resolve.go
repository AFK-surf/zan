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
// When strictCurrent is true (set by Zan Setup's post-install "Launch Zan" button via
// ZAN_LAUNCHER_STRICT_CURRENT=1), it requires current.json to point to a direct child
// directory whose chrome.exe exists and NEVER silently falls back to an older app-*
// version. When strictCurrent is false (daily Start Menu / Desktop launch), existing
// fallback resilience to the highest semver app-* or portable flat layout is preserved.
func resolveActiveAppDir(instDir string, strictCurrent bool) (string, string, error) {
	var ptr platform.WindowsCurrentPointer
	readErr := state.ReadJSON(filepath.Join(instDir, "current.json"), &ptr)
	if readErr == nil && isSafeChildAppDir(ptr.AppDir) {
		if strictCurrent {
			if verErr := installer.ValidateVersion(ptr.Version); verErr != nil {
				return "", "", fmt.Errorf("strict current launch: invalid current.json version %q: %w", ptr.Version, verErr)
			}
			expectedDir := "app-" + ptr.Version
			if ptr.AppDir != expectedDir {
				return "", "", fmt.Errorf("strict current launch: current.json appDir %q does not match version %q (expected %q)", ptr.AppDir, ptr.Version, expectedDir)
			}
		}
		cand := filepath.Join(instDir, ptr.AppDir)
		if info, err := os.Stat(filepath.Join(cand, "chrome.exe")); err == nil && !info.IsDir() {
			return cand, ptr.AppDir, nil
		}
		if strictCurrent {
			return "", "", fmt.Errorf("strict current launch: chrome.exe missing in %s", ptr.AppDir)
		}
	} else if strictCurrent {
		if readErr != nil {
			return "", "", fmt.Errorf("strict current launch: read current.json: %w", readErr)
		}
		return "", "", errors.New("strict current launch: invalid or empty current.json appDir")
	}

	// Daily launch fallback: pick highest semver app-<ver>\ containing chrome.exe.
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
			return filepath.Join(instDir, dirs[0].name), dirs[0].name, nil
		}
	}

	// Portable flat layout fallback.
	return instDir, "", nil
}
