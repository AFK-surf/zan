package platform

import (
	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
	"os"
	"path/filepath"
	"slices"
	"testing"
)

func TestR4PromotionCommitsAppAndRetiresStagingTogether(t *testing.T) {
	root := t.TempDir()
	const name = ".staging-app-2.0.0-review"
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: "1.0.0", AppDir: "app-1.0.0", OwnedStagingDirs: []string{name}})
	staged := makeDirWithCanary(t, root, name, "QA")
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "1.0.0", AppDir: "app-1.0.0"}); err != nil {
		t.Fatal(err)
	}
	hook := func(dir, ver, app string) error {
		if err := installer.RecordOwnedVersion(dir, ver, app); err != nil {
			return err
		}
		t.Setenv("ZAN_REVIEW_SIMULATE_FULL", "1")
		return nil
	}
	err := promoteWindowsVersionedApp(root, staged, "2.0.0", "", winActivateHooks{recordOwned: hook})
	m, _, readErr := installer.ReadMarker(root)
	if readErr != nil {
		t.Fatal(readErr)
	}
	var ptr WindowsCurrentPointer
	if e := state.ReadJSON(filepath.Join(root, "current.json"), &ptr); e != nil {
		t.Fatal(e)
	}
	_, stageErr := os.Stat(staged)
	if os.IsNotExist(stageErr) && slices.Contains(m.OwnedStagingDirs, name) {
		t.Fatalf("activation error=%v, current=%s, missing staging retained in marker=%v", err, ptr.Version, m.OwnedStagingDirs)
	}
}

func TestR4StagingLikeUserDirectoryAllowsUninstall(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: "1.0.0", AppDir: "app-1.0.0"})
	unrelated := ".staging-app-notes.lock"
	makeDirWithCanary(t, root, unrelated, "QA")
	err := installer.CleanupOwnedFilesWithHook(root, state.NewPaths(t.TempDir()).ApplyLockFile, nil)
	if err != nil {
		t.Errorf("unrelated directory prevented uninstall: %v", err)
	}
	if !canaryPresent(t, root, unrelated) {
		t.Error("unrelated data changed")
	}
}

func TestR4DuplicateRequiresConsistentOwnership(t *testing.T) {
	root := t.TempDir()
	const name = ".staging-app-2.0.0-review"
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: "1.0.0", AppDir: "app-1.0.0", OwnedStagingDirs: []string{name}})
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "2.0.0", AppDir: "app-2.0.0"}); err != nil {
		t.Fatal(err)
	}
	var stage string
	for _, dir := range []string{"app-2.0.0", name} {
		stage = makeDirWithCanary(t, root, dir, "QA")
		if err := os.WriteFile(filepath.Join(stage, "chrome.exe"), []byte("QA"), 0600); err != nil {
			t.Fatal(err)
		}
	}
	sha, err := tree.HashDirForPlatform(stage, "win32-x64")
	if err != nil {
		t.Fatal(err)
	}
	if err := promoteWindowsVersionedApp(root, stage, "2.0.0", sha, winActivateHooks{}); err == nil {
		m, _, e := installer.ReadMarker(root)
		if e != nil {
			t.Fatal(e)
		}
		if m.AppDir != "app-2.0.0" {
			t.Fatalf("reported success despite manifest=%s and pointer-only app-2.0.0", m.AppDir)
		}
	}
}
