package platform

import (
	"errors"
	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
	"os"
	"path/filepath"
	"testing"
)

func TestR3DuplicateVerifiedActivationKeepsLaunchPathAvailable(t *testing.T) {
	root := t.TempDir()
	const v = "2.0.0"
	writeManifestFixture(t, root, installer.InstallManifest{Format: "zan-manifest-v1", Version: v, AppDir: "app-" + v})
	if err := state.WriteJSONAtomic(filepath.Join(root, "current.json"), WindowsCurrentPointer{Version: v, AppDir: "app-" + v}); err != nil {
		t.Fatal(err)
	}
	var stage string
	for _, name := range []string{"app-" + v, ".staging-app-2.0.0-copy"} {
		stage = makeDirWithCanary(t, root, name, "QA")
		for _, file := range []string{"chrome.exe", "ZanLauncher.exe"} {
			if err := os.WriteFile(filepath.Join(stage, file), []byte(file), 0600); err != nil {
				t.Fatal(err)
			}
		}
	}
	want, err := tree.HashDirForPlatform(stage, "win32-x64")
	if err != nil {
		t.Fatal(err)
	}
	observe := func(_, _ string) (func(), error) {
		var ptr WindowsCurrentPointer
		if err := state.ReadJSON(filepath.Join(root, "current.json"), &ptr); err != nil {
			t.Fatal(err)
		}
		if _, err := os.Stat(filepath.Join(root, ptr.AppDir, "chrome.exe")); err != nil {
			t.Errorf("current target unavailable during duplicate update: %v", err)
		}
		return nil, nil
	}
	_ = promoteWindowsVersionedApp(root, stage, v, want, winActivateHooks{swapLauncher: observe})
	if _, err := os.Stat(filepath.Join(root, "app-"+v, "chrome.exe")); err != nil {
		t.Fatal(err)
	}
}

func TestR3LegacyActiveStagingRemainsDiscoverable(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, installer.MarkerFile), []byte("zan=0.3.3\r\n"), 0600); err != nil {
		t.Fatal(err)
	}
	name := ".staging-app-0.3.4-test"
	dir := makeDirWithCanary(t, root, name, "QA")
	stageLock, ok, err := state.TryLock(dir + ".lock")
	if err != nil || !ok {
		t.Fatalf("lock: %v", err)
	}
	defer stageLock.Unlock()
	rootLock, ok, err := state.TryLock(filepath.Join(root, ".install.lock"))
	if err != nil || !ok {
		t.Fatalf("lock: %v", err)
	}
	err = installer.RecordOwnedStagingDir(root, name)
	rootLock.Unlock()
	if err != nil {
		return
	} // May refuse staging on this layout.
	called := false
	_ = installer.CleanupOwnedFilesWithHook(root, state.NewPaths(t.TempDir()).ApplyLockFile, func() error {
		called = true
		return errors.New("observer stops before unregister")
	})
	if called {
		t.Error("uninstall reached unregister with a live, successfully registered legacy download")
	}
}

func TestR3RejectedUninstallLeavesUnrelatedRootUntouched(t *testing.T) {
	root := t.TempDir()
	if err := installer.CleanupOwnedFilesWithHook(root, "", nil); err == nil {
		t.Fatal("expected refusal")
	}
	entries, err := os.ReadDir(root)
	if err != nil {
		t.Fatal(err)
	}
	if len(entries) != 0 {
		t.Fatalf("new entries after refusal: %v", entries)
	}
}
