package main

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"os"
	"path/filepath"
	"runtime"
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
		func(string, string, string, string) (int, error) {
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
	err = applyMachineInstallerPending(paths, pending, filepath.Join(installRoot, "zan-updater.exe"), installRoot,
		func(protectedUpdater, workDir, envPath, installerPath string) (int, error) {
			gotUpdater, gotWorkDir, gotEnv, gotInstaller = protectedUpdater, workDir, envPath, installerPath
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
			return 0, nil
		})
	if err != nil {
		t.Fatalf("root zan-updater.exe applyMachineInstallerPending failed: %v", err)
	}
	wantUpdater := filepath.Join(installRoot, "zan-updater.exe")
	if gotUpdater != wantUpdater || gotWorkDir != installRoot || gotEnv != stagedEnv || gotInstaller != stagedExe {
		t.Fatalf("elevation args mismatch:\n got=(%q, %q, %q, %q)\nwant=(%q, %q, %q, %q)",
			gotUpdater, gotWorkDir, gotEnv, gotInstaller, wantUpdater, installRoot, stagedEnv, stagedExe)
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
