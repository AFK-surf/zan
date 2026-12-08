package platform

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func writeManifestFixture(t *testing.T, instDir string, m installer.InstallManifest) {
	t.Helper()
	b, err := json.MarshalIndent(m, "", "  ")
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(instDir, installer.MarkerFile), append(b, '\n'), 0o644); err != nil {
		t.Fatal(err)
	}
}

func makeDirWithCanary(t *testing.T, root, name, content string) string {
	t.Helper()
	dir := filepath.Join(root, name)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "canary"), []byte(content), 0o644); err != nil {
		t.Fatal(err)
	}
	return dir
}

func canaryPresent(t *testing.T, root, name string) bool {
	t.Helper()
	raw, err := os.ReadFile(filepath.Join(root, name, "canary"))
	if errors.Is(err, os.ErrNotExist) {
		return false
	}
	if err != nil {
		t.Fatalf("read canary %s: %v", name, err)
	}
	return string(raw) == "QA"
}

// TestCleanupOwnedWindowsDirs_StrictManifest_U04 reproduces Astra's exact U04
// four-sentinel negative control plus owned vs unowned `.staging-app-*` and symlinks.
func TestCleanupOwnedWindowsDirs_StrictManifest_U04(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:           "zan-manifest-v1",
		Version:          "2.0.0",
		AppDir:           "app-2.0.0",
		OwnedAppDirs:     []string{"app-1.0.0", "app-2.0.0"},
		OwnedStagingDirs: []string{".staging-app-2.0.0-owned"},
		OwnedRootFiles:   []string{"ZanLauncher.exe", "current.json"},
	})

	makeDirWithCanary(t, root, "app-2.0.0", "QA")
	makeDirWithCanary(t, root, "app-1.0.0", "QA")
	makeDirWithCanary(t, root, "app-notes", "QA")
	unownedNotes := makeDirWithCanary(t, root, ".staging-app-notes", "QA")
	ownedOrphan := makeDirWithCanary(t, root, ".staging-app-2.0.0-owned", "QA")
	unownedStaging := makeDirWithCanary(t, root, ".staging-app-2.0.0-unowned", "QA")
	staleTime := time.Now().Add(-20 * time.Minute)
	for _, d := range []string{unownedNotes, ownedOrphan, unownedStaging} {
		if err := os.Chtimes(d, staleTime, staleTime); err != nil {
			t.Fatal(err)
		}
	}

	// Symlink masquerading as an owned directory must never be traversed or deleted.
	outside := t.TempDir()
	makeDirWithCanary(t, outside, "target", "QA")
	symStaging := filepath.Join(root, ".staging-app-2.0.0-symlink")
	if err := os.Symlink(filepath.Join(outside, "target"), symStaging); err == nil {
		_ = installer.RecordOwnedStagingDir(root, ".staging-app-2.0.0-symlink")
	}

	cleanupOwnedWindowsDirs(root, "app-2.0.0", nil)

	want := map[string]bool{
		"app-2.0.0":                true,  // active version kept
		"app-1.0.0":                false, // owned old version removed
		"app-notes":                true,  // unowned app-* kept
		".staging-app-notes":       true,  // U04: unowned .staging-app-* kept!
		".staging-app-2.0.0-owned": false, // explicitly recorded staging dir removed
		".staging-app-2.0.0-unowned": true, // unrecorded staging dir kept
	}
	for name, exp := range want {
		if got := canaryPresent(t, root, name); got != exp {
			t.Errorf("dir %s: present=%v want=%v", name, got, exp)
		}
	}
	if !canaryPresent(t, outside, "target") {
		t.Fatal("symlink target outside install root was deleted")
	}

	m, ok, err := installer.ReadMarker(root)
	if err != nil || !ok {
		t.Fatalf("ReadMarker: ok=%v err=%v", ok, err)
	}
	for _, d := range m.OwnedStagingDirs {
		if d == ".staging-app-2.0.0-owned" {
			t.Errorf("expected cleaned staging dir to be unrecorded, still in %v", m.OwnedStagingDirs)
		}
	}
	for _, d := range m.OwnedAppDirs {
		if d == "app-1.0.0" {
			t.Errorf("expected cleaned old app dir to be unrecorded, still in %v", m.OwnedAppDirs)
		}
	}
}

func TestCleanupOwnedWindowsDirs_NoMarkerDeletesNothing(t *testing.T) {
	root := t.TempDir()
	makeDirWithCanary(t, root, "app-1.0.0", "QA")
	makeDirWithCanary(t, root, ".staging-app-notes", "QA")

	cleanupOwnedWindowsDirs(root, "app-2.0.0", nil)

	if !canaryPresent(t, root, "app-1.0.0") || !canaryPresent(t, root, ".staging-app-notes") {
		t.Fatal("cleanup mutated directory without .zan-installed marker")
	}
}

func TestCleanupOwnedWindowsDirs_SkipsInUseVersionDir_U05(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:       "zan-manifest-v1",
		Version:      "2.0.0",
		AppDir:       "app-2.0.0",
		OwnedAppDirs: []string{"app-1.0.0", "app-2.0.0"},
	})
	makeDirWithCanary(t, root, "app-2.0.0", "QA")
	makeDirWithCanary(t, root, "app-1.0.0", "QA")

	cleanupOwnedWindowsDirs(root, "app-2.0.0", func(dir string) bool {
		return filepath.Base(dir) == "app-1.0.0"
	})

	if !canaryPresent(t, root, "app-1.0.0") {
		t.Fatal("in-use old version dir was deleted while another profile still held it")
	}
}

func TestPromoteWindowsVersionedApp_RefusesUnownedExistingTarget_U04(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:       "zan-manifest-v1",
		Version:      "1.0.0",
		AppDir:       "app-1.0.0",
		OwnedAppDirs: []string{"app-1.0.0"},
	})
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{
		Version: "1.0.0", AppDir: "app-1.0.0",
	}); err != nil {
		t.Fatal(err)
	}
	makeDirWithCanary(t, root, "app-1.0.0", "QA")
	// User-created directory colliding with target version app-2.0.0 (not in manifest).
	makeDirWithCanary(t, root, "app-2.0.0", "USER_DATA")

	staged := makeDirWithCanary(t, root, ".staging-app-2.0.0-abc", "NEW_VER")
	err := promoteWindowsVersionedApp(root, staged, "2.0.0", "", winActivateHooks{})
	if err == nil || !strings.Contains(err.Error(), "unowned") {
		t.Fatalf("expected unowned target refusal error, got: %v", err)
	}
	raw, readErr := os.ReadFile(filepath.Join(root, "app-2.0.0", "canary"))
	if readErr != nil || string(raw) != "USER_DATA" {
		t.Fatalf("unowned app-2.0.0 was clobbered: raw=%q err=%v", string(raw), readErr)
	}
	var ptr WindowsCurrentPointer
	if err := state.ReadJSON(filepath.Join(root, "current.json"), &ptr); err != nil {
		t.Fatal(err)
	}
	if ptr.Version != "1.0.0" || ptr.AppDir != "app-1.0.0" {
		t.Fatalf("current.json mutated on refused promotion: %+v", ptr)
	}
}

func TestPromoteWindowsVersionedApp_PropagatesLauncherSwapError_U05(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:           "zan-manifest-v1",
		Version:          "1.0.0",
		AppDir:           "app-1.0.0",
		OwnedAppDirs:     []string{"app-1.0.0", "app-2.0.0"},
		OwnedStagingDirs: []string{".staging-app-2.0.0-abc"},
	})
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{
		Version: "1.0.0", AppDir: "app-1.0.0",
	}); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, "ZanLauncher.exe"), []byte("OLD_LAUNCHER"), 0o755); err != nil {
		t.Fatal(err)
	}
	makeDirWithCanary(t, root, "app-1.0.0", "QA")
	makeDirWithCanary(t, root, "app-2.0.0", "PREV_OWNED_2")

	staged := makeDirWithCanary(t, root, ".staging-app-2.0.0-abc", "NEW_VER")
	if err := os.WriteFile(filepath.Join(staged, "ZanLauncher.exe"), []byte("NEW_LAUNCHER"), 0o755); err != nil {
		t.Fatal(err)
	}

	err := promoteWindowsVersionedApp(root, staged, "2.0.0", "", winActivateHooks{
		swapLauncher: func(newExe, dstExe string) (func(), error) {
			return nil, errors.New("sharing violation on ZanLauncher.exe")
		},
	})
	if err == nil || !strings.Contains(err.Error(), "ZanLauncher.exe") {
		t.Fatalf("expected launcher swap error propagation, got: %v", err)
	}

	// current.json must still point to 1.0.0, root launcher unchanged, owned backup restored.
	var ptr WindowsCurrentPointer
	if err := state.ReadJSON(filepath.Join(root, "current.json"), &ptr); err != nil {
		t.Fatal(err)
	}
	if ptr.Version != "1.0.0" || ptr.AppDir != "app-1.0.0" {
		t.Fatalf("current.json flipped despite launcher swap failure: %+v", ptr)
	}
	launcherBytes, _ := os.ReadFile(filepath.Join(root, "ZanLauncher.exe"))
	if string(launcherBytes) != "OLD_LAUNCHER" {
		t.Fatalf("root launcher modified on failed swap: %q", string(launcherBytes))
	}
	prevOwned, _ := os.ReadFile(filepath.Join(root, "app-2.0.0", "canary"))
	if string(prevOwned) != "PREV_OWNED_2" {
		t.Fatalf("rotated owned app-2.0.0 not restored on rollback: %q", string(prevOwned))
	}
}

func TestPromoteWindowsVersionedApp_SuccessSwapsLauncherAndUnrecordsStaging(t *testing.T) {
	root := t.TempDir()
	writeManifestFixture(t, root, installer.InstallManifest{
		Format:           "zan-manifest-v1",
		Version:          "1.0.0",
		AppDir:           "app-1.0.0",
		OwnedAppDirs:     []string{"app-1.0.0"},
		OwnedStagingDirs: []string{".staging-app-2.0.0-xyz"},
	})
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{
		Version: "1.0.0", AppDir: "app-1.0.0",
	}); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, "ZanLauncher.exe"), []byte("OLD_LAUNCHER"), 0o755); err != nil {
		t.Fatal(err)
	}
	makeDirWithCanary(t, root, "app-1.0.0", "QA")

	staged := makeDirWithCanary(t, root, ".staging-app-2.0.0-xyz", "NEW_VER")
	if err := os.WriteFile(filepath.Join(staged, "ZanLauncher.exe"), []byte("NEW_LAUNCHER"), 0o755); err != nil {
		t.Fatal(err)
	}
	wantTreeSHA, err := tree.HashDirForPlatform(staged, "win32-x64")
	if err != nil {
		t.Fatal(err)
	}

	if err := promoteWindowsVersionedApp(root, staged, "2.0.0", wantTreeSHA, winActivateHooks{}); err != nil {
		t.Fatalf("promoteWindowsVersionedApp failed: %v", err)
	}

	var ptr WindowsCurrentPointer
	if err := state.ReadJSON(filepath.Join(root, "current.json"), &ptr); err != nil {
		t.Fatal(err)
	}
	if ptr.Version != "2.0.0" || ptr.AppDir != "app-2.0.0" {
		t.Fatalf("unexpected current.json: %+v", ptr)
	}
	launcherBytes, _ := os.ReadFile(filepath.Join(root, "ZanLauncher.exe"))
	if string(launcherBytes) != "NEW_LAUNCHER" {
		t.Fatalf("root launcher not updated: %q", string(launcherBytes))
	}
	m, ok, err := installer.ReadMarker(root)
	if err != nil || !ok {
		t.Fatalf("ReadMarker: ok=%v err=%v", ok, err)
	}
	if len(m.OwnedStagingDirs) != 0 {
		t.Fatalf("expected staging dir unrecorded after promotion, got %v", m.OwnedStagingDirs)
	}
	found2 := false
	for _, d := range m.OwnedAppDirs {
		if d == "app-2.0.0" {
			found2 = true
		}
	}
	if !found2 {
		t.Fatalf("app-2.0.0 missing from OwnedAppDirs: %v", m.OwnedAppDirs)
	}
}
