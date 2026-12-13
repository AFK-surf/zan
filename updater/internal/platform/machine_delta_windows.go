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
	"unsafe"
)

const (
	winHKeyLocalMachine      = uintptr(0x80000002)
	winRegKeyRead            = 0x20019
	winRegKeyWrite           = 0x20006
	winRegSZ                 = 1
	winRegDWORD              = 4
	winCreateNoWindow        = 0x08000000
	winMachineUninstallSubky = `Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan`
)

var (
	procGetSystemDirDelta   = modKernel32Win.NewProc("GetSystemDirectoryW")
	procRegCreateKeyExDelta = modAdvapi32Machine.NewProc("RegCreateKeyExW")
	procRegOpenKeyExDelta   = modAdvapi32Machine.NewProc("RegOpenKeyExW")
	procRegSetValueExDelta  = modAdvapi32Machine.NewProc("RegSetValueExW")
	procRegQueryValueDelta  = modAdvapi32Machine.NewProc("RegQueryValueExW")
	procRegCloseKeyDelta    = modAdvapi32Machine.NewProc("RegCloseKey")
)

type winMachineDeltaHost struct{}

func (winMachineDeltaHost) inspect(path string, wantDir bool) (bool, error) {
	ok, err := InspectMachineInstallPath(path, wantDir)
	switch {
	case errors.Is(err, ErrMachinePathUnsafe):
		return ok, &MachineExitError{Code: MachineUnsafeACLExitCode, Err: err}
	case err != nil:
		return ok, &MachineExitError{Code: MachineReparseExitCode, Err: err}
	}
	return ok, nil
}

func (winMachineDeltaHost) locked(path string) bool {
	if _, err := os.Lstat(path); err != nil {
		return false
	}
	u16, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return true
	}
	h, err := syscall.CreateFile(u16, syscall.GENERIC_READ|syscall.GENERIC_WRITE, 0, nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL, 0)
	if err != nil {
		return true
	}
	_ = syscall.CloseHandle(h)
	return false
}

func system32Dir() string {
	buf := make([]uint16, syscall.MAX_PATH)
	n, _, _ := procGetSystemDirDelta.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
	if n == 0 || int(n) >= len(buf) {
		return `C:\Windows\System32`
	}
	return syscall.UTF16ToString(buf[:n])
}

func (winMachineDeltaHost) grantAppContainer(dir string) error {
	cmd := exec.Command(
		filepath.Join(system32Dir(), "icacls.exe"),
		dir,
		"/grant", "*S-1-15-2-1:(OI)(CI)(RX)",
		"/grant", "*S-1-15-2-2:(OI)(CI)(RX)",
		"/T", "/Q",
	)
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: winCreateNoWindow}
	if out, err := cmd.CombinedOutput(); err != nil {
		return fmt.Errorf("icacls AppContainer RX failed: %w: %s", err, strings.TrimSpace(string(out)))
	}
	return nil
}

func (winMachineDeltaHost) updateUninstallMeta(_, version string, estKB uint32) error {
	prevVer, hadPrevVer := regReadSZMachine(winHKeyLocalMachine, winMachineUninstallSubky, "DisplayVersion")
	if err := regWriteSZMachine(winHKeyLocalMachine, winMachineUninstallSubky, "DisplayVersion", version); err != nil {
		return err
	}
	if err := regWriteDWORDMachine(winHKeyLocalMachine, winMachineUninstallSubky, "EstimatedSize", estKB); err != nil {
		if hadPrevVer {
			_ = regWriteSZMachine(winHKeyLocalMachine, winMachineUninstallSubky, "DisplayVersion", prevVer)
		}
		return err
	}
	procSHChangeNotifyLegacy.Call(0x08000000, 0, 0, 0)
	return nil
}

func ApplyMachineDeltaWindows(req MachineDeltaRequest) error {
	return newMachineDeltaActivator(req.InstallRoot, winMachineDeltaHost{}).apply(req)
}

func regReadSZMachine(root uintptr, subkey, name string) (string, bool) {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	if r1, _, _ := procRegOpenKeyExDelta.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, winRegKeyRead, uintptr(unsafe.Pointer(&hKey))); r1 != 0 {
		return "", false
	}
	defer procRegCloseKeyDelta.Call(hKey)
	namePtr, _ := syscall.UTF16PtrFromString(name)
	var typ, size uint32
	if r2, _, _ := procRegQueryValueDelta.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, uintptr(unsafe.Pointer(&typ)), 0, uintptr(unsafe.Pointer(&size))); r2 != 0 || size < 2 {
		return "", false
	}
	buf := make([]uint16, size/2+1)
	if r3, _, _ := procRegQueryValueDelta.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, uintptr(unsafe.Pointer(&typ)), uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&size))); r3 != 0 {
		return "", false
	}
	return syscall.UTF16ToString(buf), true
}

func regWriteSZMachine(root uintptr, subkey, name, val string) error {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	if r1, _, _ := procRegCreateKeyExDelta.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, 0, 0, winRegKeyWrite, 0, uintptr(unsafe.Pointer(&hKey)), 0); r1 != 0 {
		return fmt.Errorf("RegCreateKeyExW %s: %d", subkey, r1)
	}
	defer procRegCloseKeyDelta.Call(hKey)
	namePtr, _ := syscall.UTF16PtrFromString(name)
	u16, _ := syscall.UTF16FromString(val)
	if r2, _, _ := procRegSetValueExDelta.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, winRegSZ, uintptr(unsafe.Pointer(&u16[0])), uintptr(len(u16)*2)); r2 != 0 {
		return fmt.Errorf("RegSetValueExW %s\\%s: %d", subkey, name, r2)
	}
	return nil
}

func regWriteDWORDMachine(root uintptr, subkey, name string, val uint32) error {
	var hKey uintptr
	skPtr, _ := syscall.UTF16PtrFromString(subkey)
	if r1, _, _ := procRegCreateKeyExDelta.Call(root, uintptr(unsafe.Pointer(skPtr)), 0, 0, 0, winRegKeyWrite, 0, uintptr(unsafe.Pointer(&hKey)), 0); r1 != 0 {
		return fmt.Errorf("RegCreateKeyExW %s: %d", subkey, r1)
	}
	defer procRegCloseKeyDelta.Call(hKey)
	namePtr, _ := syscall.UTF16PtrFromString(name)
	if r2, _, _ := procRegSetValueExDelta.Call(hKey, uintptr(unsafe.Pointer(namePtr)), 0, winRegDWORD, uintptr(unsafe.Pointer(&val)), 4); r2 != 0 {
		return fmt.Errorf("RegSetValueExW %s\\%s: %d", subkey, name, r2)
	}
	return nil
}
