package main

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func TestResolveBundleLocationsMachineApplicationLayout(t *testing.T) {
	if runtime.GOOS == "darwin" {
		t.Skip("Windows Application layout resolution")
	}
	root := t.TempDir()
	appDir := filepath.Join(root, platform.MachineAppDirName)
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	verPath := filepath.Join(appDir, "zan-version.json")
	if err := os.WriteFile(verPath, []byte(`{"version":"0.4.6","platform":"win32-x64"}`), 0o644); err != nil {
		t.Fatal(err)
	}

	// Simulate About's ResolveUpdaterPaths passing --bundle-dir=<root>\Application --install-root=<root>\Application
	bDir, instRoot, vf := resolveBundleLocations(appDir, appDir, "")
	if bDir != appDir {
		t.Fatalf("bundleDir = %q, want %q", bDir, appDir)
	}
	if instRoot != root {
		t.Fatalf("installRoot = %q, want %q", instRoot, root)
	}
	if vf != verPath {
		t.Fatalf("versionFile = %q, want %q", vf, verPath)
	}
}

func TestPF64AboutToLowPrivElevationFlow(t *testing.T) {
	installRoot := t.TempDir()
	appDir := filepath.Join(installRoot, platform.MachineAppDirName)
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(installRoot, ".zan-installed"), []byte("zan=0.4.6\nlayout=machine-application-v1\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(appDir, "zan-version.json"), []byte(`{"version":"0.4.6","platform":"win32-x64"}`), 0o644); err != nil {
		t.Fatal(err)
	}
	for _, prog := range []string{filepath.Join(platform.MachineAppDirName, "chrome.exe"), "ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe"} {
		if err := os.WriteFile(filepath.Join(installRoot, prog), []byte("x"), 0o755); err != nil {
			t.Fatal(err)
		}
	}

	userData := t.TempDir()
	paths := state.NewPaths(userData)
	if err := os.MkdirAll(paths.StagedDir, 0o700); err != nil {
		t.Fatal(err)
	}
	setupBytes := []byte("verified-setup-0.4.7-payload")
	sum := sha256.Sum256(setupBytes)
	setupSHA := hex.EncodeToString(sum[:])
	stagedExe := filepath.Join(paths.StagedDir, "Zan-Setup-0.4.7-win32-x64.exe")
	stagedEnv := filepath.Join(paths.StagedDir, "Zan-Setup-0.4.7-latest.json")
	if err := os.WriteFile(stagedExe, setupBytes, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(stagedEnv, []byte(`{"schemaVersion":1}`), 0o600); err != nil {
		t.Fatal(err)
	}
	pending := state.PendingAppUpdate{
		Version:          "0.4.7",
		Method:           "installer",
		StagedPath:       stagedExe,
		EnvelopePath:     stagedEnv,
		InstallerSHA256:  setupSHA,
		DownloadedBytes:  int64(len(setupBytes)),
		FullArchiveBytes: int64(len(setupBytes)),
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, pending); err != nil {
		t.Fatal(err)
	}

	// 1. Invoking apply from Application\zan-updater.exe MUST be rejected before elevation.
	elevateCalled := false
	err := applyMachineInstallerPending(paths, pending, filepath.Join(appDir, "zan-updater.exe"), installRoot,
		func(string, string, string, string, bool) (int, error) {
			elevateCalled = true
			return 0, nil
		})
	if err == nil || elevateCalled {
		t.Fatalf("expected Application\\zan-updater.exe to be rejected without elevation, err=%v elevateCalled=%v", err, elevateCalled)
	}

	// 2. Invoking apply from PF64 root zan-updater.exe (selected by About's ResolveUpdaterPaths),
	// even when started with CWD inside Application\, MUST release Application\ CWD before elevating
	// (proven by renaming appDir -> appDir.old inside the elevate callback) and pass exact target/args.
	origWD, wdErr := os.Getwd()
	if wdErr == nil {
		defer os.Chdir(origWD)
	}
	if err := os.Chdir(appDir); err != nil {
		t.Fatalf("chdir into appDir: %v", err)
	}
	var gotUpdater, gotWorkDir, gotEnv, gotInstaller string
	var gotIsDelta bool
	err = applyMachineInstallerPending(paths, pending, filepath.Join(installRoot, "zan-updater.exe"), installRoot,
		func(protectedUpdater, workDir, envPath, installerPath string, isDelta bool) (int, error) {
			gotUpdater, gotWorkDir, gotEnv, gotInstaller, gotIsDelta = protectedUpdater, workDir, envPath, installerPath, isDelta
			// On Windows, renaming appDir fails if this waiting low-priv process still has CWD == appDir.
			oldAppDir := appDir + ".old"
			if renErr := os.Rename(appDir, oldAppDir); renErr != nil {
				return 1, renErr
			}
			if renErr := os.Rename(oldAppDir, appDir); renErr != nil {
				return 1, renErr
			}
			if writeErr := os.WriteFile(filepath.Join(appDir, "zan-version.json"), []byte(`{"version":"0.4.7","platform":"win32-x64"}`), 0o644); writeErr != nil {
				return 1, writeErr
			}
			return 0, os.WriteFile(filepath.Join(installRoot, ".zan-installed"), []byte("zan=0.4.7\r\n"+platform.MachineLayoutMarkerLine+"\r\n"), 0o644)
		})
	if err != nil {
		t.Fatalf("root zan-updater.exe applyMachineInstallerPending failed: %v", err)
	}
	wantUpdater := filepath.Join(installRoot, "zan-updater.exe")
	if gotUpdater != wantUpdater || gotWorkDir != installRoot || gotEnv != stagedEnv || gotInstaller != stagedExe || gotIsDelta {
		t.Fatalf("elevation args mismatch:\n got=(%q, %q, %q, %q, isDelta=%v)\nwant=(%q, %q, %q, %q, isDelta=false)",
			gotUpdater, gotWorkDir, gotEnv, gotInstaller, gotIsDelta, wantUpdater, installRoot, stagedEnv, stagedExe)
	}
	for _, removed := range []string{paths.PendingFile, stagedExe, stagedEnv} {
		if _, statErr := os.Stat(removed); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("expected %s to be cleaned up after apply, statErr=%v", removed, statErr)
		}
	}
	var st state.UpdateStatus
	if err := state.ReadJSON(paths.StatusFile, &st); err != nil || st.State != "up_to_date" || st.CurrentVersion != "0.4.7" {
		t.Fatalf("post-apply status = %+v, err=%v", st, err)
	}
}

// A check that staged a newer candidate while machine-apply ran keeps its pending update.
func TestAppliedPendingClearedOnlyForTheSameCandidate(t *testing.T) {
	paths := state.NewPaths(t.TempDir())
	if err := os.MkdirAll(paths.StagedDir, 0o700); err != nil {
		t.Fatal(err)
	}
	applied := state.PendingAppUpdate{Version: "0.4.7", Method: "installer", InstallerSHA256: "aa",
		StagedPath: filepath.Join(paths.StagedDir, "a.exe"), EnvelopePath: filepath.Join(paths.StagedDir, "a.json")}
	newer := applied
	newer.Version, newer.InstallerSHA256 = "0.4.8", "bb"
	newer.StagedPath, newer.EnvelopePath = filepath.Join(paths.StagedDir, "b.exe"), filepath.Join(paths.StagedDir, "b.json")
	for _, f := range []string{applied.StagedPath, applied.EnvelopePath, newer.StagedPath, newer.EnvelopePath} {
		if err := os.WriteFile(f, []byte("x"), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, newer); err != nil {
		t.Fatal(err)
	}
	if err := state.WriteStatus(paths, state.UpdateStatus{State: "staged_app", AvailableVersion: "0.4.8"}); err != nil {
		t.Fatal(err)
	}
	clearAppliedPending(paths, applied)
	var st state.UpdateStatus
	if err := state.ReadJSON(paths.StatusFile, &st); err != nil || st.State != "staged_app" || st.AvailableVersion != "0.4.8" {
		t.Fatalf("status of the newer staged update overwritten: %+v, %v", st, err)
	}
	var got state.PendingAppUpdate
	if err := state.ReadJSON(paths.PendingFile, &got); err != nil || got.Version != "0.4.8" {
		t.Fatalf("newer pending = %+v, %v", got, err)
	}
	if _, err := os.Stat(newer.StagedPath); err != nil {
		t.Fatalf("newer staged installer removed: %v", err)
	}

	lock, ok, err := state.TryLock(paths.CheckLockFile)
	if err != nil || !ok {
		t.Fatalf("take check lock: ok=%v err=%v", ok, err)
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, applied); err != nil {
		t.Fatal(err)
	}
	if runtime.GOOS == "windows" {
		clearAppliedPending(paths, applied)
		if _, err := os.Stat(paths.PendingFile); err != nil {
			t.Fatalf("pending cleared while another check held the lock: %v", err)
		}
	}
	lock.Unlock()
	clearAppliedPending(paths, applied)
	if _, err := os.Stat(paths.PendingFile); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("applied pending kept: %v", err)
	}
}

func TestCommittedBundleVersionOffersAHalfInstallAgain(t *testing.T) {
	root := t.TempDir()
	if err := os.MkdirAll(filepath.Join(root, platform.MachineAppDirName), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, ".zan-installed"), []byte("zan=0.4.6\r\n"+platform.MachineLayoutMarkerLine+"\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	tree := state.BundleVersion{Version: "0.4.7", Platform: "win32-x64"}
	if got := committedBundleVersion(tree, root, true); got.Version != "0.4.6" || got.Platform != "win32-x64" {
		t.Fatalf("machine install: %+v, want the committed 0.4.6", got)
	}
	if got := committedBundleVersion(tree, root, false); got.Version != "0.4.7" {
		t.Fatalf("not a machine install: %+v", got)
	}
}

func TestSettleUpToDateMachine(t *testing.T) {
	// (the stale pending's status stays as CheckAndStage wrote it: up to date)
	paths := state.NewPaths(t.TempDir())
	if err := os.MkdirAll(paths.StagedDir, 0o700); err != nil {
		t.Fatal(err)
	}
	stale := state.PendingAppUpdate{Version: "0.4.7", Method: "installer", StagedPath: filepath.Join(paths.StagedDir, "s.exe"), Resume: true}
	if err := os.WriteFile(stale.StagedPath, []byte("x"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, stale); err != nil {
		t.Fatal(err)
	}
	finished := platform.MachineInstallState{Committed: "0.4.7", Tree: "0.4.7", Intact: true}
	settleUpToDateMachine(paths, finished, "0.4.7")
	// The receipt material stays for the next elevated machine-apply to record the watermark from.
	if _, err := os.Stat(paths.PendingFile); err != nil {
		t.Fatalf("pending of the installed version removed by a check: %v", err)
	}
	if _, err := os.Stat(stale.StagedPath); err != nil {
		t.Fatalf("staged installer removed by a check: %v", err)
	}
	// The finished resume is no longer offered (About offers the installed version only for "resume").
	var kept state.PendingAppUpdate
	if err := state.ReadJSON(paths.PendingFile, &kept); err != nil || kept.Resume || kept.Version != "0.4.7" {
		t.Fatalf("pending after a finished resume = %+v, %v", kept, err)
	}

	// Leading-v committed version settles matching pending resume, while a higher version keeps Resume.
	for _, tc := range []struct {
		pendingVer string
		wantResume bool
	}{
		{"0.4.7", false},
		{"0.4.8", true},
	} {
		p := state.PendingAppUpdate{Version: tc.pendingVer, Method: "installer", Resume: true}
		if err := state.WriteJSONAtomic(paths.PendingFile, p); err != nil {
			t.Fatal(err)
		}
		settleUpToDateMachine(paths, platform.MachineInstallState{Committed: "v0.4.7", Tree: "0.4.7", Intact: true}, "v0.4.7")
		var got state.PendingAppUpdate
		if err := state.ReadJSON(paths.PendingFile, &got); err != nil || got.Version != tc.pendingVer || got.Resume != tc.wantResume {
			t.Fatalf("v-prefix settle pending=%s: got %+v (%v), want resume=%v", tc.pendingVer, got, err, tc.wantResume)
		}
	}

	broken := platform.MachineInstallState{Committed: "0.4.7"}
	settleUpToDateMachine(paths, broken, "0.4.7")
	var st state.UpdateStatus
	if err := state.ReadJSON(paths.StatusFile, &st); err != nil || st.State != "error" || !strings.Contains(st.Message, "Zan Setup") {
		t.Fatalf("incomplete install reported as %+v, %v", st, err)
	}
}

func TestRunCheckReadsBOMVersionWithMovedInstalledMarker(t *testing.T) {
	root := t.TempDir()
	app := filepath.Join(root, platform.MachineAppDirName)
	if err := os.MkdirAll(app, 0o755); err != nil {
		t.Fatal(err)
	}
	for _, rel := range []string{"Application/chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe"} {
		if err := os.WriteFile(filepath.Join(root, filepath.FromSlash(rel)), []byte("x"), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(root, ".zan-staging"), []byte("zan=0.4.7\r\n"+platform.MachineLayoutMarkerLine+"\r\nsha256="+strings.Repeat("a", 64)+"\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, ".zan-installed.old"), []byte("zan=0.4.6\r\n"+platform.MachineLayoutMarkerLine+"\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(app, "zan-version.json"), []byte("\xef\xbb\xbf"+`{"version":"0.4.7","platform":"win32-x64"}`), 0o644); err != nil {
		t.Fatal(err)
	}
	ud := t.TempDir()
	_ = runCheck([]string{"--force", "--bundle-dir", app, "--install-root", root, "--version-file", filepath.Join(app, "zan-version.json"), "--user-data-dir", ud, "--base-url", ":offline"})
	if _, err := os.Stat(state.NewPaths(ud).StatusFile); err != nil {
		t.Fatalf("runCheck with BOM zan-version.json and moved .zan-installed did not write status.json: %v", err)
	}
}

// A "v" in either the committed marker or the pending version is the same version.
func TestSettleUpToDateMachineVersionPrefix(t *testing.T) {
	paths := state.NewPaths(t.TempDir())
	if err := os.MkdirAll(paths.StagedDir, 0o700); err != nil {
		t.Fatal(err)
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{Version: "0.4.7", Method: "installer", Resume: true}); err != nil {
		t.Fatal(err)
	}
	finished := platform.MachineInstallState{Committed: "v0.4.7", Tree: "0.4.7", Intact: true}
	settleUpToDateMachine(paths, finished, "v0.4.7")
	var kept state.PendingAppUpdate
	if err := state.ReadJSON(paths.PendingFile, &kept); err != nil || kept.Resume {
		t.Fatalf("resume of a finished v-prefixed install not cleared: %+v, %v", kept, err)
	}
}

func TestReadCheckBundleVersionMachineVsUser(t *testing.T) {
	verFile := filepath.Join(t.TempDir(), "zan-version.json")
	longPreview := "0.4.10-preview.20261212.abcdef123456"
	if err := os.WriteFile(verFile, []byte("\xef\xbb\xbf"+`{"version":"`+longPreview+`","platform":"darwin-arm64"}`), 0o644); err != nil {
		t.Fatal(err)
	}
	bv, err := readCheckBundleVersion(verFile, false)
	if err != nil {
		t.Fatalf("non-machine check must accept >32B preview version: %v", err)
	}
	if bv.Version != longPreview {
		t.Fatalf("got version %q, want %q", bv.Version, longPreview)
	}
	if _, err := readCheckBundleVersion(verFile, true); err == nil {
		t.Fatalf("machine check must still enforce 32-byte Windows SFX limit")
	}
}

func TestPF64AboutToLowPrivDeltaElevationFlow(t *testing.T) {
	installRoot := t.TempDir()
	appDir := filepath.Join(installRoot, platform.MachineAppDirName)
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(installRoot, ".zan-installed"), []byte("zan=0.4.6\r\n"+platform.MachineLayoutMarkerLine+"\r\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(appDir, "zan-version.json"), []byte(`{"version":"0.4.6","platform":"win32-x64"}`), 0o644); err != nil {
		t.Fatal(err)
	}
	for _, prog := range []string{filepath.Join(platform.MachineAppDirName, "chrome.exe"), "ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe"} {
		if err := os.WriteFile(filepath.Join(installRoot, prog), []byte("x"), 0o755); err != nil {
			t.Fatal(err)
		}
	}

	userData := t.TempDir()
	paths := state.NewPaths(userData)
	if err := os.MkdirAll(paths.StagedDir, 0o700); err != nil {
		t.Fatal(err)
	}
	deltaBytes := []byte("verified-zdelta-0.4.6-to-0.4.7-payload")
	sum := sha256.Sum256(deltaBytes)
	deltaSHA := hex.EncodeToString(sum[:])
	stagedDelta := filepath.Join(paths.StagedDir, "Zan-Delta-0.4.7-from-0.4.6-win32-x64.zdelta")
	stagedEnv := filepath.Join(paths.StagedDir, "Zan-Delta-0.4.7-latest.json")
	if err := os.WriteFile(stagedDelta, deltaBytes, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(stagedEnv, []byte(`{"schemaVersion":1}`), 0o600); err != nil {
		t.Fatal(err)
	}
	pending := state.PendingAppUpdate{
		Version:          "0.4.7",
		FromVersion:      "0.4.6",
		DeltaFromVersion: "0.4.6",
		Method:           "installer",
		StagedPath:       stagedDelta,
		EnvelopePath:     stagedEnv,
		InstallerSHA256:  deltaSHA,
		DownloadedBytes:  int64(len(deltaBytes)),
		FullArchiveBytes: 200 * 1024 * 1024,
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, pending); err != nil {
		t.Fatal(err)
	}

	origWD, wdErr := os.Getwd()
	if wdErr == nil {
		defer os.Chdir(origWD)
	}
	var gotIsDelta bool
	var gotCand string
	err := applyMachineInstallerPending(paths, pending, filepath.Join(installRoot, "zan-updater.exe"), installRoot,
		func(protectedUpdater, workDir, envPath, candidatePath string, isDelta bool) (int, error) {
			gotIsDelta, gotCand = isDelta, candidatePath
			if err := os.WriteFile(filepath.Join(appDir, "zan-version.json"), []byte(`{"version":"0.4.7","platform":"win32-x64"}`), 0o644); err != nil {
				return 1, err
			}
			return 0, os.WriteFile(filepath.Join(installRoot, ".zan-installed"), []byte("zan=0.4.7\r\n"+platform.MachineLayoutMarkerLine+"\r\n"), 0o644)
		})
	if err != nil {
		t.Fatalf("delta applyMachineInstallerPending failed: %v", err)
	}
	if !gotIsDelta || gotCand != stagedDelta {
		t.Fatalf("got isDelta=%v cand=%q, want true %q", gotIsDelta, gotCand, stagedDelta)
	}
	for _, removed := range []string{paths.PendingFile, stagedDelta, stagedEnv} {
		if _, statErr := os.Stat(removed); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("expected %s cleaned up after delta apply, statErr=%v", removed, statErr)
		}
	}
}
