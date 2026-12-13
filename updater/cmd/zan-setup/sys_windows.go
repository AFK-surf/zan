//go:build windows

package main

import (
	"encoding/base64"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"unicode/utf16"
	"unsafe"
)

const (
	appName           = "Zan"
	publisher         = "AFK-surf"
	zanAppUserModelID = "AFKSurf.Zan"
	uninstallKey      = `Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan`
	clientKey    = `Software\Clients\StartMenuInternet\Zan`
	progIDHTML   = "ZanHTML"

	hkeyCurrentUser       = uintptr(0x80000001)
	keyWrite              = 0x20006
	keyRead               = 0x20019
	regSZ                 = 1
	regDWORD              = 4
	createNoWindow        = 0x08000000
	shcneAssocChg         = 0x08000000
	movefileDelayReboot   = 0x00000004
	errFileNotFoundWin32  = 2
)

var (
	advapi32            = syscall.NewLazyDLL("advapi32.dll")
	procRegCreateKeyExW = advapi32.NewProc("RegCreateKeyExW")
	procRegOpenKeyExW   = advapi32.NewProc("RegOpenKeyExW")
	procRegSetValueExW  = advapi32.NewProc("RegSetValueExW")
	procRegQueryValueW  = advapi32.NewProc("RegQueryValueExW")
	procRegDeleteTreeW  = advapi32.NewProc("RegDeleteTreeW")
	procRegDeleteValW   = advapi32.NewProc("RegDeleteValueW")
	procRegCloseKey     = advapi32.NewProc("RegCloseKey")

	shell32            = syscall.NewLazyDLL("shell32.dll")
	procSHChangeNotify = shell32.NewProc("SHChangeNotify")

	procMoveFileExW = kernel32.NewProc("MoveFileExW")
)

func defaultInstallDir() string {
	if local := os.Getenv("LOCALAPPDATA"); local != "" {
		return filepath.Join(local, "Programs", appName)
	}
	home, _ := os.UserHomeDir()
	return filepath.Join(home, "AppData", "Local", "Programs", appName)
}

// cleanupLegacyFlatInstall removes leftover root Chromium files ONLY AFTER the
// new versioned install has succeeded and been committed.
func cleanupLegacyFlatInstall(instDir string) {
	rootChrome := filepath.Join(instDir, "chrome.exe")
	if !fileExists(rootChrome) {
		return
	}
	// Remove known legacy flat-layout root binaries without running an untrusted
	// legacy uninstaller that could remove our newly written versioned layout.
	for _, legacy := range []string{
		"chrome.exe", "chrome.dll", "chrome_elf.dll", "chrome_100_percent.pak",
		"chrome_200_percent.pak", "resources.pak", "icudtl.dat", "v8_context_snapshot.bin",
	} {
		_ = os.Remove(filepath.Join(instDir, legacy))
	}
}

func grantAppContainerACL(appDir string) error {
	cmd := exec.Command(
		filepath.Join(systemDir(), "icacls.exe"),
		appDir,
		"/grant", "*S-1-15-2-1:(OI)(CI)(RX)",
		"/grant", "*S-1-15-2-2:(OI)(CI)(RX)",
		"/T", "/Q",
	)
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: createNoWindow}
	out, err := cmd.CombinedOutput()
	if err != nil {
		return fmt.Errorf("icacls AppContainer RX failed: %w: %s", err, strings.TrimSpace(string(out)))
	}
	return nil
}

func encodePowerShellUTF16(script string) string {
	u16 := utf16.Encode([]rune(script))
	raw := make([]byte, len(u16)*2)
	for i, v := range u16 {
		raw[i*2] = byte(v)
		raw[i*2+1] = byte(v >> 8)
	}
	return base64.StdEncoding.EncodeToString(raw)
}

func createShortcutsAt(instDir, smDir, desktop string, createDesktop bool) error {
	launcher := filepath.Join(instDir, "ZanLauncher.exe")
	uninst := filepath.Join(instDir, "Uninstall.exe")
	ico := filepath.Join(instDir, "zan.ico")

	specs := []shortcutSpec{
		{path: filepath.Join(smDir, appName+".lnk"), target: launcher, args: "", icon: ico, appUserModelID: zanAppUserModelID},
		{path: filepath.Join(smDir, "Uninstall "+appName+".lnk"), target: uninst, args: "--uninstall", icon: ico},
	}
	if createDesktop {
		specs = append(specs, shortcutSpec{path: filepath.Join(desktop, appName+".lnk"), target: launcher, args: "", icon: ico, appUserModelID: zanAppUserModelID})
	}

	return applyShortcutsAtomically(specs, writeShortcutsCOM)
}

func createShortcuts(instDir string, createDesktop bool) error {
	smDir := filepath.Join(os.Getenv("APPDATA"), "Microsoft", "Windows", "Start Menu", "Programs", appName)
	desktop := filepath.Join(os.Getenv("USERPROFILE"), "Desktop")
	return createShortcutsAt(instDir, smDir, desktop, createDesktop)
}

func openDefaultBrowserSettings() {
	if err := openDefaultBrowserSettingsErr(); err != nil {
		fmt.Fprintf(os.Stderr, "warning: could not open Default Apps settings: %v\n", err)
	}
}

func removeShortcuts() {
	smDir := filepath.Join(os.Getenv("APPDATA"), "Microsoft", "Windows", "Start Menu", "Programs", appName)
	desktop := filepath.Join(os.Getenv("USERPROFILE"), "Desktop")
	_ = os.Remove(filepath.Join(desktop, appName+".lnk"))
	_ = os.Remove(filepath.Join(smDir, appName+".lnk"))
	_ = os.Remove(filepath.Join(smDir, "Uninstall "+appName+".lnk"))
	_ = os.Remove(smDir)
}

// winRegBackend is regBackend on one registry root: HKCU for the per-user
// layout, HKLM (64-bit view, as this is a 64-bit process) for the machine one.
type winRegBackend struct {
	root      uintptr
	shortcuts func()
}

var userRegBackend = winRegBackend{root: hkeyCurrentUser, shortcuts: removeShortcuts}

func (b winRegBackend) readSZ(subkey, name string) (string, bool) {
	return regReadSZ(b.root, subkey, name)
}

func (b winRegBackend) writeSZ(subkey, name, val string) error {
	return regWriteSZ(b.root, subkey, name, val)
}

func (b winRegBackend) readDWORD(subkey, name string) (uint32, bool) {
	return regReadDWORD(b.root, subkey, name)
}

func (b winRegBackend) writeDWORD(subkey, name string, val uint32) error {
	return regWriteDWORD(b.root, subkey, name, val)
}

func (b winRegBackend) deleteValue(subkey, name string) error {
	return regDeleteValueAllowMissing(b.root, subkey, name)
}

func (b winRegBackend) deleteTree(subkey string) error {
	return regDeleteTreeAllowMissing(b.root, subkey)
}

func (winRegBackend) notifyShell() {
	procSHChangeNotify.Call(shcneAssocChg, 0, 0, 0)
}

func (b winRegBackend) removeShortcuts() {
	b.shortcuts()
}

func registerWindowsShellIntegration(instDir, version string, desktopShortcut bool) error {
	return applyShellIntegration(userRegBackend, instDir, version, "--uninstall", calcDirSizeKB(instDir), desktopShortcut, createShortcuts)
}

func unregisterWindowsShellIntegration(instDir string) error {
	return removeShellRegistration(userRegBackend, instDir)
}

func launchInstalledZan(instDir string) {
	launcher := filepath.Join(instDir, "ZanLauncher.exe")
	if !fileExists(launcher) {
		return
	}
	cmd := exec.Command(launcher)
	cmd.Dir = instDir
	_ = cmd.Start()
}

// scheduleSelfDelete removes Uninstall.exe and the now-empty instDir using an
// encoded PowerShell script (zero cmd.exe metacharacter injection) plus a
// MoveFileExW reboot fallback if needed.
func scheduleSelfDelete(exePath, instDir string) {
	exePtr, _ := syscall.UTF16PtrFromString(exePath)
	_, _, _ = procMoveFileExW.Call(uintptr(unsafe.Pointer(exePtr)), 0, movefileDelayReboot)

	// Retried for a while: an unelevated parent that started this copy through
	// UAC can still hold the image or the directory for a moment after we exit.
	ps := fmt.Sprintf(`for ($i = 0; $i -lt 40; $i++) {
  Start-Sleep -Milliseconds 500
  Remove-Item -LiteralPath %s -Force -ErrorAction SilentlyContinue
  if (Test-Path -LiteralPath %s) {
    $items = @(Get-ChildItem -LiteralPath %s -Force -ErrorAction SilentlyContinue)
    if ($items.Count -eq 0) {
      Remove-Item -LiteralPath %s -Force -ErrorAction SilentlyContinue
    }
  }
  $kept = (Test-Path -LiteralPath %s) -and @(Get-ChildItem -LiteralPath %s -Force -ErrorAction SilentlyContinue).Count -gt 0
  if (-not (Test-Path -LiteralPath %s) -and ($kept -or -not (Test-Path -LiteralPath %s))) { break }
}`,
		psQuote(exePath), psQuote(instDir), psQuote(instDir), psQuote(instDir),
		psQuote(instDir), psQuote(instDir), psQuote(exePath), psQuote(instDir),
	)
	cmd := exec.Command("powershell.exe", "-NoProfile", "-WindowStyle", "Hidden", "-EncodedCommand", encodePowerShellUTF16(ps))
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: createNoWindow}
	_ = cmd.Start()
}

func calcDirSizeKB(dir string) uint32 {
	var total int64
	_ = filepath.Walk(dir, func(_ string, info os.FileInfo, err error) error {
		if err == nil && !info.IsDir() {
			total += info.Size()
		}
		return nil
	})
	kb := total / 1024
	if kb < 0 {
		return 0
	}
	return uint32(kb)
}

func psQuote(s string) string {
	return "'" + strings.ReplaceAll(s, "'", "''") + "'"
}

func fileExists(p string) bool {
	_, err := os.Stat(p)
	return err == nil
}

func regWriteSZ(root uintptr, subkey, name, val string) error {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	r1, _, _ := procRegCreateKeyExW.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, 0, 0, keyWrite, 0, uintptr(unsafe.Pointer(&hKey)), 0)
	if r1 != 0 {
		return fmt.Errorf("RegCreateKeyExW %s: %d", subkey, r1)
	}
	defer procRegCloseKey.Call(hKey)
	var namePtr *uint16
	if name != "" {
		namePtr, _ = syscall.UTF16PtrFromString(name)
	}
	u16, _ := syscall.UTF16FromString(val)
	r2, _, _ := procRegSetValueExW.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, regSZ, uintptr(unsafe.Pointer(&u16[0])), uintptr(len(u16)*2))
	if r2 != 0 {
		return fmt.Errorf("RegSetValueExW %s\\%s: %d", subkey, name, r2)
	}
	return nil
}

func regWriteDWORD(root uintptr, subkey, name string, val uint32) error {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	r1, _, _ := procRegCreateKeyExW.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, 0, 0, keyWrite, 0, uintptr(unsafe.Pointer(&hKey)), 0)
	if r1 != 0 {
		return fmt.Errorf("RegCreateKeyExW %s: %d", subkey, r1)
	}
	defer procRegCloseKey.Call(hKey)
	namePtr, _ := syscall.UTF16PtrFromString(name)
	r2, _, _ := procRegSetValueExW.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, regDWORD, uintptr(unsafe.Pointer(&val)), 4)
	if r2 != 0 {
		return fmt.Errorf("RegSetValueExW %s\\%s: %d", subkey, name, r2)
	}
	return nil
}

func regReadSZ(root uintptr, subkey, name string) (string, bool) {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	r1, _, _ := procRegOpenKeyExW.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, keyRead, uintptr(unsafe.Pointer(&hKey)))
	if r1 != 0 {
		return "", false
	}
	defer procRegCloseKey.Call(hKey)
	var namePtr *uint16
	if name != "" {
		namePtr, _ = syscall.UTF16PtrFromString(name)
	}
	var typ, size uint32
	r2, _, _ := procRegQueryValueW.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, uintptr(unsafe.Pointer(&typ)), 0, uintptr(unsafe.Pointer(&size)))
	if r2 != 0 || size < 2 {
		return "", false
	}
	buf := make([]uint16, size/2+1)
	r3, _, _ := procRegQueryValueW.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, uintptr(unsafe.Pointer(&typ)), uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&size)))
	if r3 != 0 {
		return "", false
	}
	return syscall.UTF16ToString(buf), true
}

func regReadDWORD(root uintptr, subkey, name string) (uint32, bool) {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	r1, _, _ := procRegOpenKeyExW.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, keyRead, uintptr(unsafe.Pointer(&hKey)))
	if r1 != 0 {
		return 0, false
	}
	defer procRegCloseKey.Call(hKey)
	var namePtr *uint16
	if name != "" {
		namePtr, _ = syscall.UTF16PtrFromString(name)
	}
	var typ uint32
	var val uint32
	size := uint32(4)
	r2, _, _ := procRegQueryValueW.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, uintptr(unsafe.Pointer(&typ)), uintptr(unsafe.Pointer(&val)), uintptr(unsafe.Pointer(&size)))
	if r2 != 0 || typ != regDWORD || size != 4 {
		return 0, false
	}
	return val, true
}

func regDeleteTreeAllowMissing(root uintptr, subkey string) error {
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	r1, _, _ := procRegDeleteTreeW.Call(root, uintptr(unsafe.Pointer(skPtr)))
	if r1 != 0 && r1 != errFileNotFoundWin32 {
		return fmt.Errorf("RegDeleteTreeW %s: %d", subkey, r1)
	}
	return nil
}

func regDeleteValueAllowMissing(root uintptr, subkey, name string) error {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	r1, _, _ := procRegOpenKeyExW.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, keyWrite, uintptr(unsafe.Pointer(&hKey)))
	if r1 == errFileNotFoundWin32 {
		return nil
	}
	if r1 != 0 {
		return fmt.Errorf("RegOpenKeyExW %s: %d", subkey, r1)
	}
	defer procRegCloseKey.Call(hKey)
	var namePtr *uint16
	if name != "" {
		namePtr, _ = syscall.UTF16PtrFromString(name)
	}
	r2, _, _ := procRegDeleteValW.Call(hKey, uintptr(unsafe.Pointer(namePtr)))
	if r2 != 0 && r2 != errFileNotFoundWin32 {
		return fmt.Errorf("RegDeleteValueW %s\\%s: %d", subkey, name, r2)
	}
	return nil
}
