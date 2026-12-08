package platform

import (
	"errors"
	"path/filepath"
	"slices"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

// The disputed name intentionally does not exist. Only inspect the resulting metadata.
func TestR2OwnershipCannotBeAcquiredFromPointer(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format: "zan-manifest-v1", Version: "1.0", AppDir: "app-1.0", OwnedAppDirs: []string{"app-1.0"},
	})
	const pointerOnly = "app-2.0"
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "2.0", AppDir: pointerOnly}); err != nil {
		t.Fatal(err)
	}
	stage := makeDirWithCanary(t, root, ".staging-app-3.0-test", "QA")
	err := promoteWindowsVersionedApp(root, stage, "3.0", "", winActivateHooks{})
	if err != nil {
		return
	} // Refusing inconsistent metadata is acceptable.
	m, exists, err := installer.ReadMarker(root)
	if err != nil || !exists {
		t.Fatalf("cannot read manifest: %v", err)
	}
	if slices.Contains(m.OwnedAppDirs, pointerOnly) {
		t.Fatalf("recorded pointer-only name as owned: %v", m.OwnedAppDirs)
	}
}

// Simulate the lock state during a background download in another profile.
func TestR2UninstallPreflightsLiveStaging(t *testing.T) {
	root := t.TempDir()
	const stage = ".staging-app-2.0-live"
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: "1.0", AppDir: "app-1.0", OwnedStagingDirs: []string{stage}})
	makeDirWithCanary(t, root, stage, "QA")
	live, ok, err := state.TryLock(filepath.Join(root, stage) + ".lock")
	if err != nil || !ok {
		t.Fatalf("fixture lock: %v", err)
	}
	defer live.Unlock()
	reached := false
	err = installer.CleanupOwnedFilesWithHook(root, state.NewPaths(t.TempDir()).ApplyLockFile, func() error { reached = true; return errors.New("observer stopped unregister") })
	if err == nil || reached || !canaryPresent(t, root, stage) {
		t.Fatalf("uninstall reached unregister=%t, live staging present=%t", reached, canaryPresent(t, root, stage))
	}
}

// The release selected first may complete its download after a newer release.
func TestR2AutomaticActivationsPreserveNewerCurrent(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: "1.0.0", AppDir: "app-1.0.0"})
	late := makeDirWithCanary(t, root, ".staging-app-2.0.0-late", "QA")
	newer := makeDirWithCanary(t, root, ".staging-app-3.0.0-early", "QA")
	if err := promoteWindowsVersionedApp(root, newer, "3.0.0", "", winActivateHooks{}); err != nil {
		t.Fatal(err)
	}
	_ = promoteWindowsVersionedApp(root, late, "2.0.0", "", winActivateHooks{})
	var current WindowsCurrentPointer
	if err := state.ReadJSON(filepath.Join(root, "current.json"), &current); err != nil {
		t.Fatal(err)
	}
	if current.Version != "3.0.0" {
		t.Fatalf("after delayed activation current=%s, want 3.0.0", current.Version)
	}
}
