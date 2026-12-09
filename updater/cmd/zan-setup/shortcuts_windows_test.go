//go:build windows

package main

import (
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"testing"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

type parsedShortcut struct {
	target   string
	workDir  string
	args     string
	iconPath string
	iconIdx  int32
}

const (
	stgmRead          = 0x00000000
	slgpRawPath       = 0x4
	coinitMultiThread = 0x0
)

func longTempDir(t *testing.T) string {
	t.Helper()
	d := t.TempDir()
	if resolved, err := filepath.EvalSymlinks(d); err == nil {
		return resolved
	}
	return d
}

func readShortcutCOM(t *testing.T, lnkPath string) parsedShortcut {
	t.Helper()
	var out parsedShortcut
	err := withCOMApartment(func() error {
		absPath, err := filepath.Abs(lnkPath)
		if err != nil {
			return err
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
			return formatHR("CoCreateInstance", r1)
		}
		defer sl.release()

		pf, err := sl.queryPersistFile()
		if err != nil {
			return err
		}
		defer pf.release()

		pathPtr, err := syscall.UTF16PtrFromString(absPath)
		if err != nil {
			return err
		}
		r1, _, _ = syscall.SyscallN(pf.vtbl.Load, uintptr(unsafe.Pointer(pf)), uintptr(unsafe.Pointer(pathPtr)), stgmRead)
		if hrFailed(r1) {
			return formatHR("IPersistFile.Load", r1)
		}

		buf := make([]uint16, 1024)
		r1, _, _ = syscall.SyscallN(sl.vtbl.GetPath, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)), 0, slgpRawPath)
		if hrFailed(r1) {
			return formatHR("IShellLinkW.GetPath", r1)
		}
		out.target = syscall.UTF16ToString(buf)

		buf = make([]uint16, 1024)
		r1, _, _ = syscall.SyscallN(sl.vtbl.GetWorkingDirectory, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
		if hrFailed(r1) {
			return formatHR("IShellLinkW.GetWorkingDirectory", r1)
		}
		out.workDir = syscall.UTF16ToString(buf)

		buf = make([]uint16, 1024)
		r1, _, _ = syscall.SyscallN(sl.vtbl.GetArguments, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
		if hrFailed(r1) {
			return formatHR("IShellLinkW.GetArguments", r1)
		}
		out.args = syscall.UTF16ToString(buf)

		buf = make([]uint16, 1024)
		var iconIdx int32
		r1, _, _ = syscall.SyscallN(sl.vtbl.GetIconLocation, uintptr(unsafe.Pointer(sl)), uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)), uintptr(unsafe.Pointer(&iconIdx)))
		if hrFailed(r1) {
			return formatHR("IShellLinkW.GetIconLocation", r1)
		}
		out.iconPath = syscall.UTF16ToString(buf)
		out.iconIdx = iconIdx
		return nil
	})
	if err != nil {
		t.Fatalf("readShortcutCOM(%s): %v", lnkPath, err)
	}
	return out
}

func writeValidMarker(t *testing.T, instDir string) {
	t.Helper()
	if err := os.WriteFile(filepath.Join(instDir, installer.MarkerFile), []byte("zan=0.3.4\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
}

func TestWriteShortcutsCOMRoundtrip(t *testing.T) {
	tmp := longTempDir(t)
	instDir := filepath.Join(tmp, "Zan Space & 'Quote' 测试")
	smDir := filepath.Join(tmp, "StartMenu", "Zan")
	deskDir := filepath.Join(tmp, "Desktop")
	if err := os.MkdirAll(instDir, 0o755); err != nil {
		t.Fatal(err)
	}
	launcher := filepath.Join(instDir, "ZanLauncher.exe")
	uninst := filepath.Join(instDir, "Uninstall.exe")
	ico := filepath.Join(instDir, "zan.ico")
	for _, f := range []string{launcher, uninst, ico} {
		if err := os.WriteFile(f, []byte("stub"), 0o644); err != nil {
			t.Fatal(err)
		}
	}

	if err := createShortcutsAt(instDir, smDir, deskDir, true); err != nil {
		t.Fatalf("createShortcutsAt failed: %v", err)
	}

	smMain := readShortcutCOM(t, filepath.Join(smDir, "Zan.lnk"))
	if !strings.EqualFold(smMain.target, launcher) {
		t.Fatalf("Start Menu target = %q, want %q", smMain.target, launcher)
	}
	if !strings.EqualFold(smMain.workDir, instDir) {
		t.Fatalf("Start Menu workDir = %q, want %q", smMain.workDir, instDir)
	}
	if smMain.args != "" {
		t.Fatalf("Start Menu args = %q, want empty", smMain.args)
	}
	if !strings.EqualFold(smMain.iconPath, ico) || smMain.iconIdx != 0 {
		t.Fatalf("Start Menu icon = (%q, %d), want (%q, 0)", smMain.iconPath, smMain.iconIdx, ico)
	}

	smUninst := readShortcutCOM(t, filepath.Join(smDir, "Uninstall Zan.lnk"))
	if !strings.EqualFold(smUninst.target, uninst) || smUninst.args != "--uninstall" {
		t.Fatalf("Uninstall shortcut = %+v, want target=%q args=--uninstall", smUninst, uninst)
	}

	desk := readShortcutCOM(t, filepath.Join(deskDir, "Zan.lnk"))
	if !strings.EqualFold(desk.target, launcher) {
		t.Fatalf("Desktop target = %q, want %q", desk.target, launcher)
	}

	// Missing icon file must NOT fail and must leave IconLocation unset.
	if err := os.Remove(ico); err != nil {
		t.Fatal(err)
	}
	noIconLnk := filepath.Join(tmp, "NoIcon.lnk")
	if err := writeShortcutsCOM([]shortcutSpec{{path: noIconLnk, target: launcher, icon: ico}}); err != nil {
		t.Fatalf("writeShortcutsCOM without icon file failed: %v", err)
	}
	parsedNoIcon := readShortcutCOM(t, noIconLnk)
	if parsedNoIcon.iconPath != "" {
		t.Fatalf("expected empty iconPath when icon missing, got %q", parsedNoIcon.iconPath)
	}
}

// TestRunWithCOMOnCurrentThreadChangedMode verifies the RPC_E_CHANGED_MODE path
// directly on the SAME OS-locked MTA thread and proves foreign COM state is not
// uninitialized when runWithCOMOnCurrentThread returns.
func TestRunWithCOMOnCurrentThreadChangedMode(t *testing.T) {
	tmp := longTempDir(t)
	target := filepath.Join(tmp, "ZanLauncher.exe")
	if err := os.WriteFile(target, []byte("stub"), 0o644); err != nil {
		t.Fatal(err)
	}
	lnk := filepath.Join(tmp, "MTA-Direct.lnk")

	done := make(chan error, 1)
	go func() {
		runtime.LockOSThread()
		defer runtime.UnlockOSThread()

		r1, _, _ := procCoInitializeEx.Call(0, coinitMultiThread)
		if int32(r1) < 0 {
			done <- formatHR("pre-CoInitializeEx(MTA)", r1)
			return
		}
		defer procCoUninitialize.Call()

		// Directly exercise runWithCOMOnCurrentThread on this MTA thread (hits RPC_E_CHANGED_MODE).
		if err := runWithCOMOnCurrentThread(func() error {
			return writeOneShortcutCOM(shortcutSpec{path: lnk, target: target})
		}); err != nil {
			done <- err
			return
		}

		// Verify foreign MTA COM was NOT uninitialized: CoCreateInstance must still succeed.
		var sl *iShellLinkW
		r2, _, _ := procCoCreateInstance.Call(
			uintptr(unsafe.Pointer(&clsidShellLink)),
			0,
			clsctxInprocServer,
			uintptr(unsafe.Pointer(&iidIShellLinkW)),
			uintptr(unsafe.Pointer(&sl)),
		)
		if hrFailed(r2) || sl == nil {
			done <- formatHR("post-changed-mode CoCreateInstance", r2)
			return
		}
		sl.release()
		done <- nil
	}()
	if err := <-done; err != nil {
		t.Fatalf("direct MTA RPC_E_CHANGED_MODE test failed: %v", err)
	}
	got := readShortcutCOM(t, lnk)
	if !strings.EqualFold(got.target, target) {
		t.Fatalf("MTA shortcut target = %q, want %q", got.target, target)
	}
}

func TestApplyShortcutsAtomicallyWithCOMRollback(t *testing.T) {
	tmp := longTempDir(t)
	dirA := filepath.Join(tmp, "A")
	dirB := filepath.Join(tmp, "B")
	_ = os.MkdirAll(dirA, 0o755)
	_ = os.MkdirAll(dirB, 0o755)
	exeA := filepath.Join(dirA, "ZanLauncher.exe")
	exeB := filepath.Join(dirB, "ZanLauncher.exe")
	_ = os.WriteFile(exeA, []byte("a"), 0o644)
	_ = os.WriteFile(exeB, []byte("b"), 0o644)

	lnk1 := filepath.Join(tmp, "L1.lnk")
	if err := writeShortcutsCOM([]shortcutSpec{{path: lnk1, target: exeA}}); err != nil {
		t.Fatal(err)
	}

	err := applyShortcutsAtomically([]shortcutSpec{
		{path: lnk1, target: exeB},
		{path: filepath.Join(tmp, "L2.lnk"), target: ""},
	}, writeShortcutsCOM)
	if err == nil {
		t.Fatalf("expected error for empty target shortcut")
	}
	got := readShortcutCOM(t, lnk1)
	if !strings.EqualFold(got.target, exeA) {
		t.Fatalf("rolled-back shortcut target = %q, want %q", got.target, exeA)
	}
}

func TestShellExecuteOpenRejectsMissingTarget(t *testing.T) {
	missing := filepath.Join(t.TempDir(), "definitely-missing-file-zan.nonexistent")
	if err := shellExecuteOpen(missing); err == nil {
		t.Fatalf("expected ShellExecuteW error for nonexistent target %q", missing)
	}
}

func TestRemoveEmptyDirOnlyNeverDeletesRegularFile(t *testing.T) {
	tmp := t.TempDir()
	regFile := filepath.Join(tmp, "do-not-delete.txt")
	if err := os.WriteFile(regFile, []byte("keep-me"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := removeEmptyDirOnly(regFile); err == nil {
		t.Fatalf("removeEmptyDirOnly must refuse to delete a regular file")
	}
	if data, err := os.ReadFile(regFile); err != nil || string(data) != "keep-me" {
		t.Fatalf("regular file was damaged or deleted: data=%q err=%v", string(data), err)
	}
}

func TestRunSelfDeleteCleanupEnforcesOwnershipAndHandoffToken(t *testing.T) {
	tmp := longTempDir(t)

	// 1. Unowned directory (no .zan-installed marker) -> MUST REFUSE and preserve Uninstall.exe.
	unownedDir := filepath.Join(tmp, "unowned")
	_ = os.MkdirAll(unownedDir, 0o755)
	unownedExe := filepath.Join(unownedDir, "Uninstall.exe")
	_ = os.WriteFile(unownedExe, []byte("keep"), 0o644)
	_ = os.WriteFile(filepath.Join(unownedDir, installer.UninstallHandoffFile), []byte(formatHandoffContent("tok1", unownedExe)), 0o600)
	if err := runSelfDeleteCleanup(0, unownedExe, unownedDir, "tok1"); err == nil {
		t.Fatalf("expected error for unowned directory without .zan-installed")
	}
	if _, err := os.Stat(unownedExe); err != nil {
		t.Fatalf("unowned Uninstall.exe must remain untouched: %v", err)
	}

	// 2. Valid .zan-installed but wrong/missing handoff token (e.g. forged invocation or post-reinstall) -> MUST REFUSE.
	reinstDir := filepath.Join(tmp, "reinstalled")
	_ = os.MkdirAll(reinstDir, 0o755)
	reinstExe := filepath.Join(reinstDir, "Uninstall.exe")
	_ = os.WriteFile(reinstExe, []byte("new-install"), 0o644)
	writeValidMarker(t, reinstDir)
	if err := runSelfDeleteCleanup(0, reinstExe, reinstDir, "stale-token"); err == nil {
		t.Fatalf("expected error when handoff file is missing (post-reinstall)")
	}
	if _, err := os.Stat(reinstExe); err != nil {
		t.Fatalf("reinstalled Uninstall.exe must remain untouched: %v", err)
	}
	_ = os.WriteFile(filepath.Join(reinstDir, installer.UninstallHandoffFile), []byte(formatHandoffContent("other-token", reinstExe)), 0o600)
	if err := runSelfDeleteCleanup(0, reinstExe, reinstDir, "wrong-token"); err == nil {
		t.Fatalf("expected error on token mismatch")
	}
	if _, err := os.Stat(reinstExe); err != nil {
		t.Fatalf("Uninstall.exe must remain untouched on token mismatch: %v", err)
	}

	// 3. Regular file passed as instDir -> MUST REFUSE and preserve file.
	regPath := filepath.Join(tmp, "plain-file")
	_ = os.WriteFile(regPath, []byte("plain"), 0o644)
	if err := runSelfDeleteCleanup(0, filepath.Join(regPath, "Uninstall.exe"), regPath, "tok"); err == nil {
		t.Fatalf("expected error when instDir is a regular file")
	}
	if _, err := os.Stat(regPath); err != nil {
		t.Fatalf("regular file passed as instDir must remain untouched: %v", err)
	}

	// 4. Valid authorized handoff on empty dir -> deletes Uninstall.exe, handoff, marker, and empty instDir.
	emptyInst := filepath.Join(tmp, "empty-inst")
	_ = os.MkdirAll(emptyInst, 0o755)
	u1 := filepath.Join(emptyInst, "Uninstall.exe")
	_ = os.WriteFile(u1, []byte("stub"), 0o644)
	writeValidMarker(t, emptyInst)
	_ = os.WriteFile(filepath.Join(emptyInst, installer.UninstallHandoffFile), []byte(formatHandoffContent("valid-tok-1", u1)), 0o600)
	if err := runSelfDeleteCleanup(0, u1, emptyInst, "valid-tok-1"); err != nil {
		t.Fatalf("authorized empty-dir cleanup failed: %v", err)
	}
	if _, err := os.Stat(emptyInst); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected empty instDir deleted, got err=%v", err)
	}

	// 5. Valid authorized handoff on non-empty dir -> deletes Uninstall.exe + markers, preserves user file & dir.
	keepInst := filepath.Join(tmp, "keep-inst")
	_ = os.MkdirAll(keepInst, 0o755)
	u2 := filepath.Join(keepInst, "Uninstall.exe")
	note := filepath.Join(keepInst, "user-note.txt")
	_ = os.WriteFile(u2, []byte("stub"), 0o644)
	_ = os.WriteFile(note, []byte("keep"), 0o644)
	writeValidMarker(t, keepInst)
	_ = os.WriteFile(filepath.Join(keepInst, installer.UninstallHandoffFile), []byte(formatHandoffContent("valid-tok-2", u2)), 0o600)
	if err := runSelfDeleteCleanup(0, u2, keepInst, "valid-tok-2"); err != nil {
		t.Fatalf("authorized keep-dir cleanup failed: %v", err)
	}
	if _, err := os.Stat(u2); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected Uninstall.exe deleted, got err=%v", err)
	}
	if _, err := os.Stat(filepath.Join(keepInst, installer.MarkerFile)); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected .zan-installed deleted, got err=%v", err)
	}
	if _, err := os.Stat(note); err != nil {
		t.Fatalf("expected user file preserved, got err=%v", err)
	}
}

func TestSweepStaleSelfDeleteHelpersRespectsActiveLockAndUnrelatedFiles(t *testing.T) {
	store := t.TempDir()

	// Unrelated file in storeDir must NEVER be deleted.
	unrelated := filepath.Join(store, "keep-me.txt")
	_ = os.WriteFile(unrelated, []byte("keep"), 0o644)

	// Stale unlocked run-* dir -> MUST be removed.
	staleDir := filepath.Join(store, "run-stale")
	_ = os.MkdirAll(staleDir, 0o700)
	_ = os.WriteFile(filepath.Join(staleDir, "cleanup.exe"), []byte("old"), 0o700)
	_ = os.WriteFile(filepath.Join(staleDir, "handoff.lock"), nil, 0o600)

	// Active locked run-* dir (simulating concurrent handoff before cmd.Start) -> MUST NOT be touched!
	activeDir := filepath.Join(store, "run-active")
	_ = os.MkdirAll(activeDir, 0o700)
	activeExe := filepath.Join(activeDir, "cleanup.exe")
	_ = os.WriteFile(activeExe, []byte("in-flight"), 0o700)
	lk, acquired, err := state.TryLock(filepath.Join(activeDir, "handoff.lock"))
	if err != nil || !acquired {
		t.Fatalf("failed to lock activeDir: err=%v acquired=%v", err, acquired)
	}
	defer lk.Unlock()

	sweepStaleSelfDeleteHelpersIn(store)

	if _, err := os.Stat(staleDir); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected stale run dir removed, got err=%v", err)
	}
	if _, err := os.Stat(activeExe); err != nil {
		t.Fatalf("active locked handoff helper was wrongly deleted: %v", err)
	}
	if _, err := os.Stat(unrelated); err != nil {
		t.Fatalf("unrelated file in storeDir was wrongly deleted: %v", err)
	}
}

func TestExternalUninstallerFromInsideInstDirRemovesDirAndPreservesSelf(t *testing.T) {
	tmp := longTempDir(t)
	instDir := filepath.Join(tmp, "InstRoot")
	_ = os.MkdirAll(instDir, 0o755)
	writeValidMarker(t, instDir)
	_ = os.WriteFile(filepath.Join(instDir, "Uninstall.exe"), []byte("installed-uninst"), 0o644)

	extSetup := filepath.Join(tmp, "Downloads", "Zan-Setup.exe")
	_ = os.MkdirAll(filepath.Dir(extSetup), 0o755)
	_ = os.WriteFile(extSetup, []byte("external-setup"), 0o644)

	origWD, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	defer os.Chdir(origWD)

	// Start with CWD inside instDir to verify runUninstall releases CWD before RemoveDirectoryW.
	if err := os.Chdir(instDir); err != nil {
		t.Fatal(err)
	}
	if err := runUninstall(extSetup, setupOptions{Uninstall: true, Silent: true, UninstDir: instDir}); err != nil {
		t.Fatalf("external runUninstall failed: %v", err)
	}
	if _, err := os.Stat(instDir); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected empty instDir deleted even when CWD started inside it, got err=%v", err)
	}
	if _, err := os.Stat(extSetup); err != nil {
		t.Fatalf("external setup binary must never be self-deleted: %v", err)
	}
}
