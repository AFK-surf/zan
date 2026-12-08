package platform

import (
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

// Observe eligibility only. The callback vetoes every deletion.
func TestReviewCleanupEligibility(t *testing.T) {
	cases := []struct{ name, seenActive, candidate string }{
		{"pointer advanced before cleanup", "app-1.0", "app-2.0"},
		{"other profile currently staging", "app-2.0", ".staging-app-3.0-live"},
		{"legacy user backup", "app-2.0", "app-2026-archive"},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			root := t.TempDir()
			writeManifestFixture(t, root, installer.InstallManifest{
				Format:           "zan-manifest-v1",
				Version:          "2.0",
				AppDir:           "app-2.0",
				OwnedAppDirs:     []string{"app-1.0", "app-2.0"},
				OwnedStagingDirs: []string{".staging-app-3.0-live"},
			})
			if c.name == "legacy user backup" {
				if err := os.WriteFile(filepath.Join(root, installer.MarkerFile), []byte("zan=2.0\n"), 0o600); err != nil {
					t.Fatal(err)
				}
			}
			if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "2.0", AppDir: "app-2.0"}); err != nil {
				t.Fatal(err)
			}
			makeDirWithCanary(t, root, c.candidate, "QA")
			cleanupOwnedWindowsDirs(root, c.seenActive, func(p string) bool {
				if filepath.Base(p) == c.candidate {
					t.Errorf("selected %s for removal; observer vetoed", c.candidate)
				}
				return true
			})
		})
	}
}

func TestReviewLiveLockedStagingSkippedEvenWhenOld(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:           "zan-manifest-v1",
		Version:          "2.0",
		AppDir:           "app-2.0",
		OwnedAppDirs:     []string{"app-2.0"},
		OwnedStagingDirs: []string{".staging-app-3.0-locked"},
	})
	dir := makeDirWithCanary(t, root, ".staging-app-3.0-locked", "QA")
	oldTime := time.Now().Add(-2 * time.Hour)
	if err := os.Chtimes(dir, oldTime, oldTime); err != nil {
		t.Fatal(err)
	}
	lk, ok, err := state.TryLock(dir + ".lock")
	if err != nil || !ok {
		t.Fatalf("acquire staging lock: ok=%v err=%v", ok, err)
	}
	defer lk.Unlock()

	cleanupOwnedWindowsDirs(root, "app-2.0", func(p string) bool {
		if filepath.Base(p) == ".staging-app-3.0-locked" {
			t.Errorf("selected actively locked staging dir for removal")
		}
		return true
	})
	if !canaryPresent(t, root, ".staging-app-3.0-locked") {
		t.Fatal("actively locked staging dir was deleted")
	}
}

func TestReviewRollbackAfterUnchangedLauncher(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: "2.0", AppDir: "app-2.0"})
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "2.0", AppDir: "app-2.0"}); err != nil {
		t.Fatal(err)
	}
	stage := makeDirWithCanary(t, root, ".staging-app-3.0-test", "QA")
	for p, v := range map[string]string{
		filepath.Join(root, "ZanLauncher.exe"):     "V2",
		filepath.Join(root, "ZanLauncher.exe.old"): "V1",
		filepath.Join(stage, "ZanLauncher.exe"):    "V2",
	} {
		if err := os.WriteFile(p, []byte(v), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	err := promoteWindowsVersionedApp(root, stage, "3.0", "", winActivateHooks{
		recordOwned: func(instDir, version, appDir string) error {
			return errors.New("simulated manifest write failure")
		},
	})
	if err == nil {
		t.Fatal("expected manifest write to fail")
	}
	b, err := os.ReadFile(filepath.Join(root, "ZanLauncher.exe"))
	if err != nil {
		t.Fatal(err)
	}
	if string(b) != "V2" {
		t.Fatalf("root launcher after rollback=%s, want V2", b)
	}
}

func TestReviewRollbackAfterFirstCreationAndActualReplacement(t *testing.T) {
	// 1. First-time creation of root ZanLauncher.exe: rollback removes the newly created launcher.
	rootNew := t.TempDir()
	writeManifestFixture(t, rootNew, installer.InstallManifest{Format: "zan-manifest-v1", Version: "2.0", AppDir: "app-2.0"})
	stageNew := makeDirWithCanary(t, rootNew, ".staging-app-3.0-new", "QA")
	if err := os.WriteFile(filepath.Join(stageNew, "ZanLauncher.exe"), []byte("V3"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := promoteWindowsVersionedApp(rootNew, stageNew, "3.0", "", winActivateHooks{
		recordOwned: func(instDir, version, appDir string) error { return errors.New("fail") },
	}); err == nil {
		t.Fatal("expected failure")
	}
	if _, err := os.Stat(filepath.Join(rootNew, "ZanLauncher.exe")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected newly created launcher removed on rollback, stat=%v", err)
	}

	// 2. Actual replacement V2 -> V3: rollback restores V2 (not V3).
	rootRep := t.TempDir()
	writeManifestFixture(t, rootRep, installer.InstallManifest{Format: "zan-manifest-v1", Version: "2.0", AppDir: "app-2.0"})
	if err := os.WriteFile(filepath.Join(rootRep, "ZanLauncher.exe"), []byte("V2"), 0o600); err != nil {
		t.Fatal(err)
	}
	stageRep := makeDirWithCanary(t, rootRep, ".staging-app-3.0-rep", "QA")
	if err := os.WriteFile(filepath.Join(stageRep, "ZanLauncher.exe"), []byte("V3"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := promoteWindowsVersionedApp(rootRep, stageRep, "3.0", "", winActivateHooks{
		recordOwned: func(instDir, version, appDir string) error { return errors.New("fail") },
	}); err == nil {
		t.Fatal("expected failure")
	}
	got, err := os.ReadFile(filepath.Join(rootRep, "ZanLauncher.exe"))
	if err != nil || string(got) != "V2" {
		t.Fatalf("expected replaced launcher restored to V2, got=%q err=%v", string(got), err)
	}
}

func TestReviewStrictManifestPointerConflictRefusesOverwrite(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:       "zan-manifest-v1",
		Version:      "1.0.0",
		AppDir:       "app-1.0.0",
		OwnedAppDirs: []string{"app-1.0.0"},
	})
	// Conflicting current.json pointing at an app-2.0.0 NOT owned in strict manifest.
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "2.0.0", AppDir: "app-2.0.0"}); err != nil {
		t.Fatal(err)
	}
	makeDirWithCanary(t, root, "app-2.0.0", "USER_CONFLICT")
	stage := makeDirWithCanary(t, root, ".staging-app-2.0.0-abc", "NEW")

	err := promoteWindowsVersionedApp(root, stage, "2.0.0", "", winActivateHooks{})
	if err == nil || !strings.Contains(err.Error(), "unowned") {
		t.Fatalf("expected strict manifest to reject pointer-only ownership, got: %v", err)
	}
	raw, _ := os.ReadFile(filepath.Join(root, "app-2.0.0", "canary"))
	if string(raw) != "USER_CONFLICT" {
		t.Fatalf("conflicting unowned dir was modified: %q", string(raw))
	}
}

func TestReviewInstallerRespectsRootLockAndCleansEmptyRoot(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:       "zan-manifest-v1",
		Version:      "2.0.0",
		AppDir:       "app-2.0.0",
		OwnedAppDirs: []string{"app-2.0.0"},
	})
	makeDirWithCanary(t, root, "app-2.0.0", "QA")
	held, ok, err := state.TryLock(filepath.Join(root, ".install.lock"))
	if err != nil || !ok {
		t.Fatalf("fixture lock %t %v", ok, err)
	}
	defaultProfileLock := state.NewPaths(t.TempDir()).ApplyLockFile
	called := false
	_ = installer.CleanupOwnedFilesWithHook(root, defaultProfileLock, func() error { called = true; return os.ErrPermission })
	if called {
		held.Unlock()
		t.Fatal("uninstall reached unregister callback with updater root lock held")
	}
	held.Unlock()

	// P2: Once root lock is free, uninstall with external profile lock removes `.install.lock`
	// so an empty install root has zero leftover files and can be removed cleanly.
	if err := installer.CleanupOwnedFilesWithHook(root, defaultProfileLock, nil); err != nil {
		t.Fatalf("CleanupOwnedFilesWithHook: %v", err)
	}
	entries, err := os.ReadDir(root)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 0 {
		t.Fatalf("expected empty install root after clean uninstall, leftover entries: %v", entries)
	}
}
