package platform

import (
	"bytes"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

type fakeLegacyBackend struct {
	hkcu         map[string]map[string]string
	shortcuts    map[string]string
	shortcutErrs map[string]error
	inUseDirs    map[string]bool
	inUseExes    map[string]bool
	shellNotes   int
}

func newFakeLegacyBackend() *fakeLegacyBackend {
	return &fakeLegacyBackend{
		hkcu:         map[string]map[string]string{},
		shortcuts:    map[string]string{},
		shortcutErrs: map[string]error{},
		inUseDirs:    map[string]bool{},
		inUseExes:    map[string]bool{},
	}
}

func (f *fakeLegacyBackend) setSZ(subkey, name, val string) {
	k := strings.ToLower(subkey)
	if f.hkcu[k] == nil {
		f.hkcu[k] = map[string]string{}
	}
	f.hkcu[k][strings.ToLower(name)] = val
}

func (f *fakeLegacyBackend) readHKCUSZ(subkey, name string) (string, bool) {
	m := f.hkcu[strings.ToLower(subkey)]
	if m == nil {
		return "", false
	}
	v, ok := m[strings.ToLower(name)]
	return v, ok
}

func (f *fakeLegacyBackend) deleteHKCUValue(subkey, name string) error {
	if m := f.hkcu[strings.ToLower(subkey)]; m != nil {
		delete(m, strings.ToLower(name))
	}
	return nil
}

func (f *fakeLegacyBackend) deleteHKCUTree(subkey string) error {
	prefix := strings.ToLower(subkey)
	for k := range f.hkcu {
		if k == prefix || strings.HasPrefix(k, prefix+`\`) {
			delete(f.hkcu, k)
		}
	}
	return nil
}

func (f *fakeLegacyBackend) readShortcutTarget(lnkPath string) (string, error) {
	if err := f.shortcutErrs[normWinPath(lnkPath)]; err != nil {
		return "", err
	}
	if v, ok := f.shortcuts[normWinPath(lnkPath)]; ok {
		return v, nil
	}
	return "", os.ErrNotExist
}

func (f *fakeLegacyBackend) appDirInUse(dir string) bool { return f.inUseDirs[normWinPath(dir)] }
func (f *fakeLegacyBackend) exeInUse(path string) bool   { return f.inUseExes[normWinPath(path)] }
func (f *fakeLegacyBackend) notifyShell()                { f.shellNotes++ }

func makeLegacyTestEnv(t *testing.T) (legacyCleanupPaths, string, []byte) {
	t.Helper()
	root := t.TempDir()
	profile := filepath.Join(root, "UserProfile")
	local := filepath.Join(profile, "AppData", "Local")
	desktop := filepath.Join(profile, "Desktop")
	programs := filepath.Join(profile, "AppData", "Roaming", "Microsoft", "Windows", "Start Menu", "Programs")
	userData := filepath.Join(local, "Zan", "User Data")
	prefsDir := filepath.Join(userData, "Default")
	for _, d := range []string{filepath.Join(local, "Programs"), desktop, programs, prefsDir} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	prefsBytes := []byte("{\"profile\":{\"name\":\"Test\"},\"sentinel\":\"KEEP_BYTES_987654321\"}\n")
	prefsPath := filepath.Join(prefsDir, "Preferences")
	if err := os.WriteFile(prefsPath, prefsBytes, 0o644); err != nil {
		t.Fatal(err)
	}
	p := legacyCleanupPaths{
		ProfileDir:         profile,
		LocalAppData:       local,
		LegacyDir:          filepath.Join(local, "Programs", "Zan"),
		DesktopDir:         desktop,
		ProgramsDir:        programs,
		UserDataDir:        userData,
		MachineInstallRoot: filepath.Join(root, "Program Files", "Zan"),
	}
	return p, prefsPath, prefsBytes
}

func TestLegacyPerUserCleanupFullAndPreservesUnrelatedAndUserData(t *testing.T) {
	p, prefsPath, prefsBytes := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	// Seed legacy versioned-v1 install + unrelated sibling notes.txt
	appDir := filepath.Join(p.LegacyDir, "app-0.4.5", "locales")
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	for name, content := range map[string]string{
		".zan-installed":             "zan=0.4.5\r\nlayout=versioned-v1\r\n",
		"current.json":               `{"version":"0.4.5","appDir":"app-0.4.5"}`,
		"ZanLauncher.exe":            "stub",
		"Uninstall.exe":              "stub",
		"notes.txt":                  "keep-unrelated-user-file",
		"app-0.4.5/chrome.exe":       "stub",
		"app-0.4.5/locales/en-US.pk": "stub",
	} {
		if err := os.WriteFile(filepath.Join(p.LegacyDir, filepath.FromSlash(name)), []byte(content), 0o644); err != nil {
			t.Fatal(err)
		}
	}

	// Shortcuts: legacy Start Menu shortcuts + Desktop shortcut pointing to EXTERNAL app (must survive!)
	smDir := filepath.Join(p.ProgramsDir, "Zan")
	if err := os.MkdirAll(smDir, 0o755); err != nil {
		t.Fatal(err)
	}
	smLnk := filepath.Join(smDir, "Zan.lnk")
	smUninst := filepath.Join(smDir, "Uninstall Zan.lnk")
	deskLnk := filepath.Join(p.DesktopDir, "Zan.lnk")
	for _, f := range []string{smLnk, smUninst, deskLnk} {
		if err := os.WriteFile(f, []byte("lnk"), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	b.shortcuts[normWinPath(smLnk)] = filepath.Join(p.LegacyDir, "ZanLauncher.exe")
	b.shortcuts[normWinPath(smUninst)] = filepath.Join(p.LegacyDir, "Uninstall.exe")
	b.shortcuts[normWinPath(deskLnk)] = filepath.Join(p.MachineInstallRoot, "ZanLauncher.exe") // points outside LegacyDir

	// HKCU keys pointing to LegacyDir
	b.setSZ(legacyUninstallKey, "DisplayName", "Zan")
	b.setSZ(legacyUninstallKey, "InstallLocation", p.LegacyDir)
	b.setSZ(legacyClientKey+`\shell\open\command`, "", `"`+filepath.Join(p.LegacyDir, "ZanLauncher.exe")+`"`)
	b.setSZ(legacyProgIDKey+`\shell\open\command`, "", `"`+filepath.Join(p.LegacyDir, "ZanLauncher.exe")+`" --single-argument %1`)
	b.setSZ(legacyRegAppsKey, "Zan", legacyCapVal)

	cleanupLegacyPerUserWithBackend(p, b)

	// Owned payloads & marker & lock removed
	for _, gone := range []string{"app-0.4.5", "ZanLauncher.exe", "Uninstall.exe", "current.json", ".zan-installed", ".install.lock"} {
		if _, err := os.Lstat(filepath.Join(p.LegacyDir, gone)); !os.IsNotExist(err) {
			t.Fatalf("expected %s to be removed", gone)
		}
	}
	// Unrelated sibling file MUST survive
	if got, err := os.ReadFile(filepath.Join(p.LegacyDir, "notes.txt")); err != nil || string(got) != "keep-unrelated-user-file" {
		t.Fatalf("unrelated notes.txt must survive, got %q err=%v", got, err)
	}
	// Legacy Start Menu shortcuts removed, external Desktop shortcut MUST survive
	if _, err := os.Lstat(smLnk); !os.IsNotExist(err) {
		t.Fatalf("legacy Start Menu Zan.lnk should be removed")
	}
	if _, err := os.Lstat(smDir); !os.IsNotExist(err) {
		t.Fatalf("empty Start Menu Zan dir should be removed")
	}
	if _, err := os.Lstat(deskLnk); err != nil {
		t.Fatalf("Desktop Zan.lnk pointing outside LegacyDir must survive: %v", err)
	}
	// All owned HKCU keys removed
	for _, k := range []string{legacyUninstallKey, legacyClientKey + `\shell\open\command`, legacyProgIDKey + `\shell\open\command`} {
		if _, ok := b.readHKCUSZ(k, ""); ok {
			t.Fatalf("HKCU key %s should be removed", k)
		}
	}
	if _, ok := b.readHKCUSZ(legacyRegAppsKey, "Zan"); ok {
		t.Fatalf("HKCU RegisteredApplications\\Zan should be removed")
	}
	if b.shellNotes != 1 {
		t.Fatalf("expected 1 shell notify, got %d", b.shellNotes)
	}
	// User Data byte-for-byte intact
	gotPrefs, err := os.ReadFile(prefsPath)
	if err != nil || !bytes.Equal(gotPrefs, prefsBytes) {
		t.Fatalf("User Data Preferences altered: err=%v", err)
	}
}

func TestLegacyPerUserCleanupRejectsUnmarkedAndMachineLayoutAndForeignHKCU(t *testing.T) {
	p, prefsPath, prefsBytes := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	// 1. Directory with ZanLauncher.exe + current.json but NO .zan-installed must be untouched
	if err := os.MkdirAll(p.LegacyDir, 0o755); err != nil {
		t.Fatal(err)
	}
	_ = os.WriteFile(filepath.Join(p.LegacyDir, "ZanLauncher.exe"), []byte("x"), 0o644)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, "current.json"), []byte(`{"version":"0.4.5","appDir":"app-0.4.5"}`), 0o644)
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(filepath.Join(p.LegacyDir, "ZanLauncher.exe")); err != nil {
		t.Fatalf("unmarked dir must not be cleaned")
	}

	// 2. Machine layout marker inside LegacyDir must be rejected
	_ = os.WriteFile(filepath.Join(p.LegacyDir, ".zan-installed"), []byte("zan=0.4.8\r\nlayout=machine-application-v1\r\n"), 0o644)
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(filepath.Join(p.LegacyDir, "ZanLauncher.exe")); err != nil {
		t.Fatalf("machine-layout marker dir must not be cleaned")
	}

	// 3. Forged HKCU InstallLocation pointing to external dir must NEVER be deleted
	_ = os.RemoveAll(p.LegacyDir)
	externalDir := filepath.Join(t.TempDir(), "OtherApp")
	_ = os.MkdirAll(externalDir, 0o755)
	_ = os.WriteFile(filepath.Join(externalDir, "canary.txt"), []byte("keep"), 0o644)
	b.setSZ(legacyUninstallKey, "DisplayName", "Zan")
	b.setSZ(legacyUninstallKey, "InstallLocation", externalDir)
	b.setSZ(legacyClientKey+`\shell\open\command`, "", `"`+filepath.Join(externalDir, "ZanLauncher.exe")+`"`)
	b.setSZ(legacyRegAppsKey, "Zan", legacyCapVal)
	cleanupLegacyPerUserWithBackend(p, b)

	if _, err := os.Lstat(filepath.Join(externalDir, "canary.txt")); err != nil {
		t.Fatalf("external canary must survive")
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); !ok {
		t.Fatalf("foreign HKCU Uninstall must survive")
	}
	if _, ok := b.readHKCUSZ(legacyRegAppsKey, "Zan"); !ok {
		t.Fatalf("RegisteredApplications must survive while foreign client key exists")
	}
	if got, _ := os.ReadFile(prefsPath); !bytes.Equal(got, prefsBytes) {
		t.Fatalf("User Data altered")
	}
}

func TestLegacyPerUserCleanupSymlinkPreservesRetryMarkerAndHKCU(t *testing.T) {
	if runtime.GOOS == "windows" {
		// Real Windows junction protection is covered by T13c in test-win-machine-installer.ps1.
		t.Skip("symlink creation requires privilege on Windows; covered by mklink /J E2E")
	}
	p, _, _ := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	canaryDir := filepath.Join(t.TempDir(), "canary")
	_ = os.MkdirAll(canaryDir, 0o755)
	canaryFile := filepath.Join(canaryDir, "keep.txt")
	_ = os.WriteFile(canaryFile, []byte("do-not-delete"), 0o644)

	_ = os.MkdirAll(filepath.Join(p.LegacyDir, "app-0.4.5"), 0o755)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, ".zan-installed"), []byte("zan=0.4.5\nlayout=versioned-v1\n"), 0o644)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, "Uninstall.exe"), []byte("u"), 0o644)
	if err := os.Symlink(canaryDir, filepath.Join(p.LegacyDir, "app-0.4.5", "link")); err != nil {
		t.Fatal(err)
	}
	b.setSZ(legacyUninstallKey, "InstallLocation", p.LegacyDir)

	// First run: nested symlink blocks payload removal -> preserve .zan-installed, Uninstall.exe, HKCU Uninstall
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(canaryFile); err != nil {
		t.Fatalf("symlink target canary must survive")
	}
	for _, keep := range []string{".zan-installed", "Uninstall.exe"} {
		if _, err := os.Lstat(filepath.Join(p.LegacyDir, keep)); err != nil {
			t.Fatalf("%s must be preserved for retry when payload cleanup incomplete", keep)
		}
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); !ok {
		t.Fatalf("HKCU Uninstall must be preserved for retry when payload cleanup incomplete")
	}

	// Remove symlink and retry -> converges cleanly
	_ = os.Remove(filepath.Join(p.LegacyDir, "app-0.4.5", "link"))
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(p.LegacyDir); !os.IsNotExist(err) {
		t.Fatalf("expected empty LegacyDir to be removed on retry")
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); ok {
		t.Fatalf("expected HKCU Uninstall to be removed on retry")
	}
}

func TestLegacyPerUserCleanupSkipsEntirelyWhenAppDirOrLauncherInUse(t *testing.T) {
	p, _, _ := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	appDir := filepath.Join(p.LegacyDir, "app-0.4.5")
	_ = os.MkdirAll(filepath.Join(appDir, "locales"), 0o755)
	for rel, body := range map[string]string{
		".zan-installed":              "zan=0.4.5\nlayout=versioned-v1\n",
		"current.json":                `{"version":"0.4.5","appDir":"app-0.4.5"}`,
		"ZanLauncher.exe":             "stub",
		"Uninstall.exe":               "stub",
		"app-0.4.5/chrome.exe":        "stub",
		"app-0.4.5/locales/en-US.pak": "stub",
	} {
		_ = os.WriteFile(filepath.Join(p.LegacyDir, filepath.FromSlash(rel)), []byte(body), 0o644)
	}
	smDir := filepath.Join(p.ProgramsDir, "Zan")
	_ = os.MkdirAll(smDir, 0o755)
	smLnk := filepath.Join(smDir, "Zan.lnk")
	_ = os.WriteFile(smLnk, []byte("lnk"), 0o644)
	b.shortcuts[normWinPath(smLnk)] = filepath.Join(p.LegacyDir, "ZanLauncher.exe")
	b.setSZ(legacyUninstallKey, "InstallLocation", p.LegacyDir)

	assertAllIntact := func(stage string) {
		t.Helper()
		for _, rel := range []string{"app-0.4.5/chrome.exe", "app-0.4.5/locales/en-US.pak", "ZanLauncher.exe", "current.json", ".zan-installed", "Uninstall.exe"} {
			if _, err := os.Lstat(filepath.Join(p.LegacyDir, filepath.FromSlash(rel))); err != nil {
				t.Fatalf("%s: expected %s intact: %v", stage, rel, err)
			}
		}
		if _, err := os.Lstat(smLnk); err != nil {
			t.Fatalf("%s: expected shortcut intact: %v", stage, err)
		}
		if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); !ok {
			t.Fatalf("%s: expected HKCU Uninstall intact", stage)
		}
	}

	b.inUseDirs[normWinPath(appDir)] = true
	cleanupLegacyPerUserWithBackend(p, b)
	assertAllIntact("app-dir-in-use")

	delete(b.inUseDirs, normWinPath(appDir))
	b.inUseExes[normWinPath(filepath.Join(p.LegacyDir, "ZanLauncher.exe"))] = true
	cleanupLegacyPerUserWithBackend(p, b)
	assertAllIntact("root-launcher-in-use")

	delete(b.inUseExes, normWinPath(filepath.Join(p.LegacyDir, "ZanLauncher.exe")))
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(p.LegacyDir); !os.IsNotExist(err) {
		t.Fatalf("expected LegacyDir removed once idle")
	}
	if _, err := os.Lstat(smLnk); !os.IsNotExist(err) {
		t.Fatalf("expected shortcut removed once idle")
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); ok {
		t.Fatalf("expected HKCU Uninstall removed once idle")
	}
}

func TestLegacyPerUserCleanupOrphanedShortcutsAndExactTargetMatch(t *testing.T) {
	p, _, _ := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	// No LegacyDir and no HKCU Uninstall key — only orphaned Start Menu shortcuts + unrelated target inside LegacyDir
	smDir := filepath.Join(p.ProgramsDir, "Zan")
	_ = os.MkdirAll(smDir, 0o755)
	smLnk := filepath.Join(smDir, "Zan.lnk")
	smUninst := filepath.Join(smDir, "Uninstall Zan.lnk")
	deskLnk := filepath.Join(p.DesktopDir, "Zan.lnk")
	for _, f := range []string{smLnk, smUninst, deskLnk} {
		_ = os.WriteFile(f, []byte("lnk"), 0o644)
	}
	b.shortcuts[normWinPath(smLnk)] = filepath.Join(p.LegacyDir, "ZanLauncher.exe")
	b.shortcuts[normWinPath(smUninst)] = filepath.Join(p.LegacyDir, "Uninstall.exe")
	b.shortcuts[normWinPath(deskLnk)] = filepath.Join(p.LegacyDir, "notes.txt")
	b.setSZ(legacyClientKey+`\shell\open\command`, "", `"`+filepath.Join(p.LegacyDir, "notes.txt")+`"`)

	cleanupLegacyPerUserWithBackend(p, b)

	if _, err := os.Lstat(smLnk); !os.IsNotExist(err) {
		t.Fatalf("orphaned Start Menu Zan.lnk should be removed")
	}
	if _, err := os.Lstat(smUninst); !os.IsNotExist(err) {
		t.Fatalf("orphaned Start Menu Uninstall Zan.lnk should be removed")
	}
	if _, err := os.Lstat(smDir); !os.IsNotExist(err) {
		t.Fatalf("empty Start Menu Zan dir should be removed")
	}
	if _, err := os.Lstat(deskLnk); err != nil {
		t.Fatalf("shortcut pointing to non-launcher file inside LegacyDir must survive: %v", err)
	}
	if _, ok := b.readHKCUSZ(legacyClientKey+`\shell\open\command`, ""); !ok {
		t.Fatalf("HKCU client command pointing to non-launcher file inside LegacyDir must survive")
	}
}

func TestLegacyPerUserCleanupTransientShortcutReadFailureRetries(t *testing.T) {
	p, _, _ := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	_ = os.MkdirAll(filepath.Join(p.LegacyDir, "app-0.4.5"), 0o755)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, ".zan-installed"), []byte("zan=0.4.5\nlayout=versioned-v1\n"), 0o644)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, "ZanLauncher.exe"), []byte("stub"), 0o644)
	smDir := filepath.Join(p.ProgramsDir, "Zan")
	_ = os.MkdirAll(smDir, 0o755)
	smLnk := filepath.Join(smDir, "Zan.lnk")
	_ = os.WriteFile(smLnk, []byte("lnk"), 0o644)
	b.shortcuts[normWinPath(smLnk)] = filepath.Join(p.LegacyDir, "ZanLauncher.exe")
	b.shortcutErrs[normWinPath(smLnk)] = errors.New("transient COM error")
	b.setSZ(legacyUninstallKey, "InstallLocation", p.LegacyDir)

	// Run 1: payload & HKCU cleaned, shortcut read fails transiently so shortcut remains
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(p.LegacyDir); !os.IsNotExist(err) {
		t.Fatalf("expected LegacyDir removed on run 1")
	}
	if _, err := os.Lstat(smLnk); err != nil {
		t.Fatalf("expected shortcut preserved during transient read error")
	}

	// Run 2: transient error clears -> orphaned shortcut & Start Menu dir converge cleanly
	delete(b.shortcutErrs, normWinPath(smLnk))
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(smLnk); !os.IsNotExist(err) {
		t.Fatalf("expected shortcut removed on retry")
	}
	if _, err := os.Lstat(smDir); !os.IsNotExist(err) {
		t.Fatalf("expected empty Start Menu dir removed on retry")
	}
}

func TestLegacyPerUserCleanupPreservesLiveUnmarkedEntriesUntilTargetMissing(t *testing.T) {
	p, _, _ := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	// Unmarked LegacyDir containing a live chrome.exe (e.g. user portable browser or damaged marker)
	_ = os.MkdirAll(p.LegacyDir, 0o755)
	chromeExe := filepath.Join(p.LegacyDir, "chrome.exe")
	_ = os.WriteFile(chromeExe, []byte("live-binary"), 0o644)
	deskLnk := filepath.Join(p.DesktopDir, "Zan.lnk")
	_ = os.WriteFile(deskLnk, []byte("lnk"), 0o644)
	b.shortcuts[normWinPath(deskLnk)] = chromeExe
	b.setSZ(legacyClientKey+`\shell\open\command`, "", `"`+chromeExe+`"`)
	b.setSZ(legacyProgIDKey+`\shell\open\command`, "", `"`+chromeExe+`" --single-argument %1`)
	b.setSZ(legacyRegAppsKey, "Zan", legacyCapVal)
	b.setSZ(legacyUninstallKey, "InstallLocation", p.LegacyDir)

	// Run 1: target exists without marker -> target, shortcut, and all HKCU entries MUST survive
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(chromeExe); err != nil {
		t.Fatalf("unmarked chrome.exe must survive: %v", err)
	}
	if _, err := os.Lstat(deskLnk); err != nil {
		t.Fatalf("shortcut pointing to live unmarked chrome.exe must survive: %v", err)
	}
	if _, ok := b.readHKCUSZ(legacyClientKey+`\shell\open\command`, ""); !ok {
		t.Fatalf("HKCU client command pointing to live unmarked chrome.exe must survive")
	}
	if _, ok := b.readHKCUSZ(legacyProgIDKey+`\shell\open\command`, ""); !ok {
		t.Fatalf("HKCU ProgID command pointing to live unmarked chrome.exe must survive")
	}
	if _, ok := b.readHKCUSZ(legacyRegAppsKey, "Zan"); !ok {
		t.Fatalf("HKCU RegisteredApplications must survive")
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); !ok {
		t.Fatalf("HKCU Uninstall must survive while unmarked live binary exists")
	}

	// Run 2: remove the target binary so entries become genuinely dangling -> cleaned cleanly
	_ = os.Remove(chromeExe)
	cleanupLegacyPerUserWithBackend(p, b)
	if _, err := os.Lstat(deskLnk); !os.IsNotExist(err) {
		t.Fatalf("dangling shortcut after target removal should be cleaned")
	}
	if _, ok := b.readHKCUSZ(legacyClientKey+`\shell\open\command`, ""); ok {
		t.Fatalf("dangling HKCU client command should be cleaned")
	}
	if _, ok := b.readHKCUSZ(legacyProgIDKey+`\shell\open\command`, ""); ok {
		t.Fatalf("dangling HKCU ProgID command should be cleaned")
	}
	if _, ok := b.readHKCUSZ(legacyRegAppsKey, "Zan"); ok {
		t.Fatalf("dangling HKCU RegisteredApplications should be cleaned")
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); ok {
		t.Fatalf("dangling HKCU Uninstall should be cleaned once all legacy targets are missing")
	}
}

func TestLegacyPerUserCleanupPreservesLiveRootChromeEvenAfterOwnedPayloadCleaned(t *testing.T) {
	p, _, _ := makeLegacyTestEnv(t)
	b := newFakeLegacyBackend()

	// Mixed dir: valid versioned-v1 marker owning app-0.4.5, PLUS an independent root chrome.exe
	_ = os.MkdirAll(filepath.Join(p.LegacyDir, "app-0.4.5"), 0o755)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, ".zan-installed"), []byte("zan=0.4.5\nlayout=versioned-v1\n"), 0o644)
	_ = os.WriteFile(filepath.Join(p.LegacyDir, "app-0.4.5", "chrome.exe"), []byte("owned"), 0o644)
	rootChrome := filepath.Join(p.LegacyDir, "chrome.exe")
	_ = os.WriteFile(rootChrome, []byte("independent-root-chrome"), 0o644)

	deskLnk := filepath.Join(p.DesktopDir, "Zan.lnk")
	_ = os.WriteFile(deskLnk, []byte("lnk"), 0o644)
	b.shortcuts[normWinPath(deskLnk)] = rootChrome
	b.setSZ(legacyClientKey+`\shell\open\command`, "", `"`+rootChrome+`"`)
	b.setSZ(legacyProgIDKey+`\shell\open\command`, "", `"`+rootChrome+`" --single-argument %1`)
	b.setSZ(legacyRegAppsKey, "Zan", legacyCapVal)
	b.setSZ(legacyUninstallKey, "InstallLocation", p.LegacyDir)

	cleanupLegacyPerUserWithBackend(p, b)

	// Owned app-0.4.5 & marker removed, but independent root chrome.exe AND all entries pointing to it MUST survive
	if _, err := os.Lstat(filepath.Join(p.LegacyDir, "app-0.4.5")); !os.IsNotExist(err) {
		t.Fatalf("owned app-0.4.5 should be removed")
	}
	if _, err := os.Lstat(rootChrome); err != nil {
		t.Fatalf("independent root chrome.exe must survive: %v", err)
	}
	if _, err := os.Lstat(deskLnk); err != nil {
		t.Fatalf("shortcut pointing to surviving root chrome.exe must survive: %v", err)
	}
	if _, ok := b.readHKCUSZ(legacyClientKey+`\shell\open\command`, ""); !ok {
		t.Fatalf("HKCU client command pointing to surviving root chrome.exe must survive")
	}
	if _, ok := b.readHKCUSZ(legacyProgIDKey+`\shell\open\command`, ""); !ok {
		t.Fatalf("HKCU ProgID command pointing to surviving root chrome.exe must survive")
	}
	if _, ok := b.readHKCUSZ(legacyRegAppsKey, "Zan"); !ok {
		t.Fatalf("HKCU RegisteredApplications must survive")
	}
	if _, ok := b.readHKCUSZ(legacyUninstallKey, "InstallLocation"); !ok {
		t.Fatalf("HKCU Uninstall must survive while root chrome.exe still exists")
	}
}
