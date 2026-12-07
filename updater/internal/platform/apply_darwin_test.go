//go:build darwin

package platform

import (
	"errors"
	"os"
	"path/filepath"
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
