//go:build windows

package main

import (
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"syscall"
	"testing"
	"unsafe"
)

type parsedShortcut struct {
	target         string
	workDir        string
	args           string
	iconPath       string
	iconIdx        int32
	appUserModelID string
}

func utf16PtrToString(p *uint16) string {
	if p == nil {
		return ""
	}
	const maxUnits = 4096
	s := unsafe.Slice(p, maxUnits)
	for i, v := range s {
		if v == 0 {
			return syscall.UTF16ToString(s[:i])
		}
	}
	return syscall.UTF16ToString(s)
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

		ps, err := sl.queryPropertyStore()
		if err != nil {
			return err
		}
		defer ps.release()

		var pv propVariant
		r1, _, _ = syscall.SyscallN(
			ps.vtbl.GetValue,
			uintptr(unsafe.Pointer(ps)),
			uintptr(unsafe.Pointer(&pkeyAppUserModelID)),
			uintptr(unsafe.Pointer(&pv)),
		)
		if hrFailed(r1) {
			return formatHR("IPropertyStore.GetValue(AppUserModelID)", r1)
		}
		defer procPropVariantClear.Call(uintptr(unsafe.Pointer(&pv)))
		if pv.vt == vtLPWSTR && pv.val != nil {
			out.appUserModelID = utf16PtrToString((*uint16)(pv.val))
		}
		return nil
	})
	if err != nil {
		t.Fatalf("readShortcutCOM(%s): %v", lnkPath, err)
	}
	return out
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
	if smMain.appUserModelID != zanAppUserModelID {
		t.Fatalf("Start Menu AppUserModelID = %q, want %q", smMain.appUserModelID, zanAppUserModelID)
	}

	smUninst := readShortcutCOM(t, filepath.Join(smDir, "Uninstall Zan.lnk"))
	if !strings.EqualFold(smUninst.target, uninst) || smUninst.args != "--uninstall" {
		t.Fatalf("Uninstall shortcut = %+v, want target=%q args=--uninstall", smUninst, uninst)
	}
	if smUninst.appUserModelID != "" {
		t.Fatalf("Uninstall shortcut AppUserModelID = %q, want empty", smUninst.appUserModelID)
	}

	desk := readShortcutCOM(t, filepath.Join(deskDir, "Zan.lnk"))
	if !strings.EqualFold(desk.target, launcher) {
		t.Fatalf("Desktop target = %q, want %q", desk.target, launcher)
	}
	if desk.appUserModelID != zanAppUserModelID {
		t.Fatalf("Desktop AppUserModelID = %q, want %q", desk.appUserModelID, zanAppUserModelID)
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

		if err := runWithCOMOnCurrentThread(func() error {
			return writeOneShortcutCOM(shortcutSpec{path: lnk, target: target})
		}); err != nil {
			done <- err
			return
		}

		// Verify foreign MTA COM was NOT uninitialized.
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

func TestCheckPersistFileSaveHRContract(t *testing.T) {
	if err := checkPersistFileSaveHR(0); err != nil {
		t.Fatalf("S_OK (0) must succeed, got %v", err)
	}
	if err := checkPersistFileSaveHR(1); err == nil {
		t.Fatalf("S_FALSE (1) must be rejected as unsaved")
	}
	if err := checkPersistFileSaveHR(0x80030005); err == nil {
		t.Fatalf("STG_E_ACCESSDENIED (0x80030005) must be rejected")
	}
}
