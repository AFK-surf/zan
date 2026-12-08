package platform

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func TestR5StagingLockAcrossLegacyPromotion(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, installer.MarkerFile), []byte("zan=0.3.3\r\n"), 0600); err != nil {
		t.Fatal(err)
	}
	makeDirWithCanary(t, root, "app-0.3.3", "QA")
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: "0.3.3", AppDir: "app-0.3.3"}); err != nil {
		t.Fatal(err)
	}
	const active = ".staging-app-0.3.4-other"
	stage := makeDirWithCanary(t, root, active, "download in progress")
	lk, ok, err := state.TryLock(stage + ".lock")
	if err != nil || !ok {
		t.Fatalf("lock unavailable: %v", err)
	}
	defer lk.Unlock()
	acquireRoot := func() *state.FileLock {
		t.Helper()
		lock, ok, err := state.TryLock(filepath.Join(root, ".install.lock"))
		if err != nil || !ok {
			t.Fatalf("root lock: %v", err)
		}
		return lock
	}
	rootLock := acquireRoot()
	if err := installer.RecordOwnedStagingDir(root, active); err != nil {
		t.Fatal(err)
	}
	rootLock.Unlock()
	checkBlocked := func(phase string) {
		t.Helper()
		called := false
		err := installer.CleanupOwnedFilesWithHook(root, state.NewPaths(t.TempDir()).ApplyLockFile, func() error {
			called = true
			return nil
		})
		if err == nil || called {
			t.Fatalf("%s: uninstall with live download reached callback=%v, err=%v", phase, called, err)
		}
	}
	checkBlocked("before promotion")
	sibling := makeDirWithCanary(t, root, ".staging-app-0.3.4-first", "completed download")
	if err := os.WriteFile(filepath.Join(sibling, "chrome.exe"), []byte("QA"), 0600); err != nil {
		t.Fatal(err)
	}
	sha, err := tree.HashDirForPlatform(sibling, "win32-x64")
	if err != nil {
		t.Fatal(err)
	}
	rootLock = acquireRoot()
	if err := installer.RecordOwnedStagingDir(root, filepath.Base(sibling)); err != nil {
		t.Fatal(err)
	}
	if err := promoteWindowsVersionedApp(root, sibling, "0.3.4", sha, winActivateHooks{}); err != nil {
		t.Fatal(err)
	}
	rootLock.Unlock()
	checkBlocked("after promotion")
}
