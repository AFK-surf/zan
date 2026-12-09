package main

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

const (
	shellAppName      = "Zan"
	shellPublisher    = "AFK-surf"
	shellProgIDHTML   = "ZanHTML"
	shellUninstallKey = `Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan`
	shellClientKey    = `Software\Clients\StartMenuInternet\Zan`
)

// regBackend abstracts HKCU registry + shortcut operations so both the Windows
// production implementation and cross-platform fault-injection unit tests exercise
// the exact same transactional register/rollback and retry-safe unregister logic.
type regBackend interface {
	readSZ(subkey, name string) (string, bool)
	writeSZ(subkey, name, val string) error
	readDWORD(subkey, name string) (uint32, bool)
	writeDWORD(subkey, name string, val uint32) error
	deleteValue(subkey, name string) error
	deleteTree(subkey string) error
	notifyShell()
	removeShortcuts()
}

type szSnap struct {
	subkey, name string
	hadPrev      bool
	prevVal      string
}

type dwSnap struct {
	subkey, name string
	hadPrev      bool
	prevVal      uint32
}

type shortcutSpec struct {
	path   string
	target string
	args   string
	icon   string
}

type fileSnap struct {
	path      string
	hadPrev   bool
	prevBytes []byte
}

// applyShortcutsAtomically snapshots every target shortcut path before calling
// applyFn. If applyFn fails mid-way (e.g. Start Menu .lnk already overwritten
// for dir B before Desktop .lnk fails), every pre-existing shortcut is restored
// byte-for-byte to its previous target (dir A) and every newly created shortcut
// (and newly created empty parent directory) is removed.
func applyShortcutsAtomically(specs []shortcutSpec, applyFn func([]shortcutSpec) error) error {
	snaps := make([]fileSnap, 0, len(specs))
	var createdDirs []string
	seenDirs := map[string]bool{}
	for _, sp := range specs {
		prev, err := os.ReadFile(sp.path)
		if err != nil && !errors.Is(err, os.ErrNotExist) {
			return fmt.Errorf("snapshot shortcut %s: %w", sp.path, err)
		}
		snaps = append(snaps, fileSnap{
			path:      sp.path,
			hadPrev:   err == nil,
			prevBytes: prev,
		})
	}
	for _, sp := range specs {
		dir := filepath.Dir(sp.path)
		if !seenDirs[dir] {
			seenDirs[dir] = true
			if _, err := os.Stat(dir); errors.Is(err, os.ErrNotExist) {
				if mkErr := os.MkdirAll(dir, 0o755); mkErr != nil {
					for i := len(createdDirs) - 1; i >= 0; i-- {
						_ = os.Remove(createdDirs[i])
					}
					return mkErr
				}
				createdDirs = append(createdDirs, dir)
			}
		}
	}
	if err := applyFn(specs); err != nil {
		for _, s := range snaps {
			if s.hadPrev {
				_ = os.WriteFile(s.path, s.prevBytes, 0o644)
			} else {
				_ = os.Remove(s.path)
			}
		}
		for i := len(createdDirs) - 1; i >= 0; i-- {
			_ = os.Remove(createdDirs[i])
		}
		return err
	}
	return nil
}

// applyShellIntegration writes Zan's HKCU entries AND creates shortcuts inside
// a single rollback transaction: if EITHER any HKCU write OR shortcut creation
// fails, every HKCU mutation made during this call is restored to its exact
// pre-call state. Shortcut rollback is strictly scoped to files actually touched
// by createShortcutsFn (via applyShortcutsAtomically), so registration failure
// never deletes pre-existing user shortcuts.
func applyShellIntegration(b regBackend, instDir, version string, estKB uint32, desktopShortcut bool, createShortcutsFn func(string, bool) error) error {
	launcher := filepath.Join(instDir, "ZanLauncher.exe")
	uninst := filepath.Join(instDir, "Uninstall.exe")
	icoRef := filepath.Join(instDir, "zan.ico") + ",0"

	szWrites := [][3]string{
		{shellUninstallKey, "DisplayName", shellAppName},
		{shellUninstallKey, "DisplayVersion", version},
		{shellUninstallKey, "Publisher", shellPublisher},
		{shellUninstallKey, "InstallLocation", instDir},
		{shellUninstallKey, "DisplayIcon", icoRef},
		{shellUninstallKey, "UninstallString", `"` + uninst + `" --uninstall`},
		{shellUninstallKey, "QuietUninstallString", `"` + uninst + `" --uninstall /S`},
		{`Software\Classes\` + shellProgIDHTML, "", "Zan HTML Document"},
		{`Software\Classes\` + shellProgIDHTML + `\DefaultIcon`, "", icoRef},
		{`Software\Classes\` + shellProgIDHTML + `\Application`, "ApplicationName", shellAppName},
		{`Software\Classes\` + shellProgIDHTML + `\Application`, "ApplicationDescription", "Zan Browser"},
		{`Software\Classes\` + shellProgIDHTML + `\Application`, "ApplicationIcon", icoRef},
		{`Software\Classes\` + shellProgIDHTML + `\shell\open\command`, "", `"` + launcher + `" --single-argument %1`},
		{shellClientKey, "", shellAppName},
		{shellClientKey + `\DefaultIcon`, "", icoRef},
		{shellClientKey + `\shell\open\command`, "", `"` + launcher + `"`},
		{shellClientKey + `\Capabilities`, "ApplicationName", shellAppName},
		{shellClientKey + `\Capabilities`, "ApplicationDescription", "Zan Browser"},
		{shellClientKey + `\Capabilities`, "ApplicationIcon", icoRef},
		{shellClientKey + `\Capabilities\Startmenu`, "StartMenuInternet", shellAppName},
		{`Software\RegisteredApplications`, shellAppName, shellClientKey + `\Capabilities`},
	}
	for _, proto := range []string{"http", "https"} {
		szWrites = append(szWrites, [3]string{shellClientKey + `\Capabilities\URLAssociations`, proto, shellProgIDHTML})
	}
	for _, ext := range []string{".htm", ".html", ".shtml", ".xht", ".xhtml", ".webp", ".pdf"} {
		szWrites = append(szWrites, [3]string{shellClientKey + `\Capabilities\FileAssociations`, ext, shellProgIDHTML})
	}
	dwWrites := []struct {
		name string
		val  uint32
	}{
		{"NoModify", 1},
		{"NoRepair", 1},
		{"EstimatedSize", estKB},
	}

	var appliedSZ []szSnap
	var appliedDW []dwSnap
	rollback := func() {
		for i := len(appliedDW) - 1; i >= 0; i-- {
			s := appliedDW[i]
			if s.hadPrev {
				_ = b.writeDWORD(s.subkey, s.name, s.prevVal)
			} else {
				_ = b.deleteValue(s.subkey, s.name)
			}
		}
		for i := len(appliedSZ) - 1; i >= 0; i-- {
			s := appliedSZ[i]
			if s.hadPrev {
				_ = b.writeSZ(s.subkey, s.name, s.prevVal)
			} else {
				_ = b.deleteValue(s.subkey, s.name)
			}
		}
		b.notifyShell()
	}

	for _, w := range szWrites {
		prev, ok := b.readSZ(w[0], w[1])
		if err := b.writeSZ(w[0], w[1], w[2]); err != nil {
			rollback()
			return fmt.Errorf("register Windows shell integration: %w", err)
		}
		appliedSZ = append(appliedSZ, szSnap{subkey: w[0], name: w[1], hadPrev: ok, prevVal: prev})
	}
	for _, dw := range dwWrites {
		prev, ok := b.readDWORD(shellUninstallKey, dw.name)
		if err := b.writeDWORD(shellUninstallKey, dw.name, dw.val); err != nil {
			rollback()
			return fmt.Errorf("register Windows shell integration: %w", err)
		}
		appliedDW = append(appliedDW, dwSnap{subkey: shellUninstallKey, name: dw.name, hadPrev: ok, prevVal: prev})
	}
	if createShortcutsFn != nil {
		if err := createShortcutsFn(instDir, desktopShortcut); err != nil {
			rollback()
			return fmt.Errorf("create shortcuts: %w", err)
		}
	}
	b.notifyShell()
	return nil
}

// removeShellRegistration removes shared HKCU keys and shortcuts ONLY when
// Uninstall\Zan\InstallLocation matches instDir. Auxiliary keys (RegisteredApplications,
// StartMenuInternet, ProgID) are deleted BEFORE Uninstall\Zan so that if any deletion
// fails mid-way, InstallLocation remains readable and a subsequent uninstall retry
// still matches ownership and finishes removing every leftover key.
func removeShellRegistration(b regBackend, instDir string) error {
	loc, ok := b.readSZ(shellUninstallKey, "InstallLocation")
	if !ok || loc == "" {
		return nil
	}
	if !strings.EqualFold(filepath.Clean(loc), filepath.Clean(instDir)) {
		return nil
	}
	b.removeShortcuts()
	var errs []string
	if err := b.deleteValue(`Software\RegisteredApplications`, shellAppName); err != nil {
		errs = append(errs, err.Error())
	}
	for _, key := range []string{shellClientKey, `Software\Classes\` + shellProgIDHTML} {
		if err := b.deleteTree(key); err != nil {
			errs = append(errs, err.Error())
		}
	}
	if len(errs) == 0 {
		if err := b.deleteTree(shellUninstallKey); err != nil {
			errs = append(errs, err.Error())
		}
	}
	b.notifyShell()
	if len(errs) > 0 {
		return fmt.Errorf("unregister HKCU integration: %s", strings.Join(errs, "; "))
	}
	return nil
}

// isInstalledUninstaller returns true only when exePath is directly
// <instDir>/Uninstall.exe (case-insensitive), preventing self-delete from ever
// targeting an unrelated setup binary or a path outside instDir.
func isInstalledUninstaller(exePath, instDir string) bool {
	if exePath == "" || instDir == "" {
		return false
	}
	cleanExe := filepath.Clean(exePath)
	cleanDir := filepath.Clean(instDir)
	if !strings.EqualFold(filepath.Base(cleanExe), "Uninstall.exe") {
		return false
	}
	return strings.EqualFold(filepath.Dir(cleanExe), cleanDir)
}
