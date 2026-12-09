//go:build darwin

package platform

import (
	"os"
	"os/exec"
	"path/filepath"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func createTestBundle(t *testing.T, dir, version string) string {
	t.Helper()
	app := filepath.Join(dir, "Zan.app")
	if err := os.MkdirAll(filepath.Join(app, "Contents", "Resources"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(app, "Contents", "Resources", "marker.txt"), []byte(version), 0o644); err != nil {
		t.Fatal(err)
	}
	return app
}

// TestHelperHoldRelaunchLock runs in a child process to hold the real
// flock + POSIX F_WRLCK lock via state.TryLock until signalled via stdin close.
func TestHelperHoldRelaunchLock(t *testing.T) {
	lockPath := os.Getenv("ZAN_TEST_HOLD_LOCK_PATH")
	readyPath := os.Getenv("ZAN_TEST_HOLD_LOCK_READY")
	if lockPath == "" {
		return
	}
	lk, ok, err := state.TryLock(lockPath)
	if err != nil || !ok {
		t.Fatalf("child failed to acquire lock: ok=%v err=%v", ok, err)
	}
	defer lk.Unlock()
	lk.WritePID()
	if readyPath != "" {
		_ = os.WriteFile(readyPath, []byte("locked"), 0o600)
	}
	// Block until parent closes stdin (or kills us).
	buf := make([]byte, 1)
	_, _ = os.Stdin.Read(buf)
}

func spawnLockHolder(t *testing.T, lockPath string) (*exec.Cmd, func()) {
	t.Helper()
	ready := lockPath + ".ready"
	cmd := exec.Command(os.Args[0], "-test.run=^TestHelperHoldRelaunchLock$")
	cmd.Env = append(os.Environ(),
		"ZAN_TEST_HOLD_LOCK_PATH="+lockPath,
		"ZAN_TEST_HOLD_LOCK_READY="+ready,
	)
	stdin, err := cmd.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if _, err := os.Stat(ready); err == nil {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if _, err := os.Stat(ready); err != nil {
		_ = stdin.Close()
		_ = cmd.Process.Kill()
		_, _ = cmd.Process.Wait()
		t.Fatalf("lock holder did not become ready: %v", err)
	}
	release := func() {
		_ = stdin.Close()
		_ = cmd.Wait()
	}
	return cmd, release
}

func TestWaitForBundleIdleAndApply_SurvivesCanceledRelaunchAndYieldsOnExit(t *testing.T) {
	// 1. Cancel-quit scenario: browser stays alive while a separate relaunch
	//    process holds relaunch.lock and then releases it (timeout on cancel).
	//    Watcher MUST stay alive and still apply once the browser actually exits!
	td := t.TempDir()
	installDir := filepath.Join(td, "install")
	stagedDir := filepath.Join(td, "staged")
	installApp := createTestBundle(t, installDir, "0.3.0")
	stagedApp := createTestBundle(t, stagedDir, "0.3.1")
	stagedHash, err := tree.HashDir(stagedApp)
	if err != nil {
		t.Fatal(err)
	}
	userData := filepath.Join(td, "UserData")
	p := state.NewPaths(userData)
	pending := state.PendingAppUpdate{
		Version:     "0.3.1",
		FromVersion: "0.3.0",
		TreeSHA256:  stagedHash,
		StagedPath:  stagedApp,
		InstallPath: installApp,
		Method:      "delta",
	}
	if err := state.WriteJSONAtomic(p.PendingFile, pending); err != nil {
		t.Fatal(err)
	}

	browser := exec.Command("/bin/sleep", "30")
	if err := browser.Start(); err != nil {
		t.Fatal(err)
	}
	defer func() {
		_ = browser.Process.Kill()
		_, _ = browser.Process.Wait()
	}()

	_, releaseHolder := spawnLockHolder(t, p.RelaunchLockFile)
	released := false
	defer func() {
		if !released {
			releaseHolder()
		}
	}()

	// Verify read-only F_GETLK probe sees the holder PID without blocking TryLock semantics.
	if pid, held := state.QueryLockHolderPID(p.RelaunchLockFile); !held || pid <= 0 {
		t.Fatalf("expected QueryLockHolderPID to report active holder, got pid=%d held=%v", pid, held)
	}

	done := make(chan error, 1)
	go func() {
		done <- WaitForBundleIdleAndApply(p, pending, browser.Process.Pid, 10*time.Second, false)
	}()

	select {
	case werr := <-done:
		t.Fatalf("watcher exited prematurely while browser was alive during canceled relaunch: err=%v", werr)
	case <-time.After(600 * time.Millisecond):
	}

	// Simulate relaunch timing out and releasing relaunch.lock while browser stays alive.
	releaseHolder()
	released = true
	select {
	case werr := <-done:
		t.Fatalf("watcher exited while browser was still alive after relaunch unlock: err=%v", werr)
	case <-time.After(350 * time.Millisecond):
	}

	// Now the user actually quits -> watcher MUST complete the swap!
	_ = browser.Process.Kill()
	_, _ = browser.Process.Wait()

	select {
	case werr := <-done:
		if werr != nil {
			t.Fatalf("expected watcher to apply staged update after real exit, got %v", werr)
		}
	case <-time.After(5 * time.Second):
		t.Fatal("timed out waiting for watcher to apply after browser exit")
	}

	got, err := os.ReadFile(filepath.Join(installApp, "Contents", "Resources", "marker.txt"))
	if err != nil || string(got) != "0.3.1" {
		t.Fatalf("expected swapped bundle 0.3.1, got %q err=%v", string(got), err)
	}

	// 2. Normal-quit handoff: browser exits while a separate relaunch process
	//    still holds relaunch.lock -> watcher yields immediately via lock-free
	//    F_GETLK without touching pending.json or contending with TryLock.
	td2 := t.TempDir()
	installApp2 := createTestBundle(t, filepath.Join(td2, "install"), "0.3.0")
	stagedApp2 := createTestBundle(t, filepath.Join(td2, "staged"), "0.3.1")
	p2 := state.NewPaths(filepath.Join(td2, "UserData"))
	pending2 := state.PendingAppUpdate{
		Version:     "0.3.1",
		FromVersion: "0.3.0",
		StagedPath:  stagedApp2,
		InstallPath: installApp2,
	}
	if err := state.WriteJSONAtomic(p2.PendingFile, pending2); err != nil {
		t.Fatal(err)
	}
	_, releaseHolder2 := spawnLockHolder(t, p2.RelaunchLockFile)
	defer releaseHolder2()

	browser2 := exec.Command("/bin/sleep", "30")
	if err := browser2.Start(); err != nil {
		t.Fatal(err)
	}
	_ = browser2.Process.Kill()
	_, _ = browser2.Process.Wait()

	if err := WaitForBundleIdleAndApply(p2, pending2, browser2.Process.Pid, 5*time.Second, false); err != nil {
		t.Fatalf("expected watcher to yield cleanly when browser exited under relaunch.lock, got %v", err)
	}
	if _, statErr := os.Stat(p2.PendingFile); statErr != nil {
		t.Fatalf("yielding watcher must leave pending.json intact for relaunch helper, err=%v", statErr)
	}

	// 3. Post-swap status.json write failure keeps pending.json with Swapped=true
	//    so a subsequent ApplyStagedMacApp retry finishes status + cleanup without re-swapping.
	td3 := t.TempDir()
	installApp3 := createTestBundle(t, filepath.Join(td3, "install"), "0.3.0")
	stagedApp3 := createTestBundle(t, filepath.Join(td3, "staged"), "0.3.1")
	stagedHash3, err := tree.HashDir(stagedApp3)
	if err != nil {
		t.Fatal(err)
	}
	p3 := state.NewPaths(filepath.Join(td3, "UserData"))
	pending3 := state.PendingAppUpdate{
		Version:     "0.3.1",
		FromVersion: "0.3.0",
		TreeSHA256:  stagedHash3,
		StagedPath:  stagedApp3,
		InstallPath: installApp3,
		Method:      "delta",
	}
	if err := state.WriteJSONAtomic(p3.PendingFile, pending3); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(p3.StatusFile, 0o700); err != nil {
		t.Fatal(err)
	}
	if err := ApplyStagedMacApp(p3, pending3, 0, false); err == nil {
		t.Fatal("expected ApplyStagedMacApp to return error when status.json is unwritable")
	}
	var swappedPending state.PendingAppUpdate
	if err := state.ReadJSON(p3.PendingFile, &swappedPending); err != nil || !swappedPending.Swapped {
		t.Fatalf("expected pending.json preserved with Swapped=true after status write error, got %+v err=%v", swappedPending, err)
	}
	_ = os.Remove(p3.StatusFile)
	if err := ApplyStagedMacApp(p3, swappedPending, 0, false); err != nil {
		t.Fatalf("retry ApplyStagedMacApp after clearing status obstacle failed: %v", err)
	}
	if _, statErr := os.Stat(p3.PendingFile); !os.IsNotExist(statErr) {
		t.Fatalf("expected pending.json removed after retry succeeded, err=%v", statErr)
	}
	var finalStatus state.UpdateStatus
	if err := state.ReadJSON(p3.StatusFile, &finalStatus); err != nil || finalStatus.State != "up_to_date" || finalStatus.CurrentVersion != "0.3.1" {
		t.Fatalf("expected final status up_to_date/0.3.1, got %+v err=%v", finalStatus, err)
	}
	got3, err := os.ReadFile(filepath.Join(installApp3, "Contents", "Resources", "marker.txt"))
	if err != nil || string(got3) != "0.3.1" {
		t.Fatalf("bundle must remain 0.3.1 after status-only retry, got %q err=%v", string(got3), err)
	}

	// 4. Read-only updates/ directory (unable to write pending.Swapped OR status.json
	//    after atomic swap): once writable again, ApplyStagedMacApp detects staged path
	//    gone + installed TreeSHA256 match and finishes status + cleanup without re-swap.
	td4 := t.TempDir()
	installApp4 := createTestBundle(t, filepath.Join(td4, "install"), "0.3.0")
	stagedApp4 := createTestBundle(t, filepath.Join(td4, "staged"), "0.3.1")
	stagedHash4, err := tree.HashDir(stagedApp4)
	if err != nil {
		t.Fatal(err)
	}
	p4 := state.NewPaths(filepath.Join(td4, "UserData"))
	pending4 := state.PendingAppUpdate{
		Version:     "0.3.1",
		FromVersion: "0.3.0",
		TreeSHA256:  stagedHash4,
		StagedPath:  stagedApp4,
		InstallPath: installApp4,
		Method:      "delta",
	}
	if err := state.WriteJSONAtomic(p4.PendingFile, pending4); err != nil {
		t.Fatal(err)
	}
	// Pre-create ApplyLockFile so TryLock succeeds while updates/ is read-only.
	if err := os.WriteFile(p4.ApplyLockFile, nil, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.Chmod(p4.UpdatesDir, 0o500); err != nil {
		t.Fatal(err)
	}
	defer func() { _ = os.Chmod(p4.UpdatesDir, 0o700) }()
	if err := ApplyStagedMacApp(p4, pending4, 0, false); err == nil {
		t.Fatal("expected ApplyStagedMacApp to return error while updates/ is read-only")
	}
	if err := os.Chmod(p4.UpdatesDir, 0o700); err != nil {
		t.Fatal(err)
	}
	var rawPending4 state.PendingAppUpdate
	if err := state.ReadJSON(p4.PendingFile, &rawPending4); err != nil {
		t.Fatalf("expected pending.json still readable after read-only failure: %v", err)
	}
	if rawPending4.Swapped {
		t.Fatal("expected pending.Swapped to remain false when updates/ was read-only")
	}
	if err := ApplyStagedMacApp(p4, rawPending4, 0, false); err != nil {
		t.Fatalf("retry ApplyStagedMacApp after restoring updates/ permissions failed: %v", err)
	}
	if _, statErr := os.Stat(p4.PendingFile); !os.IsNotExist(statErr) {
		t.Fatalf("expected pending.json removed after read-only recovery retry, err=%v", statErr)
	}
	var finalStatus4 state.UpdateStatus
	if err := state.ReadJSON(p4.StatusFile, &finalStatus4); err != nil || finalStatus4.State != "up_to_date" || finalStatus4.CurrentVersion != "0.3.1" {
		t.Fatalf("expected final status up_to_date/0.3.1 after read-only recovery, got %+v err=%v", finalStatus4, err)
	}
}
