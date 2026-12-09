//go:build windows

package main

import (
	"bufio"
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

var (
	kernel32            = syscall.NewLazyDLL("kernel32.dll")
	procGetCommandLineW = kernel32.NewProc("GetCommandLineW")
	user32              = syscall.NewLazyDLL("user32.dll")
	procMessageBoxW     = user32.NewProc("MessageBoxW")
)

const mbIconError = 0x00000010

func showErrorBox(title, body string) {
	if os.Getenv("ZAN_NO_MSGBOX") == "1" {
		return
	}
	t, _ := syscall.UTF16PtrFromString(title)
	b, _ := syscall.UTF16PtrFromString(body)
	_, _, _ = procMessageBoxW.Call(0, uintptr(unsafe.Pointer(b)), uintptr(unsafe.Pointer(t)), mbIconError)
}

func getRawCommandLine() string {
	r1, _, _ := procGetCommandLineW.Call()
	if r1 == 0 {
		return ""
	}
	return windowsUTF16PtrToString((*uint16)(unsafe.Pointer(r1)))
}

func windowsUTF16PtrToString(p *uint16) string {
	if p == nil {
		return ""
	}
	var out []uint16
	for cur := uintptr(unsafe.Pointer(p)); ; cur += 2 {
		v := *(*uint16)(unsafe.Pointer(cur))
		if v == 0 {
			break
		}
		out = append(out, v)
	}
	return syscall.UTF16ToString(out)
}

func emitPipe(format string, args ...any) {
	fmt.Printf(format+"\n", args...)
	_ = os.Stdout.Sync()
}

func defaultApplyLockPath() string {
	local := os.Getenv("LOCALAPPDATA")
	if local == "" {
		home, _ := os.UserHomeDir()
		local = filepath.Join(home, "AppData", "Local")
	}
	return state.NewPaths(filepath.Join(local, "Zan", "User Data")).ApplyLockFile
}

func runInstall(exePath string, opts setupOptions, pipeMode bool) error {
	tr, err := installer.ReadTrailer(exePath)
	if err != nil {
		return fmt.Errorf("read installer payload: %w", err)
	}

	instDir := opts.InstallDir
	if instDir == "" {
		instDir = defaultInstallDir()
	}
	instDir = filepath.Clean(instDir)

	if pipeMode {
		emitPipe("PROGRESS\t5\tPreparing installation\tValidating %s", instDir)
	}
	if err := installer.ValidateInstallDir(instDir); err != nil {
		return err
	}

	sharedLockPath := defaultApplyLockPath()
	cancelCh := make(chan struct{})
	if pipeMode {
		go func() {
			sc := bufio.NewScanner(os.Stdin)
			for sc.Scan() {
				if strings.TrimSpace(sc.Text()) == "CANCEL" {
					close(cancelCh)
					return
				}
			}
		}()
	}

	hooks := &installer.InstallHooks{
		DesktopShortcut: !opts.NoDesktop,
		LockPath:        sharedLockPath,
		CancelCh:        cancelCh,
		PreActivate: func(stageDir string) error {
			if pipeMode {
				emitPipe("PROGRESS\t84\tConfiguring Windows sandbox\tApplying AppContainer RX permissions")
			}
			return grantAppContainerACL(stageDir)
		},
		PostActivate: func(dir, _ string) error {
			if pipeMode {
				emitPipe("PROGRESS\t94\tRegistering Windows integration\tShortcuts & HKCU registration")
			}
			return registerWindowsShellIntegration(dir, tr.Version, !opts.NoDesktop)
		},
	}

	// Single monotonic 10..88% progress mapping (no double scaling).
	_, err = installer.WriteVersionedInstall(exePath, tr, instDir, func(stage string, pct int) {
		if pipeMode {
			emitPipe("PROGRESS\t%d\tUnpacking Zan engine\t%s", pct, stage)
		}
	}, hooks)
	if err != nil {
		return err
	}

	// Clean up pre-versioned flat NSIS layout and any stale temp self-delete helpers
	// ONLY AFTER new versioned install succeeded.
	cleanupLegacyFlatInstall(instDir)
	sweepStaleSelfDeleteHelpers()

	var defaultBrowserWarn string
	if opts.DefaultBrowser && !opts.Silent {
		if err := openDefaultBrowserSettingsErr(); err != nil {
			defaultBrowserWarn = fmt.Sprintf("Installed Zan, but could not open Windows Default Apps settings: %v", err)
		}
	}

	if pipeMode {
		if defaultBrowserWarn != "" {
			emitPipe("PROGRESS\t100\tInstalled (could not open Default Apps)\t%s", strings.ReplaceAll(defaultBrowserWarn, "\n", " "))
		} else {
			emitPipe("PROGRESS\t100\tFinishing up\tInstallation complete")
		}
		emitPipe("DONE\t%s", instDir)
		return nil
	}
	if defaultBrowserWarn != "" {
		fmt.Fprintf(os.Stderr, "%s\n", defaultBrowserWarn)
		showErrorBox("Zan Setup Warning", defaultBrowserWarn)
	}
	if !opts.Silent && !opts.NoLaunch {
		launchInstalledZan(instDir)
	}
	return nil
}

func runUninstall(exePath string, opts setupOptions) error {
	instDir := opts.UninstDir
	if instDir == "" {
		instDir = filepath.Dir(exePath)
	}
	if absExe, err := filepath.Abs(exePath); err == nil {
		exePath = absExe
	}
	if absDir, err := filepath.Abs(instDir); err == nil {
		instDir = absDir
	}
	instDir = filepath.Clean(instDir)
	// Never hold an open CWD handle on instDir while deleting it.
	_ = os.Chdir(os.TempDir())

	sharedLockPath := defaultApplyLockPath()

	if !isInstalledUninstaller(exePath, instDir) {
		// External uninstaller binary (e.g. Zan-Setup.exe _?=...): remove owned files,
		// unregister HKCU, remove instDir\Uninstall.exe while `.zan-installed` is
		// still held for retry safety, then remove instDir only if empty.
		if err := installer.CleanupOwnedFilesWithHook(instDir, sharedLockPath, func() error {
			if err := unregisterWindowsShellIntegration(instDir); err != nil {
				return err
			}
			uninstPath := filepath.Join(instDir, "Uninstall.exe")
			if err := os.Remove(uninstPath); err != nil && !errors.Is(err, os.ErrNotExist) {
				return fmt.Errorf("remove %s: %w", uninstPath, err)
			}
			return nil
		}); err != nil {
			return err
		}
		_ = removeEmptyDirOnly(instDir)
		sweepStaleSelfDeleteHelpers()
		return nil
	}

	// Running as <instDir>\Uninstall.exe: keep `.zan-installed` intact while handing
	// off Uninstall.exe removal to an exclusive temp helper. If handoff fails,
	// `.zan-installed` stays on disk so uninstall reports an error and can be retried.
	return installer.CleanupOwnedFilesKeepMarker(instDir, sharedLockPath, func() error {
		if err := unregisterWindowsShellIntegration(instDir); err != nil {
			return err
		}
		return handoffSelfDelete(exePath, instDir)
	})
}

// launchEmbeddedUI extracts the SHA-256 verified Pion + Invar native GPU UI
// from this single-file SFX into a private temp directory and runs it.
func launchEmbeddedUI(exePath string, tr installer.Trailer, opts setupOptions, defaultDir string) error {
	uiExe, tmpDir, err := installer.ExtractEmbeddedUI(exePath, tr)
	if err != nil {
		return err
	}
	defer os.RemoveAll(tmpDir)

	desktopVal := "1"
	if opts.NoDesktop {
		desktopVal = "0"
	}
	defaultBrowserVal := "0"
	if opts.DefaultBrowser {
		defaultBrowserVal = "1"
	}

	cmd := exec.Command(uiExe)
	cmd.Env = append(
		os.Environ(),
		"ZAN_INSTALL_ENGINE="+exePath,
		"ZAN_INSTALL_VERSION="+tr.Version,
		"ZAN_INSTALL_DIR="+defaultDir,
		"ZAN_INSTALL_DESKTOP="+desktopVal,
		"ZAN_INSTALL_DEFAULT_BROWSER="+defaultBrowserVal,
	)
	return cmd.Run()
}

func main() {
	exePath, err := os.Executable()
	if err != nil {
		os.Exit(1)
	}
	opts := parseSetupArgs(os.Args[1:], getRawCommandLine())

	if opts.CleanupSelf {
		if err := runSelfDeleteCleanup(opts.ParentPID, opts.CleanupTarget, opts.CleanupDir, opts.CleanupToken); err != nil {
			fmt.Fprintf(os.Stderr, "self-delete cleanup failed: %v\n", err)
			os.Exit(1)
		}
		return
	}

	// If invoked as Uninstall.exe without explicit flags, default to uninstall.
	if !opts.Uninstall && !opts.InstallPipe && strings.EqualFold(filepath.Base(exePath), "Uninstall.exe") {
		opts.Uninstall = true
	}

	if opts.Uninstall {
		if err := runUninstall(exePath, opts); err != nil {
			fmt.Fprintf(os.Stderr, "uninstall failed: %v\n", err)
			if !opts.Silent {
				showErrorBox("Zan Uninstall Error", err.Error())
			}
			os.Exit(1)
		}
		return
	}

	if opts.InstallPipe {
		if err := runInstall(exePath, opts, true); err != nil {
			emitPipe("ERROR\t%s", strings.ReplaceAll(err.Error(), "\n", " "))
			os.Exit(1)
		}
		return
	}

	// Interactive launch MUST run the embedded native GPU UI — NEVER silently
	// install behind the user's back when UI extraction or launch fails.
	if !opts.Silent {
		tr, err := installer.ReadTrailer(exePath)
		if err != nil {
			msg := fmt.Sprintf("This Zan Setup binary is incomplete or corrupted: %v", err)
			fmt.Fprintf(os.Stderr, "%s\n", msg)
			showErrorBox("Zan Setup Error", msg)
			os.Exit(1)
		}
		dest := opts.InstallDir
		if dest == "" {
			dest = defaultInstallDir()
		}
		if err := launchEmbeddedUI(exePath, tr, opts, dest); err != nil {
			msg := fmt.Sprintf("Could not start Zan Setup interface: %v\n\nFor unattended installs, run with /S.", err)
			fmt.Fprintf(os.Stderr, "%s\n", msg)
			showErrorBox("Zan Setup Error", msg)
			os.Exit(1)
		}
		return
	}

	if err := runInstall(exePath, opts, false); err != nil {
		fmt.Fprintf(os.Stderr, "install failed: %v\n", err)
		os.Exit(1)
	}
}
