package main

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type fakeRegBackend struct {
	sz               map[string]string
	dw               map[string]uint32
	failWriteSubkey  string
	failWriteName    string
	failDeleteTree   string
	shortcutsRemoved int
	notifyCount      int
}

func newFakeRegBackend() *fakeRegBackend {
	return &fakeRegBackend{
		sz: map[string]string{},
		dw: map[string]uint32{},
	}
}

func regMapKey(subkey, name string) string {
	return strings.ToLower(subkey) + "\x00" + strings.ToLower(name)
}

func (f *fakeRegBackend) readSZ(subkey, name string) (string, bool) {
	v, ok := f.sz[regMapKey(subkey, name)]
	return v, ok
}

func (f *fakeRegBackend) writeSZ(subkey, name, val string) error {
	if f.failWriteSubkey != "" && strings.EqualFold(subkey, f.failWriteSubkey) && strings.EqualFold(name, f.failWriteName) {
		return errors.New("injected writeSZ error")
	}
	f.sz[regMapKey(subkey, name)] = val
	return nil
}

func (f *fakeRegBackend) readDWORD(subkey, name string) (uint32, bool) {
	v, ok := f.dw[regMapKey(subkey, name)]
	return v, ok
}

func (f *fakeRegBackend) writeDWORD(subkey, name string, val uint32) error {
	if f.failWriteSubkey != "" && strings.EqualFold(subkey, f.failWriteSubkey) && strings.EqualFold(name, f.failWriteName) {
		return errors.New("injected writeDWORD error")
	}
	f.dw[regMapKey(subkey, name)] = val
	return nil
}

func (f *fakeRegBackend) deleteValue(subkey, name string) error {
	delete(f.sz, regMapKey(subkey, name))
	delete(f.dw, regMapKey(subkey, name))
	return nil
}

func (f *fakeRegBackend) deleteTree(subkey string) error {
	if f.failDeleteTree != "" && strings.EqualFold(subkey, f.failDeleteTree) {
		return errors.New("injected deleteTree error")
	}
	prefix := strings.ToLower(subkey)
	for k := range f.sz {
		sk := strings.SplitN(k, "\x00", 2)[0]
		if sk == prefix || strings.HasPrefix(sk, prefix+`\`) {
			delete(f.sz, k)
		}
	}
	for k := range f.dw {
		sk := strings.SplitN(k, "\x00", 2)[0]
		if sk == prefix || strings.HasPrefix(sk, prefix+`\`) {
			delete(f.dw, k)
		}
	}
	return nil
}

func (f *fakeRegBackend) notifyShell()     { f.notifyCount++ }
func (f *fakeRegBackend) removeShortcuts() { f.shortcutsRemoved++ }

func TestApplyShellIntegrationInPlaceUpgradeRollbackPreservesOldVersion(t *testing.T) {
	b := newFakeRegBackend()
	instDir := `C:\Users\lin\AppData\Local\Zan`
	noopShortcuts := func(string, bool) error { return nil }
	if err := applyShellIntegration(b, instDir, "0.3.4", 120000, true, noopShortcuts); err != nil {
		t.Fatalf("initial 0.3.4 registration failed: %v", err)
	}

	// 1. Mid-HKCU-write failure during 0.3.4 -> 0.3.5 in-place upgrade.
	b.failWriteSubkey = shellClientKey + `\Capabilities`
	b.failWriteName = "ApplicationName"
	if err := applyShellIntegration(b, instDir, "0.3.5", 130000, true, noopShortcuts); err == nil {
		t.Fatalf("expected injected registration failure")
	}
	b.failWriteSubkey = ""
	b.failWriteName = ""
	if ver, ok := b.readSZ(shellUninstallKey, "DisplayVersion"); !ok || ver != "0.3.4" {
		t.Fatalf("expected rolled-back DisplayVersion=0.3.4 after HKCU fail, got %q (ok=%v)", ver, ok)
	}

	// 2. Cross-step failure: ALL HKCU writes succeed for 0.3.5, then shortcut
	// creation fails -> HKCU MUST STILL roll back to 0.3.4 and NOT delete existing shortcuts!
	failShortcuts := func(string, bool) error { return errors.New("injected shortcut creation failure") }
	if err := applyShellIntegration(b, instDir, "0.3.5", 130000, true, failShortcuts); err == nil {
		t.Fatalf("expected injected shortcut failure")
	}
	if ver, ok := b.readSZ(shellUninstallKey, "DisplayVersion"); !ok || ver != "0.3.4" {
		t.Fatalf("expected rolled-back DisplayVersion=0.3.4 after shortcut fail, got %q (ok=%v)", ver, ok)
	}
	if loc, ok := b.readSZ(shellUninstallKey, "InstallLocation"); !ok || loc != instDir {
		t.Fatalf("expected InstallLocation preserved, got %q (ok=%v)", loc, ok)
	}
	if cmd, ok := b.readSZ(`Software\Classes\`+shellProgIDHTML+`\shell\open\command`, ""); !ok || !strings.Contains(cmd, "ZanLauncher.exe") {
		t.Fatalf("expected ProgID command preserved, got %q (ok=%v)", cmd, ok)
	}
	if b.shortcutsRemoved != 0 {
		t.Fatalf("in-place upgrade rollback must NOT delete existing shortcuts, got %d", b.shortcutsRemoved)
	}
}

func TestRemoveShellRegistrationRetryCleansLeftoverKeysAfterPartialFailure(t *testing.T) {
	b := newFakeRegBackend()
	instDir := `C:\Users\lin\AppData\Local\Zan`
	if err := applyShellIntegration(b, instDir, "0.3.4", 120000, true, nil); err != nil {
		t.Fatalf("registration failed: %v", err)
	}

	// Fail deleting ProgID tree on first uninstall attempt.
	b.failDeleteTree = `Software\Classes\` + shellProgIDHTML
	if err := removeShellRegistration(b, instDir); err == nil {
		t.Fatalf("expected error on partial delete failure")
	}
	// Ownership anchor (Uninstall\Zan\InstallLocation) MUST survive so retry can match it.
	if loc, ok := b.readSZ(shellUninstallKey, "InstallLocation"); !ok || loc != instDir {
		t.Fatalf("expected InstallLocation retained for retry, got %q (ok=%v)", loc, ok)
	}

	// Clear fault and retry uninstall -> EVERY remaining key must be removed.
	b.failDeleteTree = ""
	if err := removeShellRegistration(b, instDir); err != nil {
		t.Fatalf("retry unregister failed: %v", err)
	}
	if len(b.sz) != 0 || len(b.dw) != 0 {
		t.Fatalf("expected zero leftover registry entries after retry, got sz=%v dw=%v", b.sz, b.dw)
	}
}

func TestCrossDirectoryUpgradePartialShortcutWriteRollsBackToPreviousTarget(t *testing.T) {
	tmp := t.TempDir()
	dirA := filepath.Join(tmp, "install-A")
	dirB := filepath.Join(tmp, "install-B")
	smDir := filepath.Join(tmp, "StartMenu", "Zan")
	deskDir := filepath.Join(tmp, "Desktop")
	if err := os.MkdirAll(dirA, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(dirB, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(deskDir, 0o755); err != nil {
		t.Fatal(err)
	}
	oldLauncher := filepath.Join(dirA, "ZanLauncher.exe")
	if err := os.WriteFile(oldLauncher, []byte("launcher-0.3.4"), 0o755); err != nil {
		t.Fatal(err)
	}

	smMain := filepath.Join(smDir, "Zan.lnk")
	smUninst := filepath.Join(smDir, "Uninstall Zan.lnk")
	deskLnk := filepath.Join(deskDir, "Zan.lnk")

	b := newFakeRegBackend()
	makeShortcuts := func(failAtIndex int) func(string, bool) error {
		return func(instDir string, createDesktop bool) error {
			specs := []shortcutSpec{
				{path: smMain, target: filepath.Join(instDir, "ZanLauncher.exe")},
				{path: smUninst, target: filepath.Join(instDir, "Uninstall.exe"), args: "--uninstall"},
			}
			if createDesktop {
				specs = append(specs, shortcutSpec{path: deskLnk, target: filepath.Join(instDir, "ZanLauncher.exe")})
			}
			return applyShortcutsAtomically(specs, func(items []shortcutSpec) error {
				for i, sp := range items {
					if i == failAtIndex {
						return errors.New("injected partial shortcut failure")
					}
					if err := os.WriteFile(sp.path, []byte(sp.target), 0o644); err != nil {
						return err
					}
				}
				return nil
			})
		}
	}

	// 1. Install 0.3.4 to dir A (without desktop shortcut so dir B creates a new one).
	if err := applyShellIntegration(b, dirA, "0.3.4", 120000, false, makeShortcuts(-1)); err != nil {
		t.Fatalf("initial 0.3.4 install to dir A failed: %v", err)
	}

	// 2. Install 0.3.5 to dir B: first shortcut (smMain) is ALREADY overwritten
	// to dirB\ZanLauncher.exe, then second shortcut (smUninst) fails!
	if err := applyShellIntegration(b, dirB, "0.3.5", 130000, true, makeShortcuts(1)); err == nil {
		t.Fatalf("expected injected partial shortcut failure")
	}

	// HKCU must be restored to 0.3.4 @ dirA.
	if ver, ok := b.readSZ(shellUninstallKey, "DisplayVersion"); !ok || ver != "0.3.4" {
		t.Fatalf("expected DisplayVersion=0.3.4, got %q (ok=%v)", ver, ok)
	}
	if loc, ok := b.readSZ(shellUninstallKey, "InstallLocation"); !ok || loc != dirA {
		t.Fatalf("expected InstallLocation=%q, got %q (ok=%v)", dirA, loc, ok)
	}
	// Start Menu main shortcut MUST be restored to existing oldLauncher in dir A!
	gotMain, err := os.ReadFile(smMain)
	if err != nil {
		t.Fatalf("Start Menu shortcut missing after rollback: %v", err)
	}
	if string(gotMain) != oldLauncher {
		t.Fatalf("Start Menu shortcut target = %q, want restored %q", string(gotMain), oldLauncher)
	}
	if _, err := os.Stat(string(gotMain)); err != nil {
		t.Fatalf("restored Start Menu target %q does not exist: %v", string(gotMain), err)
	}
	// Newly requested Desktop shortcut must NOT be left behind.
	if _, err := os.Stat(deskLnk); !os.IsNotExist(err) {
		t.Fatalf("unexpected leftover newly-created Desktop shortcut %q", deskLnk)
	}
}

func TestFreshRegistrationFailureDoesNotDeleteUntouchedShortcutsOrUnreadableFiles(t *testing.T) {
	// 1. Fresh HKCU registration fails on first write with desktopShortcut=false:
	// rollback MUST NOT invoke removeShortcuts() or touch pre-existing links.
	b := newFakeRegBackend()
	b.failWriteSubkey = shellUninstallKey
	b.failWriteName = "DisplayName"
	shortcutCalled := false
	err := applyShellIntegration(b, `C:\Zan`, "0.3.5", 120000, false, func(string, bool) error {
		shortcutCalled = true
		return nil
	})
	if err == nil {
		t.Fatalf("expected injected HKCU registration failure")
	}
	if shortcutCalled {
		t.Fatalf("shortcut callback should not run when HKCU write fails")
	}
	if b.shortcutsRemoved != 0 {
		t.Fatalf("registration rollback must NEVER call removeShortcuts(), got %d", b.shortcutsRemoved)
	}

	// 2. If a target shortcut path fails ReadFile with a non-ErrNotExist error
	// (e.g. a directory / unreadable entry at that path), applyShortcutsAtomically
	// MUST return an error BEFORE invoking applyFn and MUST NOT delete the path.
	tmp := t.TempDir()
	blocker := filepath.Join(tmp, "Zan.lnk")
	if err := os.MkdirAll(blocker, 0o755); err != nil {
		t.Fatal(err)
	}
	applyCalled := false
	err = applyShortcutsAtomically([]shortcutSpec{{path: blocker, target: `C:\Zan\ZanLauncher.exe`}}, func([]shortcutSpec) error {
		applyCalled = true
		return nil
	})
	if err == nil {
		t.Fatalf("expected snapshot error for non-ErrNotExist ReadFile failure")
	}
	if applyCalled {
		t.Fatalf("applyFn must not run when snapshot fails")
	}
	if _, statErr := os.Stat(blocker); statErr != nil {
		t.Fatalf("pre-existing unreadable entry must not be deleted: %v", statErr)
	}
}

func TestIsInstalledUninstallerGuard(t *testing.T) {
	instDir := filepath.Join("tmp", "Zan Install")
	if !isInstalledUninstaller(filepath.Join(instDir, "Uninstall.exe"), instDir) {
		t.Fatalf("expected exact Uninstall.exe in instDir to match")
	}
	if !isInstalledUninstaller(filepath.Join(instDir, "uninstall.EXE"), instDir) {
		t.Fatalf("expected case-insensitive uninstall.EXE in instDir to match")
	}
	if isInstalledUninstaller(filepath.Join("tmp", "Downloads", "Zan-Setup.exe"), instDir) {
		t.Fatalf("external Zan-Setup.exe must not match installed uninstaller")
	}
	if isInstalledUninstaller(filepath.Join(instDir, "sub", "Uninstall.exe"), instDir) {
		t.Fatalf("nested subdirectory Uninstall.exe must not match")
	}
	if isInstalledUninstaller(filepath.Join(instDir, "..", "Other", "Uninstall.exe"), instDir) {
		t.Fatalf("parent traversal Uninstall.exe must not match")
	}
	if isInstalledUninstaller("", instDir) || isInstalledUninstaller(filepath.Join(instDir, "Uninstall.exe"), "") {
		t.Fatalf("empty path must not match")
	}
}

func TestZanSetupHasZeroPowerShellOrScriptHostCalls(t *testing.T) {
	entries, err := os.ReadDir(".")
	if err != nil {
		t.Fatal(err)
	}
	forbidden := []string{"powershell.exe", "-EncodedCommand", "WScript.Shell", "encodePowerShellUTF16"}
	for _, e := range entries {
		name := e.Name()
		if !strings.HasSuffix(name, ".go") || strings.HasSuffix(name, "_test.go") {
			continue
		}
		raw, err := os.ReadFile(name)
		if err != nil {
			t.Fatal(err)
		}
		text := strings.ToLower(string(raw))
		for _, tok := range forbidden {
			if strings.Contains(text, strings.ToLower(tok)) {
				t.Fatalf("production installer file %s must not invoke or reference %q (blocked by AV/HIPS such as Huorong)", name, tok)
			}
		}
	}
}
