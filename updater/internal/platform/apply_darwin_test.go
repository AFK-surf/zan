//go:build darwin

package platform

import (
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func TestMacOS_AtomicRenameSwapAndApply(t *testing.T) {
	if err := CheckInstallWritable("/Volumes/Zan 0.3.0/Zan.app"); !errors.Is(err, ErrReadOnlyInstall) {
		t.Fatalf("expected ErrReadOnlyInstall for /Volumes, got %v", err)
	}
	if err := CheckInstallWritable("/private/var/folders/xx/AppTranslocation/ABC/d/Zan.app"); !errors.Is(err, ErrReadOnlyInstall) {
		t.Fatalf("expected ErrReadOnlyInstall for AppTranslocation, got %v", err)
	}

	root := t.TempDir()
	appPath := filepath.Join(root, "Zan.app")
	stagedPath := filepath.Join(root, "staged-0.3.1", "Zan.app")
	_ = os.MkdirAll(filepath.Join(appPath, "Contents"), 0o755)
	_ = os.MkdirAll(filepath.Join(stagedPath, "Contents"), 0o755)
	_ = os.WriteFile(filepath.Join(appPath, "Contents", "ver"), []byte("0.3.0"), 0o644)
	_ = os.WriteFile(filepath.Join(stagedPath, "Contents", "ver"), []byte("0.3.1"), 0o644)

	wantTree, err := tree.HashDir(stagedPath)
	if err != nil {
		t.Fatal(err)
	}

	paths := state.NewPaths(t.TempDir())
	pending := state.PendingAppUpdate{
		Version:     "0.3.1",
		FromVersion: "0.3.0",
		TreeSHA256:  wantTree,
		StagedPath:  stagedPath,
		InstallPath: appPath,
	}
	if err := state.WriteJSONAtomic(paths.PendingFile, pending); err != nil {
		t.Fatal(err)
	}

	// Simulate MkdirTemp 0700 on stagedPath to assert P1-3 restores 0755 on swapped Zan.app.
	_ = os.Chmod(stagedPath, 0o700)

	if err := ApplyStagedMacApp(paths, pending, os.Getppid(), false); err != nil {
		t.Fatalf("ApplyStagedMacApp failed: %v", err)
	}

	st, err := os.Stat(appPath)
	if err != nil || st.Mode().Perm() != 0o755 {
		t.Fatalf("expected swapped Zan.app mode 0755 (P1-3), got %o (err=%v)", st.Mode().Perm(), err)
	}

	gotVer, err := os.ReadFile(filepath.Join(appPath, "Contents", "ver"))
	if err != nil || string(gotVer) != "0.3.1" {
		t.Fatalf("expected swapped app to be 0.3.1, got %q (err=%v)", string(gotVer), err)
	}
	backupVer, err := os.ReadFile(filepath.Join(root, ".Zan.app.backup-0.3.0", "Contents", "ver"))
	if err != nil || string(backupVer) != "0.3.0" {
		t.Fatalf("expected backup app to contain 0.3.0, got %q (err=%v)", string(backupVer), err)
	}

	CleanupOldBackups(appPath)
	if _, err := os.Stat(filepath.Join(root, ".Zan.app.backup-0.3.0")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected CleanupOldBackups to remove old backup, err=%v", err)
	}
}

func TestMacOS_ReadOnlyAndTranslocationReadableErrors(t *testing.T) {
	translocated := "/private/var/folders/4x/abc/T/AppTranslocation/11111111-2222-3333-4444-555555555555/d/Zan.app"

	// 1. Real writable .app passes CheckInstallWritable.
	appsDir := t.TempDir()
	realApp := filepath.Join(appsDir, "Zan.app")
	if err := os.MkdirAll(filepath.Join(realApp, "Contents"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := CheckInstallWritable(realApp); err != nil {
		t.Fatalf("expected writable .app to pass CheckInstallWritable, got err=%v", err)
	}

	// 2. /Volumes/ (read-only DMG) returns clean human-readable error without leaking path.
	if err := CheckInstallWritable("/Volumes/Zan 0.5.3/Zan.app"); !errors.Is(err, ErrReadOnlyInstall) {
		t.Fatalf("expected ErrReadOnlyInstall for /Volumes, got %v", err)
	} else if strings.Contains(err.Error(), "/Volumes/") || !strings.Contains(err.Error(), "Move Zan.app to Applications") {
		t.Fatalf("expected clean human-readable message, got %q", err.Error())
	}

	// 3. Unresolved AppTranslocation path returns clean human-readable error without leaking /private/var/folders/.
	if err := CheckInstallWritable(translocated); !errors.Is(err, ErrReadOnlyInstall) {
		t.Fatalf("expected ErrReadOnlyInstall for AppTranslocation, got %v", err)
	} else if strings.Contains(err.Error(), "/private/var/folders/") || !strings.Contains(err.Error(), "Move Zan.app to Applications") {
		t.Fatalf("error must not leak raw translocation path: %q", err.Error())
	}
}

func TestMacOS_HasProcessesInsideBundlesCoversTranslocatedUUIDChangesAndLegacyPending(t *testing.T) {
	realApp := "/Applications/Zan.app"
	transUUID1 := "/private/var/folders/4x/abc/T/AppTranslocation/11111111-2222-3333-4444-555555555555/d/Zan.app"
	transUUID2 := "/private/var/folders/4x/abc/T/AppTranslocation/99999999-8888-7777-6666-555555555555/d/Zan.app"

	psOut := strings.Join([]string{
		"  101 /System/Library/CoreServices/Finder.app/Contents/MacOS/Finder",
		"  202 " + transUUID2 + "/Contents/MacOS/Chromium",
		"  203 " + transUUID2 + "/Contents/Frameworks/Chromium Framework.framework/Helpers/Chromium Helper.app/Contents/MacOS/Chromium Helper",
		"  204 " + transUUID2 + "/Contents/MacOS/zan-updater",
		"  305 " + realApp + "/Contents/MacOS/ZanLauncher",
	}, "\n")

	// 1. Translocation UUID rotated between stage (UUID-1) and relaunch/cold-start (UUID-2):
	//    ExtraRunningPaths carries the live UUID-2 mount so helper processes are still detected.
	pendingRotated := state.PendingAppUpdate{
		InstallPath:       realApp,
		RunningBundlePath: transUUID1,
		ExtraRunningPaths: []string{transUUID2},
	}
	rootsRotated := bundlePathsForPending(pendingRotated)
	if len(rootsRotated) != 3 {
		t.Fatalf("expected 3 unique bundle roots (install + UUID-1 + UUID-2), got %v", rootsRotated)
	}
	got := findProcessesInsideRoots(psOut, rootsRotated, map[int]bool{204: true, 305: true})
	if !slices.Equal(got, []int{202, 203}) {
		t.Fatalf("expected rotated translocated browser+helper PIDs [202 203], got %v", got)
	}

	// 2. Legacy pending.json (missing RunningBundlePath) with live --running-bundle-dir in ExtraRunningPaths:
	pendingLegacy := state.PendingAppUpdate{
		InstallPath:       realApp,
		ExtraRunningPaths: []string{transUUID2},
	}
	rootsLegacy := bundlePathsForPending(pendingLegacy)
	if len(rootsLegacy) != 2 {
		t.Fatalf("expected 2 roots for legacy pending + live running bundle, got %v", rootsLegacy)
	}
	gotLegacy := findProcessesInsideRoots(psOut, rootsLegacy, map[int]bool{204: true, 305: true})
	if !slices.Equal(gotLegacy, []int{202, 203}) {
		t.Fatalf("expected legacy pending + ExtraRunningPaths to detect [202 203], got %v", gotLegacy)
	}

	// 3. Once all translocated and install-path processes exit (or are excluded), bundle is idle.
	gotIdle := findProcessesInsideRoots(psOut, rootsRotated, map[int]bool{202: true, 203: true, 204: true, 305: true})
	if len(gotIdle) != 0 {
		t.Fatalf("expected no busy PIDs when all excluded, got %v", gotIdle)
	}
}
