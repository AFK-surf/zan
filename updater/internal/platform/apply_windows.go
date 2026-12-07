//go:build windows

package platform

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

const (
	winProcessQueryLimitedInformation = 0x1000
	winSynchronize                    = 0x00100000
	winWaitObject0                    = 0x00000000
	winWaitTimeout                    = 0x00000102
	winStillActive                    = 259
)

var (
	modKernel32Win     = syscall.NewLazyDLL("kernel32.dll")
	procOpenProcess    = modKernel32Win.NewProc("OpenProcess")
	procWaitForSingle  = modKernel32Win.NewProc("WaitForSingleObject")
	procGetExitCode    = modKernel32Win.NewProc("GetExitCodeProcess")
	procCloseHandleWin = modKernel32Win.NewProc("CloseHandle")
	procGetCmdLineW    = modKernel32Win.NewProc("GetCommandLineW")

	ErrPortableInstall = errors.New("portable zip installation does not support Layer B binary self-update")
)

// WindowsCurrentPointer is stored atomically in INSTDIR\current.json (P1-12).
type WindowsCurrentPointer struct {
	Version   string `json:"version"`
	AppDir    string `json:"appDir"` // e.g. "app-0.3.1"
	UpdatedAt string `json:"updatedAt"`
}

// GetRawWindowsCommandLine returns the verbatim Win32 GetCommandLineW() string (P0-3).
func GetRawWindowsCommandLine() string {
	ptr, _, _ := procGetCmdLineW.Call()
	if ptr == 0 {
		return ""
	}
	var u16 []uint16
	for i := uintptr(0); ; i += 2 {
		ch := *(*uint16)(unsafe.Pointer(ptr + i))
		if ch == 0 {
			break
		}
		u16 = append(u16, ch)
	}
	return syscall.UTF16ToString(u16)
}

// OSProbe implements ProcessProbe on Windows.
type OSProbe struct{}

// HasActiveBrowserInstance checks if Chromium holds an exclusive lock on UserData\lockfile.
func (OSProbe) HasActiveBrowserInstance(userDataDir string) bool {
	lockPath := filepath.Join(userDataDir, "lockfile")
	if _, err := os.Stat(lockPath); err != nil {
		return false
	}
	f, err := os.OpenFile(lockPath, os.O_RDWR, 0)
	if err != nil {
		// Sharing violation means Chromium is actively holding the lockfile.
		return true
	}
	_ = f.Close()
	return false
}

// WaitOrCheckAlive waits up to holdDuration on pid and retrieves its real Win32 exit code (P1-B).
func (OSProbe) WaitOrCheckAlive(pid int, holdDuration time.Duration) (bool, int, bool) {
	h, _, _ := procOpenProcess.Call(
		uintptr(winSynchronize|winProcessQueryLimitedInformation),
		0,
		uintptr(pid),
	)
	if h == 0 {
		return false, 0, false
	}
	defer procCloseHandleWin.Call(h)

	ms := uint32(holdDuration.Milliseconds())
	r, _, _ := procWaitForSingle.Call(h, uintptr(ms))
	if r == winWaitTimeout {
		return true, 0, false
	}
	if r == winWaitObject0 {
		var code uint32
		ok, _, _ := procGetExitCode.Call(h, uintptr(unsafe.Pointer(&code)))
		if ok != 0 && code != winStillActive {
			return false, int(code), true
		}
	}
	return false, 0, false
}

// IsInstalledMode returns true when instDir contains the NSIS .zan-installed marker.
// Portable zip directories omit .zan-installed and only allow Layer A shell updates.
func IsInstalledMode(instDir string) bool {
	_, err := os.Stat(filepath.Join(instDir, ".zan-installed"))
	return err == nil
}

// GrantAppContainerACL applies Chromium renderer sandbox RX permissions inside staging BEFORE
// activation so moved directories never lose sandbox ACLs on NTFS (P1-13).
func GrantAppContainerACL(targetDir string) error {
	cmd := exec.Command(
		"icacls",
		targetDir,
		"/grant", "*S-1-15-2-1:(OI)(CI)(RX)",
		"/grant", "*S-1-15-2-2:(OI)(CI)(RX)",
		"/T", "/Q",
	)
	if out, err := cmd.CombinedOutput(); err != nil {
		return fmt.Errorf("icacls AppContainer RX failed: %w: %s", err, strings.TrimSpace(string(out)))
	}
	return nil
}

// ActivateWindowsVersionedApp promotes a verified staging directory into INSTDIR\app-<ver>\,
// grants AppContainer RX ACL BEFORE activation, updates ZanLauncher.exe via rename-to-.old if
// changed, atomically updates INSTDIR\current.json, and updates HKCU Uninstall DisplayVersion (P1-12/13).
func ActivateWindowsVersionedApp(p state.Paths, instDir, stagedDir, version, expectedTreeSHA string) error {
	if !IsInstalledMode(instDir) {
		return ErrPortableInstall
	}
	lock, ok, err := state.TryLock(p.ApplyLockFile)
	if err != nil {
		return err
	}
	if !ok {
		return errors.New("another update activation is in progress")
	}
	defer lock.Unlock()

	// 1. Grant AppContainer RX ACL inside stagedDir BEFORE renaming to app-<ver>\ (P1-13).
	if err := GrantAppContainerACL(stagedDir); err != nil {
		return err
	}

	// 2. Verify canonical treeSha256 (platform-aware win32-x64 — P0-2).
	if expectedTreeSHA != "" {
		got, err := tree.HashDirForPlatform(stagedDir, "win32-x64")
		if err != nil {
			return err
		}
		if got != expectedTreeSHA {
			return fmt.Errorf("staged Windows treeSha256 mismatch: got %s want %s", got, expectedTreeSHA)
		}
	}

	// 3. Move stagedDir into INSTDIR\app-<ver>\ (replacing any incomplete prior attempt).
	appDirName := "app-" + version
	targetDir := filepath.Join(instDir, appDirName)
	if _, err := os.Stat(targetDir); err == nil {
		_ = os.RemoveAll(targetDir)
	}
	if err := os.Rename(stagedDir, targetDir); err != nil {
		return fmt.Errorf("promote %s -> %s: %w", stagedDir, targetDir, err)
	}

	// 4. Self-update root ZanLauncher.exe if the new version includes one (P2: rename running exe to .old).
	newLauncher := filepath.Join(targetDir, "ZanLauncher.exe")
	rootLauncher := filepath.Join(instDir, "ZanLauncher.exe")
	if _, err := os.Stat(newLauncher); err == nil {
		_ = swapRunningWindowsExe(newLauncher, rootLauncher)
	}

	// 4b. Refresh stable INSTDIR\zan.ico if present in the new version (P1-6).
	newIco := filepath.Join(targetDir, "zan.ico")
	if rawIco, err := os.ReadFile(newIco); err == nil {
		_ = state.WriteFileAtomic(filepath.Join(instDir, "zan.ico"), rawIco, 0o644)
	}

	// 5. Record version ownership in .zan-installed BEFORE flipping current.json
	// so Launcher cleanup and Uninstall.exe share one ownership manifest with SFX.
	if err := installer.RecordOwnedVersion(instDir, version, appDirName); err != nil {
		return fmt.Errorf("record owned version %s: %w", version, err)
	}

	// 5b. Atomically update INSTDIR\current.json so next launch boots app-<ver>\chrome.exe.
	ptr := WindowsCurrentPointer{
		Version:   version,
		AppDir:    appDirName,
		UpdatedAt: time.Now().UTC().Format(time.RFC3339),
	}
	if err := state.WriteJSONAtomic(filepath.Join(instDir, "current.json"), ptr); err != nil {
		return err
	}

	// 6. Best-effort update HKCU DisplayVersion and stable icon paths (P1-6: INSTDIR\zan.ico survives app-* cleanup).
	iconVal := filepath.Join(instDir, "zan.ico") + ",0"
	if _, err := os.Stat(filepath.Join(instDir, "zan.ico")); err != nil {
		iconVal = filepath.Join(targetDir, "chrome.exe") + ",0"
	}
	_ = exec.Command(
		"reg", "add",
		`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan`,
		"/v", "DisplayVersion", "/t", "REG_SZ", "/d", version, "/f",
	).Run()
	_ = exec.Command(
		"reg", "add",
		`HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan`,
		"/v", "DisplayIcon", "/t", "REG_SZ", "/d", iconVal, "/f",
	).Run()
	for _, regKey := range []string{
		`HKCU\Software\Classes\ZanHTML\DefaultIcon`,
		`HKCU\Software\Clients\StartMenuInternet\Zan\DefaultIcon`,
	} {
		_ = exec.Command("reg", "add", regKey, "/ve", "/t", "REG_SZ", "/d", iconVal, "/f").Run()
	}
	for _, appIcon := range []struct{ key, val string }{
		{`HKCU\Software\Classes\ZanHTML\Application`, "ApplicationIcon"},
		{`HKCU\Software\Clients\StartMenuInternet\Zan\Capabilities`, "ApplicationIcon"},
	} {
		_ = exec.Command("reg", "add", appIcon.key, "/v", appIcon.val, "/t", "REG_SZ", "/d", iconVal, "/f").Run()
	}

	_ = os.Remove(p.PendingFile)
	_ = os.Remove(p.ShellActiveFile)
	return nil
}

func swapRunningWindowsExe(newExe, dstExe string) error {
	oldHash, _, err1 := tree.HashFile(dstExe)
	newHash, _, err2 := tree.HashFile(newExe)
	if err1 == nil && err2 == nil && oldHash == newHash {
		return nil
	}
	oldBackup := dstExe + ".old"
	_ = os.Remove(oldBackup)
	if _, err := os.Stat(dstExe); err == nil {
		if err := os.Rename(dstExe, oldBackup); err != nil {
			return err
		}
	}
	raw, err := os.ReadFile(newExe)
	if err != nil {
		_ = os.Rename(oldBackup, dstExe)
		return err
	}
	if err := state.WriteFileAtomic(dstExe, raw, 0o755); err != nil {
		_ = os.Rename(oldBackup, dstExe)
		return err
	}
	return nil
}

// CleanupOldWindowsVersions deletes old app-* directories ONLY when no Zan browser instance
// is running AND both apply/check locks are acquired, preventing partial deletion of a running
// older version's unlocked DLLs/paks or an active .staging-app-* build (P0-3).
func CleanupOldWindowsVersions(p state.Paths, instDir, activeAppDir string) {
	probe := OSProbe{}
	if probe.HasActiveBrowserInstance(p.UserDataDir) {
		return
	}
	applyLock, ok1, err1 := state.TryLock(p.ApplyLockFile)
	if err1 != nil || !ok1 {
		return
	}
	defer applyLock.Unlock()

	checkLock, ok2, err2 := state.TryLock(p.CheckLockFile)
	if err2 != nil || !ok2 {
		return
	}
	defer checkLock.Unlock()

	// Re-check browser liveness after acquiring locks.
	if probe.HasActiveBrowserInstance(p.UserDataDir) {
		return
	}

	_ = os.Remove(filepath.Join(instDir, "ZanLauncher.exe.old"))
	manifest, hasMarker, err := installer.ReadMarker(instDir)
	if err != nil {
		return
	}
	allowedOwned := map[string]bool{}
	strictManifest := hasMarker && manifest.Format == "zan-manifest-v1"
	if strictManifest {
		for _, d := range manifest.OwnedAppDirs {
			allowedOwned[d] = true
		}
		if manifest.AppDir != "" {
			allowedOwned[manifest.AppDir] = true
		}
	}
	entries, err := os.ReadDir(instDir)
	if err != nil {
		return
	}
	for _, de := range entries {
		name := de.Name()
		if !de.IsDir() || name == activeAppDir {
			continue
		}
		if strings.HasPrefix(name, ".staging-app-") {
			_ = os.RemoveAll(filepath.Join(instDir, name))
			continue
		}
		if !strings.HasPrefix(name, "app-") {
			continue
		}
		if strictManifest {
			// Only remove directories explicitly owned in the .zan-installed manifest.
			if allowedOwned[name] {
				_ = os.RemoveAll(filepath.Join(instDir, name))
			}
			continue
		}
		// Legacy pre-manifest install: only remove app-<digit>... version dirs,
		// never user-created folders like app-user-notes.
		ver := strings.TrimPrefix(name, "app-")
		if len(ver) > 0 && ver[0] >= '0' && ver[0] <= '9' && installer.ValidateVersion(ver) == nil {
			_ = os.RemoveAll(filepath.Join(instDir, name))
		}
	}
}
