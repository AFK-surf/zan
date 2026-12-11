//go:build windows

package platform

import (
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"syscall"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/installer"
)

var (
	folderIDProfileWin         = winGUID{0x5E6C858F, 0x0E22, 0x4760, [8]byte{0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73}}
	folderIDLocalAppDataWin    = winGUID{0xF1B32785, 0x6FBA, 0x4FCF, [8]byte{0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}}
	folderIDDesktopWin         = winGUID{0xB4BFCC3A, 0xDB2C, 0x424C, [8]byte{0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}}
	folderIDProgramsWin        = winGUID{0xA77F5D77, 0x2E2B, 0x44C3, [8]byte{0xA6, 0xA2, 0xAB, 0xA6, 0x01, 0x05, 0x4A, 0x51}}
	clsidShellLinkWin          = winGUID{0x00021401, 0x0000, 0x0000, [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}
	iidIShellLinkWWin          = winGUID{0x000214F9, 0x0000, 0x0000, [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}
	iidIPersistFileWin         = winGUID{0x0000010B, 0x0000, 0x0000, [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}}
	procRegDeleteValueWLegacy  = modAdvapi32Machine.NewProc("RegDeleteValueW")
	procRegDeleteTreeWLegacy   = modAdvapi32Machine.NewProc("RegDeleteTreeW")
	procSHChangeNotifyLegacy   = modShell32Machine.NewProc("SHChangeNotify")
	procCoInitializeExLegacy   = modOle32Machine.NewProc("CoInitializeEx")
	procCoUninitializeLegacy   = modOle32Machine.NewProc("CoUninitialize")
	procCoCreateInstanceLegacy = modOle32Machine.NewProc("CoCreateInstance")
	errCOMReadShortcut         = errors.New("com read shortcut failed")
)

func isReparsePath(path string) bool {
	p, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return false
	}
	attrs, err := syscall.GetFileAttributes(p)
	return err == nil && attrs&winFileAttrReparse != 0
}
func knownOrEmpty(id *winGUID) string { p, _ := knownFolderPath(id); return p }
func callRegDelete(proc *syscall.LazyProc, a1, a2 uintptr) error {
	if r1, _, _ := proc.Call(a1, a2); r1 != 0 && r1 != 2 {
		return syscall.Errno(r1)
	}
	return nil
}

// CleanupLegacyPerUserInstall cleans legacy per-user Zan leftovers for the current
// standard user when launched from a confirmed PF64 machine install (never elevated).
func CleanupLegacyPerUserInstall(machineInstallRoot, userDataDir string) {
	if IsCurrentProcessAdmin() {
		return
	}
	pf64, err := KnownProgramFilesX64()
	if err != nil || !samePathFold(machineInstallRoot, filepath.Join(pf64, legacyAppName)) ||
		isReparsePath(machineInstallRoot) || !hasMachineMarkerFile(filepath.Join(machineInstallRoot, installer.MarkerFile)) {
		return
	}
	localAppData := knownOrEmpty(&folderIDLocalAppDataWin)
	if localAppData == "" {
		return
	}
	cleanupLegacyPerUserWithBackend(legacyCleanupPaths{
		ProfileDir: knownOrEmpty(&folderIDProfileWin), LocalAppData: localAppData,
		LegacyDir: filepath.Join(localAppData, "Programs", legacyAppName), DesktopDir: knownOrEmpty(&folderIDDesktopWin),
		ProgramsDir: knownOrEmpty(&folderIDProgramsWin), UserDataDir: userDataDir, MachineInstallRoot: machineInstallRoot,
	}, &winLegacyCleanupBackend{})
}

type winLegacyCleanupBackend struct{}

func (*winLegacyCleanupBackend) readHKCUSZ(subkey, name string) (string, bool) {
	skPtr, err := syscall.UTF16PtrFromString(subkey)
	var hKey syscall.Handle
	if err != nil || syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, skPtr, 0, syscall.KEY_READ, &hKey) != nil {
		return "", false
	}
	defer syscall.RegCloseKey(hKey)
	var namePtr *uint16
	if name != "" {
		if namePtr, err = syscall.UTF16PtrFromString(name); err != nil {
			return "", false
		}
	}
	var typ, size uint32
	if syscall.RegQueryValueEx(hKey, namePtr, nil, &typ, nil, &size) != nil || (typ != syscall.REG_SZ && typ != syscall.REG_EXPAND_SZ) || size == 0 || size > 65536 {
		return "", false
	}
	buf := make([]uint16, (size+1)/2)
	if syscall.RegQueryValueEx(hKey, namePtr, nil, &typ, (*byte)(unsafe.Pointer(&buf[0])), &size) != nil {
		return "", false
	}
	return syscall.UTF16ToString(buf), true
}

func (*winLegacyCleanupBackend) deleteHKCUValue(subkey, name string) error {
	skPtr, e1 := syscall.UTF16PtrFromString(subkey)
	namePtr, e2 := syscall.UTF16PtrFromString(name)
	var hKey syscall.Handle
	if e1 != nil || e2 != nil || syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, skPtr, 0, syscall.KEY_SET_VALUE, &hKey) != nil {
		return nil
	}
	defer syscall.RegCloseKey(hKey)
	return callRegDelete(procRegDeleteValueWLegacy, uintptr(hKey), uintptr(unsafe.Pointer(namePtr)))
}
func (*winLegacyCleanupBackend) deleteHKCUTree(subkey string) error {
	skPtr, err := syscall.UTF16PtrFromString(subkey)
	if err != nil {
		return err
	}
	return callRegDelete(procRegDeleteTreeWLegacy, uintptr(syscall.HKEY_CURRENT_USER), uintptr(unsafe.Pointer(skPtr)))
}
func (*winLegacyCleanupBackend) appDirInUse(dir string) bool { return isWindowsAppDirInUse(dir) }
func (*winLegacyCleanupBackend) exeInUse(path string) bool {
	if fi, err := os.Lstat(path); err != nil || isReparsePath(path) || fi.IsDir() || fi.Mode()&os.ModeSymlink != 0 {
		return false
	}
	f, err := os.OpenFile(path, os.O_RDWR, 0)
	if err != nil {
		return true
	}
	_ = f.Close()
	return false
}
func (*winLegacyCleanupBackend) notifyShell() { procSHChangeNotifyLegacy.Call(0x08000000, 0, 0, 0) }

type comShellLink struct {
	vtbl *struct{ QueryInterface, AddRef, Release, GetPath uintptr }
}
type comPersistFile struct {
	vtbl *struct{ QueryInterface, AddRef, Release, GetClassID, IsDirty, Load uintptr }
}

func (*winLegacyCleanupBackend) readShortcutTarget(lnkPath string) (string, error) {
	var target string
	outErr := errCOMReadShortcut
	done := make(chan struct{})
	go func() {
		defer close(done)
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()
		if r1, _, _ := procCoInitializeExLegacy.Call(0, 0x6); int32(r1) >= 0 {
			defer procCoUninitializeLegacy.Call()
		} else if int32(r1) != -2147417850 {
			return
		}
		lnkPtr, err := syscall.UTF16PtrFromString(lnkPath)
		var sl *comShellLink
		var pf *comPersistFile
		var buf [520]uint16
		if err != nil {
			return
		}
		if r1, _, _ := procCoCreateInstanceLegacy.Call(uintptr(unsafe.Pointer(&clsidShellLinkWin)), 0, 1, uintptr(unsafe.Pointer(&iidIShellLinkWWin)), uintptr(unsafe.Pointer(&sl))); int32(r1) < 0 || sl == nil {
			return
		}
		defer syscall.SyscallN(sl.vtbl.Release, uintptr(unsafe.Pointer(sl)))
		if r1, _, _ := syscall.SyscallN(sl.vtbl.QueryInterface, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(&iidIPersistFileWin)), uintptr(unsafe.Pointer(&pf))); int32(r1) < 0 || pf == nil {
			return
		}
		defer syscall.SyscallN(pf.vtbl.Release, uintptr(unsafe.Pointer(pf)))
		if r1, _, _ := syscall.SyscallN(pf.vtbl.Load, uintptr(unsafe.Pointer(pf)), uintptr(unsafe.Pointer(lnkPtr)), 0); int32(r1) < 0 {
			return
		}
		if r1, _, _ := syscall.SyscallN(sl.vtbl.GetPath, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)), 0, 0x4); int32(r1) >= 0 {
			target, outErr = syscall.UTF16ToString(buf[:]), nil
		}
	}()
	<-done
	return target, outErr
}
