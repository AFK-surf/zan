package platform

import (
	"errors"
	"os"
	"path/filepath"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

const (
	legacyAppName      = "Zan"
	legacyUninstallKey = `Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan`
	legacyClientKey    = `Software\Clients\StartMenuInternet\Zan`
	legacyProgIDKey    = `Software\Classes\ZanHTML`
	legacyRegAppsKey   = `Software\RegisteredApplications`
	legacyCapVal       = `Software\Clients\StartMenuInternet\Zan\Capabilities`
)

type legacyCleanupBackend interface {
	readHKCUSZ(subkey, name string) (string, bool)
	deleteHKCUValue(subkey, name string) error
	deleteHKCUTree(subkey string) error
	readShortcutTarget(lnkPath string) (string, error)
	appDirInUse(dir string) bool
	exeInUse(path string) bool
	notifyShell()
}

type legacyCleanupPaths struct {
	ProfileDir, LocalAppData, LegacyDir, DesktopDir, ProgramsDir, UserDataDir, MachineInstallRoot string
}

func normWinPath(p string) string {
	p = strings.ReplaceAll(strings.TrimSpace(p), "/", `\`)
	for len(p) > 3 && strings.HasSuffix(p, `\`) {
		p = p[:len(p)-1]
	}
	return strings.ToLower(p)
}
func samePathFold(a, b string) bool {
	na, nb := normWinPath(a), normWinPath(b)
	return na != "" && na == nb
}
func pathWithinDir(target, dir string) bool {
	nt, nd := normWinPath(target), normWinPath(dir)
	return nt != "" && nd != "" && (nt == nd || strings.HasPrefix(nt, nd+`\`))
}
func extractCommandExe(cmd string) string {
	s := strings.TrimSpace(cmd)
	if strings.HasPrefix(s, `"`) {
		exe, _, ok := strings.Cut(s[1:], `"`)
		if !ok {
			return ""
		}
		return strings.TrimSpace(exe)
	}
	exe, _, _ := strings.Cut(s, " ")
	return exe
}
func isSafeNonReparseDir(dir string) bool {
	fi, err := os.Lstat(dir)
	return dir != "" && err == nil && !isReparsePath(dir) && fi.IsDir() && fi.Mode()&os.ModeSymlink == 0
}
func readLegacyPerUserMarker(dir string) (installer.InstallManifest, bool) {
	mp := filepath.Join(dir, installer.MarkerFile)
	if isReparsePath(mp) || hasMachineMarkerFile(mp) {
		return installer.InstallManifest{}, false
	}
	m, ok, err := installer.ReadMarker(dir)
	return m, err == nil && ok && installer.ValidateVersion(m.Version) == nil
}
func safeRemoveOwnedDirNoFollow(path string, depth int) bool {
	fi, err := os.Lstat(path)
	if err != nil {
		return errors.Is(err, os.ErrNotExist)
	}
	if isReparsePath(path) || fi.Mode()&os.ModeSymlink != 0 {
		return false
	}
	if !fi.IsDir() {
		err = os.Remove(path)
		return err == nil || errors.Is(err, os.ErrNotExist)
	}
	entries, err := os.ReadDir(path)
	if depth <= 0 || err != nil {
		return false
	}
	ok := true
	for _, de := range entries {
		ok = safeRemoveOwnedDirNoFollow(filepath.Join(path, de.Name()), depth-1) && ok
	}
	err = os.Remove(path)
	return ok && (err == nil || errors.Is(err, os.ErrNotExist))
}

func cleanupLegacyPerUserWithBackend(p legacyCleanupPaths, b legacyCleanupBackend) {
	if b == nil || p.LocalAppData == "" || !samePathFold(p.LegacyDir, filepath.Join(p.LocalAppData, "Programs", legacyAppName)) {
		return
	}
	for _, g := range []string{filepath.Join(p.LocalAppData, legacyAppName), p.UserDataDir, p.MachineInstallRoot} {
		if g != "" && (pathWithinDir(p.LegacyDir, g) || pathWithinDir(g, p.LegacyDir)) {
			return
		}
	}
	if (p.ProfileDir != "" && !isSafeNonReparseDir(p.ProfileDir)) || !isSafeNonReparseDir(p.LocalAppData) {
		return
	}
	hkcuDisp, _ := b.readHKCUSZ(legacyUninstallKey, "DisplayName")
	hkcuLoc, _ := b.readHKCUSZ(legacyUninstallKey, "InstallLocation")
	hkcuUninst, _ := b.readHKCUSZ(legacyUninstallKey, "UninstallString")
	hasHKCUUninstall := hkcuDisp != "" || hkcuLoc != "" || hkcuUninst != ""
	parentDir := filepath.Dir(p.LegacyDir)
	parentFi, parentErr := os.Lstat(parentDir)
	parentMissing := errors.Is(parentErr, os.ErrNotExist)
	parentSafe := parentErr == nil && !isReparsePath(parentDir) && parentFi.IsDir() && parentFi.Mode()&os.ModeSymlink == 0
	legacyFi, legacyErr := os.Lstat(p.LegacyDir)
	legacyMissing := parentMissing || (parentSafe && errors.Is(legacyErr, os.ErrNotExist))
	legacySafe := parentSafe && legacyErr == nil && !isReparsePath(p.LegacyDir) && legacyFi.IsDir() && legacyFi.Mode()&os.ModeSymlink == 0
	payloadClean := true
	var finalizeDir func()
	if legacySafe {
		if _, ok := readLegacyPerUserMarker(p.LegacyDir); ok {
			lockPath := filepath.Join(p.LegacyDir, ".install.lock")
			lock, acquired, lerr := state.TryLock(lockPath)
			if lerr != nil || !acquired {
				return
			}
			removeLock := false
			defer func() {
				lock.Unlock()
				if removeLock {
					_ = os.Remove(lockPath)
					_ = os.Remove(p.LegacyDir)
				}
			}()
			m, ok := readLegacyPerUserMarker(p.LegacyDir)
			owned := installer.ResolveOwned(m, ok)
			if !ok {
				return
			}
			if live, serr := installer.HasActiveStagingLock(p.LegacyDir, owned); serr != nil || live != "" {
				return
			}
			for _, rootExe := range []string{"ZanLauncher.exe", "chrome.exe"} {
				if b.exeInUse(filepath.Join(p.LegacyDir, rootExe)) {
					return
				}
			}
			for d := range owned.AppDirs {
				full := filepath.Join(p.LegacyDir, d)
				if isSafeNonReparseDir(full) && b.appDirInUse(full) {
					return
				}
			}
			for _, set := range []map[string]bool{owned.AppDirs, owned.StagingDirs} {
				for d := range set {
					full := filepath.Join(p.LegacyDir, d)
					if !safeRemoveOwnedDirNoFollow(full, 16) {
						payloadClean = false
					} else if strings.HasPrefix(d, ".staging-app-") {
						_ = os.Remove(full + ".lock")
					}
				}
			}
			for _, f := range append([]string{"ZanLauncher.exe", "ZanLauncher.exe.old", "zan-updater.exe", "zan-updater.exe.old", "zan.ico", "current.json"}, m.OwnedRootFiles...) {
				if f != "Uninstall.exe" && f != "" && f != "." && f != ".." && f != installer.MarkerFile && !strings.ContainsAny(f, `/\`) {
					full := filepath.Join(p.LegacyDir, f)
					if fi, err := os.Lstat(full); err == nil && !fi.IsDir() {
						if rerr := os.Remove(full); rerr != nil && !errors.Is(rerr, os.ErrNotExist) {
							payloadClean = false
						}
					}
				}
			}
			if payloadClean {
				if uninst := filepath.Join(p.LegacyDir, "Uninstall.exe"); func() bool { fi, err := os.Lstat(uninst); return err == nil && !fi.IsDir() }() {
					if rerr := os.Remove(uninst); rerr != nil && !errors.Is(rerr, os.ErrNotExist) {
						payloadClean = false
					}
				}
				if payloadClean {
					finalizeDir = func() { _ = os.Remove(filepath.Join(p.LegacyDir, installer.MarkerFile)); removeLock = true }
				}
			}
		}
	}
	if !payloadClean {
		return
	}
	targetMissing := func(name string) bool {
		if legacyMissing {
			return true
		}
		if !legacySafe {
			return false
		}
		_, err := os.Lstat(filepath.Join(p.LegacyDir, name))
		return errors.Is(err, os.ErrNotExist)
	}
	matchDeadTarget := func(target string, names ...string) bool {
		for _, n := range names {
			if samePathFold(target, filepath.Join(p.LegacyDir, n)) {
				return targetMissing(n)
			}
		}
		return false
	}
	changed := false
	cleanLnk := func(dir, name string, targets ...string) {
		if !isSafeNonReparseDir(dir) {
			return
		}
		lnk := filepath.Join(dir, name)
		if fi, err := os.Lstat(lnk); err == nil && !isReparsePath(lnk) && !fi.IsDir() && fi.Mode()&os.ModeSymlink == 0 {
			if target, err := b.readShortcutTarget(lnk); err == nil && matchDeadTarget(target, targets...) && os.Remove(lnk) == nil {
				changed = true
			}
		}
	}
	cleanLnk(p.DesktopDir, legacyAppName+".lnk", "ZanLauncher.exe", "chrome.exe")
	cleanLnk(p.ProgramsDir, legacyAppName+".lnk", "ZanLauncher.exe", "chrome.exe")
	if smDir := filepath.Join(p.ProgramsDir, legacyAppName); isSafeNonReparseDir(p.ProgramsDir) && isSafeNonReparseDir(smDir) {
		cleanLnk(smDir, legacyAppName+".lnk", "ZanLauncher.exe", "chrome.exe")
		cleanLnk(smDir, "Uninstall "+legacyAppName+".lnk", "Uninstall.exe")
		changed = os.Remove(smDir) == nil || changed
	}
	if cmd, ok := b.readHKCUSZ(legacyClientKey+`\shell\open\command`, ""); ok && matchDeadTarget(extractCommandExe(cmd), "ZanLauncher.exe", "chrome.exe") {
		changed = b.deleteHKCUTree(legacyClientKey) == nil || changed
	}
	if cmd, ok := b.readHKCUSZ(legacyProgIDKey+`\shell\open\command`, ""); ok && matchDeadTarget(extractCommandExe(cmd), "ZanLauncher.exe", "chrome.exe") {
		changed = b.deleteHKCUTree(legacyProgIDKey) == nil || changed
	}
	if capVal, ok := b.readHKCUSZ(legacyRegAppsKey, legacyAppName); ok && strings.EqualFold(strings.TrimSpace(capVal), legacyCapVal) {
		_, c1 := b.readHKCUSZ(legacyClientKey+`\shell\open\command`, "")
		_, c2 := b.readHKCUSZ(legacyClientKey, "")
		if !c1 && !c2 {
			changed = b.deleteHKCUValue(legacyRegAppsKey, legacyAppName) == nil || changed
		}
	}
	if uninstOwned := (strings.TrimSpace(hkcuLoc) != "" && samePathFold(hkcuLoc, p.LegacyDir)) ||
		(strings.TrimSpace(hkcuLoc) == "" && samePathFold(extractCommandExe(hkcuUninst), filepath.Join(p.LegacyDir, "Uninstall.exe"))); hasHKCUUninstall && uninstOwned &&
		targetMissing("Uninstall.exe") && targetMissing("ZanLauncher.exe") && targetMissing("chrome.exe") {
		changed = b.deleteHKCUTree(legacyUninstallKey) == nil || changed
	}
	if finalizeDir != nil {
		finalizeDir()
	}
	if changed {
		b.notifyShell()
	}
}
