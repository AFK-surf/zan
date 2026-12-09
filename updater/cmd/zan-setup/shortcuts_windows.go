//go:build windows

package main

import (
	"crypto/rand"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

type winGUID struct {
	Data1 uint32
	Data2 uint16
	Data3 uint16
	Data4 [8]byte
}

const (
	coinitApartmentThreaded = 0x2
	coinitDisableOLE1DDE    = 0x4
	clsctxInprocServer      = 0x1
	rpcEChangedMode         = int32(-2147417850) // 0x80010106
	swShowNormal            = 1
	synchronizeAccess       = 0x00100000
	errDirNotEmptyWin32     = 145
)

var (
	// CLSID_ShellLink {00021401-0000-0000-C000-000000000046}
	clsidShellLink = winGUID{
		Data1: 0x00021401,
		Data2: 0x0000,
		Data3: 0x0000,
		Data4: [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46},
	}
	// IID_IShellLinkW {000214F9-0000-0000-C000-000000000046}
	iidIShellLinkW = winGUID{
		Data1: 0x000214F9,
		Data2: 0x0000,
		Data3: 0x0000,
		Data4: [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46},
	}
	// IID_IPersistFile {0000010B-0000-0000-C000-000000000046}
	iidIPersistFile = winGUID{
		Data1: 0x0000010B,
		Data2: 0x0000,
		Data3: 0x0000,
		Data4: [8]byte{0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46},
	}

	ole32                = syscall.NewLazyDLL("ole32.dll")
	procCoInitializeEx   = ole32.NewProc("CoInitializeEx")
	procCoUninitialize   = ole32.NewProc("CoUninitialize")
	procCoCreateInstance = ole32.NewProc("CoCreateInstance")

	procShellExecuteW = shell32.NewProc("ShellExecuteW")

	procOpenProcess         = kernel32.NewProc("OpenProcess")
	procWaitForSingleObject = kernel32.NewProc("WaitForSingleObject")
	procCloseHandle         = kernel32.NewProc("CloseHandle")
	procRemoveDirectoryW    = kernel32.NewProc("RemoveDirectoryW")
)

type iShellLinkWVtbl struct {
	QueryInterface      uintptr // 0
	AddRef              uintptr // 1
	Release             uintptr // 2
	GetPath             uintptr // 3
	GetIDList           uintptr // 4
	SetIDList           uintptr // 5
	GetDescription      uintptr // 6
	SetDescription      uintptr // 7
	GetWorkingDirectory uintptr // 8
	SetWorkingDirectory uintptr // 9
	GetArguments        uintptr // 10
	SetArguments        uintptr // 11
	GetHotkey           uintptr // 12
	SetHotkey           uintptr // 13
	GetShowCmd          uintptr // 14
	SetShowCmd          uintptr // 15
	GetIconLocation     uintptr // 16
	SetIconLocation     uintptr // 17
	SetRelativePath     uintptr // 18
	Resolve             uintptr // 19
	SetPath             uintptr // 20
}

type iShellLinkW struct {
	vtbl *iShellLinkWVtbl
}

type iPersistFileVtbl struct {
	QueryInterface uintptr // 0
	AddRef         uintptr // 1
	Release        uintptr // 2
	GetClassID     uintptr // 3
	IsDirty        uintptr // 4
	Load           uintptr // 5
	Save           uintptr // 6
	SaveCompleted  uintptr // 7
	GetCurFile     uintptr // 8
}

type iPersistFile struct {
	vtbl *iPersistFileVtbl
}

func hrFailed(r1 uintptr) bool {
	return int32(r1) < 0
}

func formatHR(op string, r1 uintptr) error {
	return fmt.Errorf("%s failed: HRESULT 0x%08x", op, uint32(r1))
}

// runWithCOMOnCurrentThread initializes STA COM on the caller's OS thread
// (which must already be locked via runtime.LockOSThread). If COM is already
// initialized in MTA mode (RPC_E_CHANGED_MODE), fn runs without calling
// CoUninitialize so foreign apartment state is preserved.
func runWithCOMOnCurrentThread(fn func() error) error {
	r1, _, _ := procCoInitializeEx.Call(0, coinitApartmentThreaded|coinitDisableOLE1DDE)
	hr := int32(r1)
	switch {
	case hr >= 0:
		defer procCoUninitialize.Call()
	case hr == rpcEChangedMode:
		// Already initialized in MTA on this OS thread; CLSID_ShellLink
		// marshals via host STA, and we must not uninitialize foreign COM.
	default:
		return formatHR("CoInitializeEx", r1)
	}
	return fn()
}

// withCOMApartment executes fn on a dedicated OS-locked thread with STA COM
// initialized.
func withCOMApartment(fn func() error) error {
	done := make(chan error, 1)
	go func() {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()
		done <- runWithCOMOnCurrentThread(fn)
	}()
	return <-done
}

func (sl *iShellLinkW) release() {
	if sl != nil && sl.vtbl != nil {
		_, _, _ = syscall.SyscallN(sl.vtbl.Release, uintptr(unsafe.Pointer(sl)))
	}
}

func (pf *iPersistFile) release() {
	if pf != nil && pf.vtbl != nil {
		_, _, _ = syscall.SyscallN(pf.vtbl.Release, uintptr(unsafe.Pointer(pf)))
	}
}

func (sl *iShellLinkW) setPath(target string) error {
	ptr, err := syscall.UTF16PtrFromString(target)
	if err != nil {
		return fmt.Errorf("shortcut target %q: %w", target, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetPath, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetPath", r1)
	}
	return nil
}

func (sl *iShellLinkW) setWorkingDirectory(dir string) error {
	ptr, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return fmt.Errorf("shortcut working dir %q: %w", dir, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetWorkingDirectory, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetWorkingDirectory", r1)
	}
	return nil
}

func (sl *iShellLinkW) setArguments(args string) error {
	ptr, err := syscall.UTF16PtrFromString(args)
	if err != nil {
		return fmt.Errorf("shortcut arguments %q: %w", args, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetArguments, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetArguments", r1)
	}
	return nil
}

func (sl *iShellLinkW) setIconLocation(iconPath string, index int32) error {
	ptr, err := syscall.UTF16PtrFromString(iconPath)
	if err != nil {
		return fmt.Errorf("shortcut icon %q: %w", iconPath, err)
	}
	r1, _, _ := syscall.SyscallN(sl.vtbl.SetIconLocation, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(ptr)), uintptr(uint32(index)))
	if hrFailed(r1) {
		return formatHR("IShellLinkW.SetIconLocation", r1)
	}
	return nil
}

func (sl *iShellLinkW) queryPersistFile() (*iPersistFile, error) {
	var pf *iPersistFile
	r1, _, _ := syscall.SyscallN(
		sl.vtbl.QueryInterface,
		uintptr(unsafe.Pointer(sl)),
		uintptr(unsafe.Pointer(&iidIPersistFile)),
		uintptr(unsafe.Pointer(&pf)),
	)
	if hrFailed(r1) || pf == nil {
		return nil, formatHR("IShellLinkW.QueryInterface(IPersistFile)", r1)
	}
	return pf, nil
}

func (pf *iPersistFile) save(path string, remember bool) error {
	ptr, err := syscall.UTF16PtrFromString(path)
	if err != nil {
		return fmt.Errorf("shortcut path %q: %w", path, err)
	}
	var rem uintptr
	if remember {
		rem = 1
	}
	r1, _, _ := syscall.SyscallN(pf.vtbl.Save, uintptr(unsafe.Pointer(pf)), uintptr(unsafe.Pointer(ptr)), rem)
	if hrFailed(r1) {
		return formatHR("IPersistFile.Save", r1)
	}
	return nil
}

func writeOneShortcutCOM(it shortcutSpec) error {
	if it.path == "" {
		return errors.New("shortcut path is empty")
	}
	if it.target == "" {
		return fmt.Errorf("shortcut target for %q is empty", it.path)
	}
	absPath, err := filepath.Abs(it.path)
	if err != nil {
		return fmt.Errorf("resolve shortcut path %q: %w", it.path, err)
	}
	var sl *iShellLinkW
	r1, _, _ := procCoCreateInstance.Call(
		uintptr(unsafe.Pointer(&clsidShellLink)),
		0,
		clsctxInprocServer,
		uintptr(unsafe.Pointer(&iidIShellLinkW)),
		uintptr(unsafe.Pointer(&sl)),
	)
	if hrFailed(r1) || sl == nil {
		return formatHR("CoCreateInstance(CLSID_ShellLink)", r1)
	}
	defer sl.release()

	if err := sl.setPath(it.target); err != nil {
		return err
	}
	if wd := filepath.Dir(it.target); wd != "" && wd != "." {
		if err := sl.setWorkingDirectory(wd); err != nil {
			return err
		}
	}
	if it.args != "" {
		if err := sl.setArguments(it.args); err != nil {
			return err
		}
	}
	if it.icon != "" && fileExists(it.icon) {
		if err := sl.setIconLocation(it.icon, 0); err != nil {
			return err
		}
	}
	pf, err := sl.queryPersistFile()
	if err != nil {
		return err
	}
	defer pf.release()

	if err := pf.save(absPath, true); err != nil {
		return fmt.Errorf("save %s: %w", absPath, err)
	}
	return nil
}

// writeShortcutsCOM creates all Windows .lnk shortcuts directly via native
// Win32 COM (IShellLinkW + IPersistFile) without spawning PowerShell or any
// scripting host (avoiding AV/HIPS blocks such as Huorong HipsDaemon).
func writeShortcutsCOM(items []shortcutSpec) error {
	return withCOMApartment(func() error {
		for _, it := range items {
			if err := writeOneShortcutCOM(it); err != nil {
				return err
			}
		}
		return nil
	})
}

func shellExecuteOpen(target string) error {
	if target == "" {
		return errors.New("ShellExecuteW target is empty")
	}
	verbPtr, err := syscall.UTF16PtrFromString("open")
	if err != nil {
		return err
	}
	targetPtr, err := syscall.UTF16PtrFromString(target)
	if err != nil {
		return err
	}
	return withCOMApartment(func() error {
		r1, _, callErr := procShellExecuteW.Call(
			0,
			uintptr(unsafe.Pointer(verbPtr)),
			uintptr(unsafe.Pointer(targetPtr)),
			0,
			0,
			swShowNormal,
		)
		if r1 <= 32 {
			return fmt.Errorf("ShellExecuteW(%s) failed: code=%d err=%v", target, r1, callErr)
		}
		return nil
	})
}

func openDefaultBrowserSettingsErr() error {
	return shellExecuteOpen("ms-settings:defaultapps")
}

// removeEmptyDirOnly removes dir ONLY if it is an empty directory (via Win32
// RemoveDirectoryW). Unlike os.Remove, it NEVER deletes a regular file.
func removeEmptyDirOnly(dir string) error {
	if dir == "" {
		return errors.New("empty directory path")
	}
	ptr, err := syscall.UTF16PtrFromString(dir)
	if err != nil {
		return err
	}
	r1, _, callErr := procRemoveDirectoryW.Call(uintptr(unsafe.Pointer(ptr)))
	if r1 != 0 {
		return nil
	}
	if errno, ok := callErr.(syscall.Errno); ok {
		if errno == errFileNotFoundWin32 || errno == syscall.ERROR_PATH_NOT_FOUND {
			return nil
		}
		return errno
	}
	return callErr
}

func selfDeleteStoreDir() string {
	if local := os.Getenv("LOCALAPPDATA"); local != "" {
		return filepath.Join(local, appName, "SelfDeleteTemp")
	}
	return filepath.Join(os.TempDir(), "zan-selfdel-store")
}

// sweepStaleSelfDeleteHelpersIn cleans up exited Zan self-delete helper
// subdirectories strictly inside Zan's dedicated storeDir (never scanning the
// shared %TEMP% root). Any in-flight handoff holding handoff.lock or any
// still-running cleanup.exe (locked by Windows image mapping) is skipped.
func sweepStaleSelfDeleteHelpersIn(storeDir string) {
	entries, err := os.ReadDir(storeDir)
	if err != nil {
		return
	}
	for _, e := range entries {
		if !e.IsDir() || !strings.HasPrefix(e.Name(), "run-") {
			continue
		}
		runDir := filepath.Join(storeDir, e.Name())
		lockPath := filepath.Join(runDir, "handoff.lock")
		lk, acquired, err := state.TryLock(lockPath)
		if err != nil || !acquired {
			continue
		}
		exePath := filepath.Join(runDir, "cleanup.exe")
		rmErr := os.Remove(exePath)
		if rmErr != nil && !errors.Is(rmErr, os.ErrNotExist) {
			lk.Unlock()
			continue
		}
		lk.Unlock()
		_ = os.Remove(lockPath)
		_ = removeEmptyDirOnly(runDir)
	}
	_ = removeEmptyDirOnly(storeDir)
}

func sweepStaleSelfDeleteHelpers() {
	sweepStaleSelfDeleteHelpersIn(selfDeleteStoreDir())
}

func copyFileExclusive(src, dst string) error {
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()

	out, err := os.OpenFile(dst, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o700)
	if err != nil {
		return err
	}
	if _, err := io.Copy(out, in); err != nil {
		_ = out.Close()
		_ = os.Remove(dst)
		return err
	}
	if err := out.Close(); err != nil {
		_ = os.Remove(dst)
		return err
	}
	return nil
}

func generateHandoffToken() (string, error) {
	var raw [16]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", err
	}
	return hex.EncodeToString(raw[:]), nil
}

func formatHandoffContent(token, targetExe string) string {
	return token + "\n" + filepath.Clean(targetExe) + "\n"
}

func verifyHandoffFile(instDir, token, targetExe string) error {
	if token == "" {
		return errors.New("missing uninstall handoff token")
	}
	handoffPath := filepath.Join(instDir, installer.UninstallHandoffFile)
	info, err := os.Lstat(handoffPath)
	if err != nil {
		return fmt.Errorf("missing uninstall handoff %s: %w", handoffPath, err)
	}
	if !info.Mode().IsRegular() {
		return fmt.Errorf("invalid non-regular handoff file %s", handoffPath)
	}
	raw, err := os.ReadFile(handoffPath)
	if err != nil {
		return err
	}
	lines := strings.Split(strings.TrimSpace(string(raw)), "\n")
	if len(lines) != 2 {
		return errors.New("malformed uninstall handoff content")
	}
	if strings.TrimSpace(lines[0]) != token {
		return errors.New("uninstall handoff token mismatch")
	}
	if !strings.EqualFold(filepath.Clean(strings.TrimSpace(lines[1])), filepath.Clean(targetExe)) {
		return errors.New("uninstall handoff target mismatch")
	}
	return nil
}

// handoffSelfDeleteIn launches an exclusive temp cleanup helper bound to the
// verified uninstall transaction in instDir. It NEVER registers MoveFileExW on
// the reusable instDir\Uninstall.exe path (preventing a reinstall into instDir
// from having its new Uninstall.exe deleted on reboot). On any failure, it
// returns an error while `.zan-installed` remains intact for retry.
func handoffSelfDeleteIn(exePath, instDir, storeDir string) error {
	sweepStaleSelfDeleteHelpersIn(storeDir)

	if absExe, err := filepath.Abs(exePath); err == nil {
		exePath = absExe
	}
	if absDir, err := filepath.Abs(instDir); err == nil {
		instDir = absDir
	}
	if !isInstalledUninstaller(exePath, instDir) {
		return fmt.Errorf("refusing self-delete handoff for non-installed binary %q in %q", exePath, instDir)
	}

	if err := os.MkdirAll(storeDir, 0o700); err != nil {
		return fmt.Errorf("create self-delete store: %w", err)
	}
	runDir, err := os.MkdirTemp(storeDir, "run-*")
	if err != nil {
		return fmt.Errorf("create exclusive self-delete dir: %w", err)
	}
	lockPath := filepath.Join(runDir, "handoff.lock")
	lk, acquired, err := state.TryLock(lockPath)
	if err != nil || !acquired {
		_ = os.RemoveAll(runDir)
		return fmt.Errorf("lock self-delete dir: %v", err)
	}
	cleanupTemp := func() {
		lk.Unlock()
		_ = os.Remove(lockPath)
		_ = os.RemoveAll(runDir)
	}

	tmpExe := filepath.Join(runDir, "cleanup.exe")
	if err := copyFileExclusive(exePath, tmpExe); err != nil {
		cleanupTemp()
		return fmt.Errorf("copy self-delete helper: %w", err)
	}

	token, err := generateHandoffToken()
	if err != nil {
		cleanupTemp()
		return fmt.Errorf("generate handoff token: %w", err)
	}
	handoffPath := filepath.Join(instDir, installer.UninstallHandoffFile)
	if err := os.WriteFile(handoffPath, []byte(formatHandoffContent(token, exePath)), 0o600); err != nil {
		cleanupTemp()
		return fmt.Errorf("write uninstall handoff: %w", err)
	}

	cmd := exec.Command(
		tmpExe,
		"--cleanup-self",
		"--parent-pid="+strconv.Itoa(os.Getpid()),
		"--cleanup-target="+exePath,
		"--cleanup-dir="+instDir,
		"--cleanup-token="+token,
	)
	// Run from %TEMP% so the child never holds an open CWD handle on instDir.
	cmd.Dir = os.TempDir()
	cmd.SysProcAttr = &syscall.SysProcAttr{CreationFlags: createNoWindow}
	if err := cmd.Start(); err != nil {
		_ = os.Remove(handoffPath)
		cleanupTemp()
		return fmt.Errorf("start self-delete helper: %w", err)
	}

	// Register reboot fallback ONLY for the unique non-reusable temp helper
	// binary (never for instDir\Uninstall.exe).
	if tmpPtr, err := syscall.UTF16PtrFromString(tmpExe); err == nil {
		_, _, _ = procMoveFileExW.Call(uintptr(unsafe.Pointer(tmpPtr)), 0, movefileDelayReboot)
	}

	// Release handoff.lock only after cleanup.exe is running (mapped by OS).
	lk.Unlock()
	return nil
}

func handoffSelfDelete(exePath, instDir string) error {
	return handoffSelfDeleteIn(exePath, instDir, selfDeleteStoreDir())
}

// runSelfDeleteCleanup completes an authorized uninstall handoff after the
// parent Uninstall.exe exits. It refuses to delete anything unless instDir
// passes VerifyOwnedInstall (.zan-installed) AND carries a matching regular
// .zan-uninstall-handoff token bound to targetExe.
func runSelfDeleteCleanup(parentPID int, targetExe, instDir, token string) error {
	_ = os.Chdir(os.TempDir())
	if !isInstalledUninstaller(targetExe, instDir) || token == "" {
		return errors.New("refusing unauthorized cleanup-self invocation")
	}

	if parentPID > 0 {
		h, _, _ := procOpenProcess.Call(synchronizeAccess, 0, uintptr(uint32(parentPID)))
		if h != 0 {
			_, _, _ = procWaitForSingleObject.Call(h, 5000)
			_, _, _ = procCloseHandle.Call(h)
		}
	}

	// Acquire instDir\.install.lock (brief retry while parent exits) so a
	// concurrent reinstall cannot race with final Uninstall.exe removal.
	rootLockPath := filepath.Join(instDir, ".install.lock")
	var rootLock *state.FileLock
	for i := 0; i < 20; i++ {
		if info, err := os.Lstat(instDir); err != nil || !info.IsDir() {
			return fmt.Errorf("refusing cleanup on non-directory %q", instDir)
		}
		lk, acquired, err := state.TryLock(rootLockPath)
		if err == nil && acquired {
			rootLock = lk
			break
		}
		time.Sleep(100 * time.Millisecond)
	}
	if rootLock == nil {
		return errors.New("could not acquire install root lock for cleanup")
	}
	defer func() {
		if rootLock != nil {
			rootLock.Unlock()
		}
	}()

	// Enforce full ownership and transaction binding before any deletion.
	if _, err := installer.VerifyOwnedInstall(instDir); err != nil {
		return err
	}
	if err := verifyHandoffFile(instDir, token, targetExe); err != nil {
		return err
	}
	if info, err := os.Lstat(targetExe); err == nil && !info.Mode().IsRegular() {
		return fmt.Errorf("refusing to delete non-regular target %q", targetExe)
	}

	var rmErr error
	for i := 0; i < 30; i++ {
		rmErr = os.Remove(targetExe)
		if rmErr == nil || errors.Is(rmErr, os.ErrNotExist) {
			rmErr = nil
			break
		}
		time.Sleep(100 * time.Millisecond)
	}
	if rmErr != nil {
		// Keep `.zan-installed` and handoff intact so uninstall remains retryable.
		return fmt.Errorf("remove %s: %w", targetExe, rmErr)
	}

	_ = os.Remove(filepath.Join(instDir, installer.UninstallHandoffFile))
	if err := os.Remove(filepath.Join(instDir, installer.MarkerFile)); err != nil && !errors.Is(err, os.ErrNotExist) {
		return fmt.Errorf("remove %s: %w", installer.MarkerFile, err)
	}
	// Release and remove `.install.lock` BEFORE calling RemoveDirectoryW on instDir.
	rootLock.Unlock()
	rootLock = nil
	_ = os.Remove(rootLockPath)

	// RemoveDirectoryW ONLY removes an empty directory (never deletes a regular file).
	for i := 0; i < 10; i++ {
		err := removeEmptyDirOnly(instDir)
		if err == nil {
			break
		}
		if errno, ok := err.(syscall.Errno); ok && errno == errDirNotEmptyWin32 {
			break
		}
		entries, readErr := os.ReadDir(instDir)
		if readErr == nil && len(entries) > 0 {
			break
		}
		time.Sleep(100 * time.Millisecond)
	}
	return nil
}
