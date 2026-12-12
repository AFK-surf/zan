//go:build windows

package main

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/platform"
)

const (
	hkeyLocalMachine          = uintptr(0x80000002)
	loadLibrarySearchSystem32 = 0x00000800
	errorAlreadyExists        = 183
	machineInstallerMutexName = `Global\ZanMachineInstallerLock`
	elevatedFlag              = "--zan-elevated"
	genericReadWrite          = 0xC0000000
	fileAttributeNormal       = 0x80
)

var (
	procSetDefaultDllDirectories = kernel32.NewProc("SetDefaultDllDirectories")
	procCreateMutexW             = kernel32.NewProc("CreateMutexW")
	procGetSystemDirectoryW      = kernel32.NewProc("GetSystemDirectoryW")
)

var machineRegBackend = winRegBackend{root: hkeyLocalMachine, shortcuts: removeMachineShortcuts}

type winMachineHost struct{}

func (winMachineHost) inspect(path string, wantDir bool) (bool, error) {
	ok, err := platform.InspectMachineInstallPath(path, wantDir)
	switch {
	case errors.Is(err, platform.ErrMachinePathUnsafe):
		return ok, &exitError{code: rcUnsafeACL, err: err}
	case err != nil:
		return ok, &exitError{code: rcReparse, err: err}
	}
	return ok, nil
}

func (winMachineHost) locked(path string) bool {
	if _, err := os.Lstat(path); err != nil {
		return false
	}
	u16, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return true
	}
	h, err := syscall.CreateFile(u16, genericReadWrite, 0, nil, syscall.OPEN_EXISTING, fileAttributeNormal, 0)
	if err != nil {
		return true
	}
	_ = syscall.CloseHandle(h)
	return false
}

func (winMachineHost) grantAppContainer(dir string) error { return grantAppContainerACL(dir) }

func (winMachineHost) register(root, version string, desktop bool) error {
	estKB := calcDirSizeKB(filepath.Join(root, machineAppDir))
	return applyShellIntegration(machineRegBackend, root, version, "", estKB, desktop, createMachineShortcuts)
}

func (winMachineHost) unregister(root string) error {
	removeMachineShortcuts()
	return removeShellRegistration(machineRegBackend, root)
}

func machineShortcutDirs() (startMenu, desktop string, err error) {
	programs, err := platform.KnownCommonPrograms()
	if err != nil {
		return "", "", err
	}
	desktop, err = platform.KnownPublicDesktop()
	if err != nil {
		return "", "", err
	}
	return filepath.Join(programs, appName), desktop, nil
}

func createMachineShortcuts(instDir string, createDesktop bool) error {
	smDir, desktop, err := machineShortcutDirs()
	if err != nil {
		return err
	}
	return createShortcutsAt(instDir, smDir, desktop, createDesktop)
}

func removeMachineShortcuts() {
	smDir, desktop, err := machineShortcutDirs()
	if err != nil {
		return
	}
	_ = os.Remove(filepath.Join(desktop, appName+".lnk"))
	_ = os.Remove(filepath.Join(smDir, appName+".lnk"))
	_ = os.Remove(filepath.Join(smDir, "Uninstall "+appName+".lnk"))
	_ = os.Remove(smDir)
}

func systemDir() string {
	buf := make([]uint16, syscall.MAX_PATH)
	n, _, _ := procGetSystemDirectoryW.Call(uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
	if n == 0 || int(n) >= len(buf) {
		return `C:\Windows\System32`
	}
	return syscall.UTF16ToString(buf[:n])
}

// runMachine is the machine-scope entry point; it returns the process exit code.
func runMachine(exePath string, opts setupOptions) int {
	report := func(err error) int {
		code := exitCodeOf(err)
		msg := strings.ReplaceAll(err.Error(), "\n", " ")
		switch {
		case opts.InstallPipe:
			emitPipe("ERROR\t%s", msg)
		case opts.Silent:
			fmt.Fprintf(os.Stderr, "%s\n", msg)
		default:
			fmt.Fprintf(os.Stderr, "%s\n", msg)
			showErrorBox("Zan Setup", err.Error())
		}
		return code
	}
	if r, _, _ := procSetDefaultDllDirectories.Call(loadLibrarySearchSystem32); r == 0 {
		return report(failf(rcHardenFailed, "failed to harden DLL search order"))
	}
	pf, err := platform.KnownProgramFilesX64()
	if err != nil {
		return report(fmt.Errorf("locate 64-bit Program Files: %w", err))
	}
	m := newMachineLayout(pf, winMachineHost{})

	dir := opts.InstallDir
	if opts.Uninstall {
		dir = opts.UninstDir
		if dir == "" {
			dir = filepath.Dir(exePath)
		}
	}
	if err := m.checkFixedDir(dir); err != nil {
		return report(err)
	}

	if !platform.IsCurrentProcessAdmin() {
		if opts.Elevated {
			return report(failf(rcNotAdmin, "administrator privileges are required for Zan setup"))
		}
		code, err := platform.RunElevated(exePath, strings.TrimSpace(elevatedFlag+" "+commandLineTail(getRawCommandLine())), systemDir())
		if err != nil {
			return report(failf(rcNotAdmin, "administrator privileges are required for Zan setup: %v", err))
		}
		return code
	}

	// Serialized with zan-installer.nsi, which takes the same mutex. Held until exit.
	lockMachine := func() error {
		name, _ := syscall.UTF16PtrFromString(machineInstallerMutexName)
		h, _, callErr := procCreateMutexW.Call(0, 1, uintptr(unsafe.Pointer(name)))
		if h == 0 || callErr == syscall.Errno(errorAlreadyExists) {
			return failf(rcInstallerBusy, "another Zan installation or uninstallation is already in progress")
		}
		return nil
	}
	_ = os.Chdir(systemDir())

	if opts.Uninstall {
		if err := lockMachine(); err != nil {
			return report(err)
		}
		if err := m.uninstall(); err != nil {
			return report(err)
		}
		uninst := m.path(installer.UninstallerName)
		if strings.EqualFold(filepath.Clean(exePath), uninst) {
			scheduleSelfDelete(exePath, m.root)
		} else {
			_ = os.Remove(uninst)
			_ = os.Remove(m.root)
		}
		return 0
	}

	tr, err := installer.ReadTrailer(exePath)
	if err != nil {
		return report(fmt.Errorf("this Zan Setup binary is incomplete or corrupted: %w", err))
	}
	if !opts.Silent && !opts.InstallPipe {
		if err := launchEmbeddedUI(exePath, tr, opts, m.root); err != nil {
			return report(fmt.Errorf("could not start Zan Setup interface: %w", err))
		}
		return 0
	}

	// The interface runs this binary again with --install-pipe, which takes the lock.
	if err := lockMachine(); err != nil {
		return report(err)
	}
	o := machineInstallOptions{silent: opts.Silent && !opts.InstallPipe, desktop: !opts.NoDesktop}
	if opts.InstallPipe {
		o.cancel = watchPipeCancel()
		o.progress = func(pct int, stage, detail string) {
			emitPipe("PROGRESS\t%d\t%s\t%s", pct, stage, detail)
		}
	}
	if err := m.install(exePath, tr, o); err != nil {
		return report(err)
	}
	if opts.DefaultBrowser && !opts.Silent {
		openDefaultBrowserSettings()
	}
	if opts.InstallPipe {
		emitPipe("PROGRESS\t100\tFinishing up\tInstallation complete")
		emitPipe("DONE\t%s", m.root)
	}
	return 0
}
