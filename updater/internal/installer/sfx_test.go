package installer

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func buildTestStage(t *testing.T, dir, marker string) {
	t.Helper()
	for rel, content := range map[string]string{
		"chrome.exe":             "fake-chromium-binary-" + marker,
		"ZanLauncher.exe":        "fake-launcher-" + marker,
		"zan.ico":                "fake-ico-" + marker,
		"zan-shell/index.html":   "<html>Zan " + marker + "</html>",
		"159.0.8154.59.manifest": "<assembly/>",
	} {
		full := filepath.Join(dir, rel)
		if err := os.MkdirAll(filepath.Dir(full), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(full, []byte(content), 0o644); err != nil {
			t.Fatal(err)
		}
	}
}

func TestValidateVersionRejectsUnsafeInputs(t *testing.T) {
	for _, good := range []string{"0.3.4", "1.0.0-rc1", "2026.12.08_1"} {
		if err := ValidateVersion(good); err != nil {
			t.Fatalf("expected valid version %q, got %v", good, err)
		}
	}
	for _, bad := range []string{
		"", "../evil", "0.3.4/x", `0.3.4\x`, "0.3.4..", "0.3.4.", "CON", "NUL.1",
		"COM1", ".hidden", "0.3.4:stream", strings.Repeat("a", 33),
	} {
		if err := ValidateVersion(bad); err == nil {
			t.Fatalf("expected invalid version %q to be rejected", bad)
		}
	}
}

func TestSFXPackEmbeddedUICrossVersionUpgradeRollbackUninstall(t *testing.T) {
	tmp := t.TempDir()

	stubPath := filepath.Join(tmp, "stub.exe")
	stubContent := []byte("MZ-ZAN-SETUP-STUB-0123456789ABCDEF")
	if err := os.WriteFile(stubPath, stubContent, 0o755); err != nil {
		t.Fatal(err)
	}
	uiPath := filepath.Join(tmp, "zan-setup-ui.exe")
	uiContent := []byte("MZ-ZAN-PION-INVAR-UI-BINARY-PAYLOAD-0123456789")
	if err := os.WriteFile(uiPath, uiContent, 0o755); err != nil {
		t.Fatal(err)
	}

	stage34 := filepath.Join(tmp, "stage-0.3.4")
	buildTestStage(t, stage34, "0.3.4")
	sfx34 := filepath.Join(tmp, "Zan-Setup-0.3.4-win32-x64.exe")
	tr34, err := PackSFX(stubPath, uiPath, stage34, "0.3.4", sfx34)
	if err != nil {
		t.Fatalf("PackSFX 0.3.4 failed: %v", err)
	}
	if tr34.Version != "0.3.4" || tr34.UIOffset != uint64(len(stubContent)) || tr34.UISize == 0 {
		t.Fatalf("unexpected trailer: %+v", tr34)
	}

	readTr34, err := ReadTrailer(sfx34)
	if err != nil {
		t.Fatalf("ReadTrailer failed: %v", err)
	}
	if readTr34 != tr34 {
		t.Fatalf("trailer round-trip mismatch: got %+v want %+v", readTr34, tr34)
	}

	// Verify embedded UI extraction and byte-exact integrity.
	extractedUI, uiTmpDir, err := ExtractEmbeddedUI(sfx34, readTr34)
	if err != nil {
		t.Fatalf("ExtractEmbeddedUI failed: %v", err)
	}
	defer os.RemoveAll(uiTmpDir)
	gotUI, err := os.ReadFile(extractedUI)
	if err != nil || string(gotUI) != string(uiContent) {
		t.Fatalf("extracted UI mismatch: err=%v len=%d", err, len(gotUI))
	}

	// Tampered embedded UI must fail SHA-256 check.
	tamperedUIExe := filepath.Join(tmp, "tampered-ui.exe")
	rawBytes, _ := os.ReadFile(sfx34)
	rawBytes[tr34.UIOffset+2] ^= 0xFF
	_ = os.WriteFile(tamperedUIExe, rawBytes, 0o755)
	if _, _, err := ExtractEmbeddedUI(tamperedUIExe, readTr34); err == nil {
		t.Fatalf("expected tampered embedded UI to fail")
	}

	// Guard: refuse installing into a non-empty non-Zan directory.
	foreignDir := filepath.Join(tmp, "foreign")
	_ = os.MkdirAll(foreignDir, 0o755)
	_ = os.WriteFile(filepath.Join(foreignDir, "user.txt"), []byte("keep"), 0o644)
	if _, err := WriteVersionedInstall(sfx34, readTr34, foreignDir, nil, nil); err == nil {
		t.Fatalf("expected WriteVersionedInstall to refuse non-empty non-Zan directory")
	}

	// Fresh install failure (PreActivate error) must leave directory clean for retry!
	retryDir := filepath.Join(tmp, "ZanRetry")
	_, err = WriteVersionedInstall(sfx34, readTr34, retryDir, nil, &InstallHooks{
		PreActivate: func(_ string) error { return errors.New("simulated ACL failure") },
	})
	if err == nil || !strings.Contains(err.Error(), "simulated ACL failure") {
		t.Fatalf("expected PreActivate failure, got %v", err)
	}
	if _, err := WriteVersionedInstall(sfx34, readTr34, retryDir, nil, nil); err != nil {
		t.Fatalf("retry after fresh failure should succeed cleanly, got %v", err)
	}

	// Clean install 0.3.4 into instDir.
	instDir := filepath.Join(tmp, "Zan")
	var lastPct int
	appDir, err := WriteVersionedInstall(sfx34, readTr34, instDir, func(_ string, pct int) {
		if pct < lastPct {
			t.Errorf("progress regressed from %d to %d", lastPct, pct)
		}
		lastPct = pct
	}, &InstallHooks{DesktopShortcut: true})
	if err != nil {
		t.Fatalf("WriteVersionedInstall 0.3.4 failed: %v", err)
	}
	if appDir != filepath.Join(instDir, "app-0.3.4") {
		t.Fatalf("unexpected appDir %s", appDir)
	}

	// Uninstall.exe must be stub-only (exact stub size, neither UI nor payload).
	uninstBytes, err := os.ReadFile(filepath.Join(instDir, "Uninstall.exe"))
	if err != nil {
		t.Fatal(err)
	}
	if string(uninstBytes) != string(stubContent) {
		t.Fatalf("Uninstall.exe should be stub-only (got %d want %d)", len(uninstBytes), len(stubContent))
	}
	if _, err := ReadTrailer(filepath.Join(instDir, "Uninstall.exe")); err == nil {
		t.Fatalf("Uninstall.exe stub should not contain a trailer")
	}

	// Cross-version upgrade 0.3.4 -> 0.3.5.
	stage35 := filepath.Join(tmp, "stage-0.3.5")
	buildTestStage(t, stage35, "0.3.5")
	sfx35 := filepath.Join(tmp, "Zan-Setup-0.3.5-win32-x64.exe")
	tr35, err := PackSFX(stubPath, uiPath, stage35, "0.3.5", sfx35)
	if err != nil {
		t.Fatalf("PackSFX 0.3.5 failed: %v", err)
	}

	// Failed upgrade rollback: PostActivate error MUST restore 0.3.4 completely.
	_, err = WriteVersionedInstall(sfx35, tr35, instDir, nil, &InstallHooks{
		PostActivate: func(_, _ string) error { return errors.New("simulated registry write failure") },
	})
	if err == nil || !strings.Contains(err.Error(), "simulated registry write failure") {
		t.Fatalf("expected PostActivate failure, got %v", err)
	}
	var ptr CurrentPointer
	rawPtr, _ := os.ReadFile(filepath.Join(instDir, "current.json"))
	_ = json.Unmarshal(rawPtr, &ptr)
	if ptr.Version != "0.3.4" || ptr.AppDir != "app-0.3.4" {
		t.Fatalf("rollback failed: current.json is %+v, want 0.3.4", ptr)
	}
	gotLauncher, _ := os.ReadFile(filepath.Join(instDir, "ZanLauncher.exe"))
	if string(gotLauncher) != "fake-launcher-0.3.4" {
		t.Fatalf("rollback failed: ZanLauncher.exe is %q", string(gotLauncher))
	}
	if _, err := os.Stat(filepath.Join(instDir, "app-0.3.5")); !os.IsNotExist(err) {
		t.Fatalf("rollback failed: app-0.3.5 should not remain")
	}

	// Successful cross-version upgrade 0.3.4 -> 0.3.5.
	if _, err := WriteVersionedInstall(sfx35, tr35, instDir, nil, nil); err != nil {
		t.Fatalf("upgrade 0.3.4 -> 0.3.5 failed: %v", err)
	}
	rawPtr, _ = os.ReadFile(filepath.Join(instDir, "current.json"))
	_ = json.Unmarshal(rawPtr, &ptr)
	if ptr.Version != "0.3.5" || ptr.AppDir != "app-0.3.5" {
		t.Fatalf("upgrade current.json mismatch: %+v", ptr)
	}

	// Tampered payload must fail integrity check specifically.
	tamperedPayload := filepath.Join(tmp, "tampered-payload.exe")
	raw35, _ := os.ReadFile(sfx35)
	raw35[int(tr35.PayloadOffset)+len(raw35[tr35.PayloadOffset:])/2] ^= 0xFF
	_ = os.WriteFile(tamperedPayload, raw35, 0o755)
	if _, err := WriteVersionedInstall(tamperedPayload, tr35, filepath.Join(tmp, "ZanBad"), nil, nil); err == nil {
		t.Fatalf("expected tampered payload to fail")
	} else if !strings.Contains(err.Error(), "SHA-256") && !strings.Contains(err.Error(), "tar") && !strings.Contains(err.Error(), "corrupt") && !strings.Contains(err.Error(), "zstd") && !strings.Contains(err.Error(), "invalid") && !strings.Contains(err.Error(), "unexpected") {
		t.Fatalf("unexpected error for tampered payload: %v", err)
	}

	// Create a user-owned folder with `app-` prefix NOT in manifest: uninstall MUST preserve it!
	userFolder := filepath.Join(instDir, "app-user-notes")
	_ = os.MkdirAll(userFolder, 0o755)
	_ = os.WriteFile(filepath.Join(userFolder, "keep.txt"), []byte("user-data"), 0o644)

	if err := CleanupOwnedFiles(instDir); err != nil {
		t.Fatalf("CleanupOwnedFiles failed: %v", err)
	}
	for _, removed := range []string{"app-0.3.4", "app-0.3.5", "ZanLauncher.exe", "current.json", MarkerFile} {
		if _, err := os.Stat(filepath.Join(instDir, removed)); !os.IsNotExist(err) {
			t.Fatalf("expected %s to be removed on uninstall", removed)
		}
	}
	if got, err := os.ReadFile(filepath.Join(userFolder, "keep.txt")); err != nil || string(got) != "user-data" {
		t.Fatalf("uninstall should NOT delete unowned app-user-notes folder: err=%v", err)
	}

	// Legacy NSIS 0.3.3 layout -> SFX 0.3.4 upgrade -> direct uninstall removes BOTH app-0.3.3 and app-0.3.4.
	nsisDir := filepath.Join(tmp, "ZanLegacyNSIS")
	buildTestStage(t, filepath.Join(nsisDir, "app-0.3.3"), "0.3.3")
	_ = os.WriteFile(filepath.Join(nsisDir, "current.json"), []byte(`{"version":"0.3.3","appDir":"app-0.3.3"}`), 0o644)
	_ = os.WriteFile(filepath.Join(nsisDir, MarkerFile), []byte("zan=0.3.3\r\n"), 0o644)
	if _, err := WriteVersionedInstall(sfx34, readTr34, nsisDir, nil, nil); err != nil {
		t.Fatalf("NSIS 0.3.3 -> SFX 0.3.4 upgrade failed: %v", err)
	}
	// Uninstall hook failure must preserve .zan-installed so retry succeeds!
	if err := CleanupOwnedFilesWithHook(nsisDir, "", func() error { return errors.New("reg fail") }); err == nil {
		t.Fatalf("expected hook failure")
	}
	if _, err := os.Stat(filepath.Join(nsisDir, MarkerFile)); err != nil {
		t.Fatalf("marker should remain after uninstall hook failure so retry works")
	}
	if err := CleanupOwnedFiles(nsisDir); err != nil {
		t.Fatalf("uninstall retry after hook failure failed: %v", err)
	}
	for _, d := range []string{"app-0.3.3", "app-0.3.4"} {
		if _, err := os.Stat(filepath.Join(nsisDir, d)); !os.IsNotExist(err) {
			t.Fatalf("legacy upgrade uninstall left %s behind", d)
		}
	}

	// Graceful cancel during extraction cleans up fresh target directory so retry succeeds.
	cancelDir := filepath.Join(tmp, "ZanCancel")
	closedCh := make(chan struct{})
	close(closedCh)
	if _, err := WriteVersionedInstall(sfx34, readTr34, cancelDir, nil, &InstallHooks{CancelCh: closedCh}); !errors.Is(err, ErrInstallCancelled) {
		t.Fatalf("expected ErrInstallCancelled, got %v", err)
	}
	if _, err := WriteVersionedInstall(sfx34, readTr34, cancelDir, nil, nil); err != nil {
		t.Fatalf("retry after graceful cancel failed: %v", err)
	}
}


func TestCancelDuringPreActivateLeavesFreshAndExistingInstallsUntouched(t *testing.T) {
	tmp := t.TempDir()
	stage34 := filepath.Join(tmp, "stage34")
	stage35 := filepath.Join(tmp, "stage35")
	buildTestStage(t, stage34, "0.3.4")
	buildTestStage(t, stage35, "0.3.5")
	stub := filepath.Join(tmp, "stub.exe")
	if err := os.WriteFile(stub, []byte("stub"), 0o644); err != nil {
		t.Fatal(err)
	}
	pkg34 := filepath.Join(tmp, "setup-34.exe")
	pkg35 := filepath.Join(tmp, "setup-35.exe")
	tr34, err := PackSFX(stub, "", stage34, "0.3.4", pkg34)
	if err != nil {
		t.Fatal(err)
	}
	tr35, err := PackSFX(stub, "", stage35, "0.3.5", pkg35)
	if err != nil {
		t.Fatal(err)
	}

	// 1. Fresh install cancelled during PreActivate: instDir must not be activated.
	freshDir := filepath.Join(tmp, "FreshZan")
	cancel1 := make(chan struct{})
	_, err = WriteVersionedInstall(pkg34, tr34, freshDir, nil, &InstallHooks{
		CancelCh:    cancel1,
		PreActivate: func(string) error { close(cancel1); return nil },
	})
	if !errors.Is(err, ErrInstallCancelled) {
		t.Fatalf("fresh cancel during PreActivate: want ErrInstallCancelled, got %v", err)
	}
	if _, statErr := os.Stat(freshDir); !errors.Is(statErr, os.ErrNotExist) {
		t.Fatalf("fresh cancelled install left instDir behind: stat=%v", statErr)
	}

	// 2. Existing 0.3.4 install upgraded to 0.3.5 and cancelled during PreActivate:
	// 0.3.4 must remain active and intact; app-0.3.5 must not be activated.
	existingDir := filepath.Join(tmp, "ExistingZan")
	if _, err := WriteVersionedInstall(pkg34, tr34, existingDir, nil, nil); err != nil {
		t.Fatalf("baseline 0.3.4 install failed: %v", err)
	}
	cancel2 := make(chan struct{})
	_, err = WriteVersionedInstall(pkg35, tr35, existingDir, nil, &InstallHooks{
		CancelCh:    cancel2,
		PreActivate: func(string) error { close(cancel2); return nil },
	})
	if !errors.Is(err, ErrInstallCancelled) {
		t.Fatalf("upgrade cancel during PreActivate: want ErrInstallCancelled, got %v", err)
	}
	rawPtr, err := os.ReadFile(filepath.Join(existingDir, "current.json"))
	if err != nil {
		t.Fatalf("read current.json: %v", err)
	}
	var ptr CurrentPointer
	if err := json.Unmarshal(rawPtr, &ptr); err != nil || ptr.Version != "0.3.4" || ptr.AppDir != "app-0.3.4" {
		t.Fatalf("existing install pointer corrupted after cancel: %s (%v)", string(rawPtr), err)
	}
	if _, err := os.Stat(filepath.Join(existingDir, "app-0.3.5")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("cancelled 0.3.5 was activated: stat=%v", err)
	}
}

func TestConsecutiveAutoUpdatesThenDirectUninstallRemovesAllOwnedAndPreservesUserDir(t *testing.T) {
	root := t.TempDir()
	put := func(rel string, data []byte) {
		full := filepath.Join(root, rel)
		if err := os.MkdirAll(filepath.Dir(full), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(full, data, 0o644); err != nil {
			t.Fatal(err)
		}
	}

	// Initial SFX 0.3.4 install + user-owned directory.
	m := InstallManifest{Format: "zan-manifest-v1", Version: "0.3.4", AppDir: "app-0.3.4", OwnedAppDirs: []string{"app-0.3.4"}}
	mb, err := json.Marshal(m)
	if err != nil {
		t.Fatal(err)
	}
	put(MarkerFile, mb)
	put(filepath.Join("app-0.3.4", "chrome.exe"), []byte("034"))
	put(filepath.Join("app-user-notes", "note.txt"), []byte("keep"))

	// Two consecutive auto-updates (0.3.5 then 0.3.6) calling RecordOwnedVersion + updating current.json.
	for _, ver := range []string{"0.3.5", "0.3.6"} {
		put(filepath.Join("app-"+ver, "chrome.exe"), []byte(ver))
		if err := RecordOwnedVersion(root, ver, "app-"+ver); err != nil {
			t.Fatalf("RecordOwnedVersion(%s): %v", ver, err)
		}
		pb, _ := json.Marshal(CurrentPointer{Version: ver, AppDir: "app-" + ver})
		put("current.json", pb)
	}
	// Also place an unrecorded user backup directory that resembles a versioned
	// browser directory (e.g. app-2026-archive\chrome.exe) and an unrecorded
	// `.staging-app-notes` folder, alongside a genuinely recorded staging folder.
	put(filepath.Join("app-2026-archive", "chrome.exe"), []byte("user-backup"))
	put(filepath.Join(".staging-app-notes", "canary.txt"), []byte("user-staging"))
	put(filepath.Join(".staging-app-0.3.7-abc", "partial.bin"), []byte("zan-staging"))
	if err := RecordOwnedStagingDir(root, ".staging-app-0.3.7-abc"); err != nil {
		t.Fatalf("RecordOwnedStagingDir: %v", err)
	}

	if err := CleanupOwnedFiles(root); err != nil {
		t.Fatalf("CleanupOwnedFiles: %v", err)
	}
	for _, gone := range []string{"app-0.3.4", "app-0.3.5", "app-0.3.6", ".staging-app-0.3.7-abc"} {
		if _, err := os.Stat(filepath.Join(root, gone)); !errors.Is(err, os.ErrNotExist) {
			t.Fatalf("expected %s removed after uninstall, stat=%v", gone, err)
		}
	}
	if got, err := os.ReadFile(filepath.Join(root, "app-2026-archive", "chrome.exe")); err != nil || string(got) != "user-backup" {
		t.Fatalf("unrecorded user backup app-2026-archive was wrongly deleted: got=%q err=%v", string(got), err)
	}
	if got, err := os.ReadFile(filepath.Join(root, ".staging-app-notes", "canary.txt")); err != nil || string(got) != "user-staging" {
		t.Fatalf("unrecorded .staging-app-notes was wrongly deleted: got=%q err=%v", string(got), err)
	}
	if got, err := os.ReadFile(filepath.Join(root, "app-user-notes", "note.txt")); err != nil || string(got) != "keep" {
		t.Fatalf("user-owned app-user-notes was harmed: got=%q err=%v", string(got), err)
	}
}
