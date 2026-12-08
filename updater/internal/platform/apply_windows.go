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

	"github.com/AFK-surf/zan/updater/internal/state"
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
)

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
// changed (propagating errors before flipping current.json), atomically updates INSTDIR\current.json,
// and updates HKCU Uninstall DisplayVersion (P1-12/13, U04, U05).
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

	instLock, okInst, errInst := state.TryLock(filepath.Join(instDir, ".install.lock"))
	if errInst != nil {
		return errInst
	}
	if !okInst {
		return errors.New("another Zan installation or update is in progress for this install root")
	}
	defer instLock.Unlock()

	err = promoteWindowsVersionedApp(instDir, stagedDir, version, expectedTreeSHA, winActivateHooks{
		grantACL:     GrantAppContainerACL,
		swapLauncher: swapRunningWindowsExe,
		updateRegistry: func(instDir, targetDir, version string) {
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
		},
	})
	if err != nil {
		return err
	}

	_ = os.Remove(p.PendingFile)
	_ = os.Remove(p.ShellActiveFile)
	return nil
}

// isWindowsAppDirInUse returns true when an older app-* directory's browser
// binaries are currently mapped/locked by any running process (including a
// different --user-data-dir sharing the same install root — U05).
func isWindowsAppDirInUse(dir string) bool {
	for _, bin := range []string{"chrome.exe", "chrome.dll", "zan_invar_shell.dll"} {
		p := filepath.Join(dir, bin)
		if _, err := os.Stat(p); err != nil {
			continue
		}
		f, err := os.OpenFile(p, os.O_RDWR, 0)
		if err != nil {
			// Sharing violation or access denied while mapped by a running process:
			// fail closed so we never partially delete unlocked paks/DLLs under it.
			return true
		}
		_ = f.Close()
	}
	return false
}

// CleanupOldWindowsVersions deletes Zan-owned old app-* and recorded .staging-app-*
// directories ONLY when no Zan browser instance is running, apply/check/install-root
// locks are acquired, and the target app-* binaries are not mapped by another profile
// sharing the same install root (P0-3, U04, U05).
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

	instLock, ok3, err3 := state.TryLock(filepath.Join(instDir, ".install.lock"))
	if err3 != nil || !ok3 {
		return
	}
	defer instLock.Unlock()

	// Re-check browser liveness after acquiring locks.
	if probe.HasActiveBrowserInstance(p.UserDataDir) {
		return
	}

	_ = os.Remove(filepath.Join(instDir, "ZanLauncher.exe.old"))
	cleanupOwnedWindowsDirs(instDir, activeAppDir, isWindowsAppDirInUse)
}
