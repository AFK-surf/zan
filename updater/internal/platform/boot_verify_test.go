package platform

import (
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
)

type fakeProbe struct {
	activeBrowser bool
	alive         bool
	exitCode      int
	hasExitCode   bool
}

func (f fakeProbe) HasActiveBrowserInstance(_ string) bool { return f.activeBrowser }
func (f fakeProbe) WaitOrCheckAlive(_ int, _ time.Duration) (bool, int, bool) {
	return f.alive, f.exitCode, f.hasExitCode
}

func setupShellEnv(t *testing.T, bundleVer, layerAVer string) (state.Paths, state.BundleVersion, string) {
	t.Helper()
	ud := t.TempDir()
	p := state.NewPaths(ud)
	bundled := filepath.Join(t.TempDir(), "bundled-shell")
	_ = os.MkdirAll(bundled, 0o755)
	_ = os.WriteFile(filepath.Join(bundled, "index.html"), []byte("bundled"), 0o644)

	layerADir := filepath.Join(p.ShellVersions, layerAVer)
	_ = os.MkdirAll(layerADir, 0o755)
	_ = os.WriteFile(filepath.Join(layerADir, "index.html"), []byte("layerA-"+layerAVer), 0o644)

	bv := state.BundleVersion{Version: bundleVer, EngineVersion: "0.3.0-m159.0.8154.59", Platform: "darwin-arm64"}
	active := state.ShellActive{
		Version:       layerAVer,
		EngineVersion: bv.EngineVersion,
		PendingVerify: true,
		BootFailures:  0,
	}
	if err := state.WriteJSONAtomic(p.ShellActiveFile, active); err != nil {
		t.Fatal(err)
	}
	return p, bv, bundled
}

func TestResolveShellAndVerifyBoot_SingleInstanceRendezvousNotCountedAsCrash(t *testing.T) {
	// P1-B: Existing instance running + 3 link clicks MUST keep bootFailures == 0.
	p, bv, bundled := setupShellEnv(t, "0.3.0", "0.3.1")
	runningProbe := fakeProbe{activeBrowser: true, alive: false, exitCode: ChromiumResultProcessNotified, hasExitCode: true}

	for i := 0; i < 3; i++ {
		_, ver, usedA, inc := ResolveShellSelection(p, bv, bundled, runningProbe)
		if !usedA || ver != "0.3.1" || inc {
			t.Fatalf("click %d: expected Layer A without incrementing bootFailures (usedA=%v ver=%s inc=%v)", i, usedA, ver, inc)
		}
	}
	var active state.ShellActive
	_ = state.ReadJSON(p.ShellActiveFile, &active)
	if active.BootFailures != 0 {
		t.Fatalf("expected bootFailures == 0 after 3 rendezvous clicks, got %d", active.BootFailures)
	}

	// Cold launch that exits with ChromiumResultProcessNotified (20) also reverts increment.
	coldIncProbe := fakeProbe{activeBrowser: false, alive: false, exitCode: ChromiumResultProcessNotified, hasExitCode: true}
	_, _, usedA, inc := ResolveShellSelection(p, bv, bundled, coldIncProbe)
	if !usedA || !inc {
		t.Fatalf("expected cold launch to increment bootFailures")
	}
	if err := VerifyBoot(p, "0.3.1", 12345, time.Millisecond, coldIncProbe); err != nil {
		t.Fatal(err)
	}
	_ = state.ReadJSON(p.ShellActiveFile, &active)
	if active.BootFailures != 0 {
		t.Fatalf("expected rendezvous exit code 20 to undo bootFailures increment, got %d", active.BootFailures)
	}
}

func TestResolveShellAndVerifyBoot_CrashRollbackAndHealthyClear(t *testing.T) {
	// Two genuine crashes trigger automatic rollback to bundled shell.
	p, bv, bundled := setupShellEnv(t, "0.3.0", "0.3.1")
	crashProbe := fakeProbe{activeBrowser: false, alive: false, exitCode: 1, hasExitCode: true}

	for attempt := 1; attempt <= 2; attempt++ {
		_, _, usedA, inc := ResolveShellSelection(p, bv, bundled, crashProbe)
		if !usedA || !inc {
			t.Fatalf("attempt %d: expected Layer A selection + failure count", attempt)
		}
		_ = VerifyBoot(p, "0.3.1", 999, time.Millisecond, crashProbe)
	}
	// 3rd launch MUST fall back to bundled shell.
	selDir, selVer, usedA, _ := ResolveShellSelection(p, bv, bundled, crashProbe)
	if usedA || selDir != bundled || selVer != "0.3.0" {
		t.Fatalf("expected rollback to bundled shell after 2 crashes, got dir=%s ver=%s usedA=%v", selDir, selVer, usedA)
	}

	// Healthy survival clears pendingVerify and bootFailures.
	p2, bv2, bundled2 := setupShellEnv(t, "0.3.0", "0.3.1")
	_ = os.MkdirAll(p2.ShellRuntimeDir, 0o700)
	healthyProbe := fakeProbe{activeBrowser: false, alive: true}
	_, _, _, _ = ResolveShellSelection(p2, bv2, bundled2, healthyProbe)
	if err := VerifyBoot(p2, "0.3.1", 888, time.Millisecond, healthyProbe); err != nil {
		t.Fatal(err)
	}
	var st state.ShellActive
	_ = state.ReadJSON(p2.ShellActiveFile, &st)
	if st.PendingVerify || st.BootFailures != 0 {
		t.Fatalf("expected healthy boot to clear pendingVerify & bootFailures, got %+v", st)
	}
	var updStatus state.UpdateStatus
	if err := state.ReadJSON(p2.StatusFile, &updStatus); err != nil {
		t.Fatalf("expected VerifyBoot to update status.json, got err=%v", err)
	}
	if updStatus.State != "up_to_date" || updStatus.CurrentVersion != "0.3.1" || updStatus.AvailableVersion != "" {
		t.Fatalf("expected VerifyBoot status up_to_date/0.3.1, got %+v", updStatus)
	}
	var mirrorStatus state.UpdateStatus
	if err := state.ReadJSON(filepath.Join(p2.ShellRuntimeDir, "update-status.json"), &mirrorStatus); err != nil {
		t.Fatalf("expected VerifyBoot to mirror update-status.json, got err=%v", err)
	}
	if mirrorStatus.State != "up_to_date" || mirrorStatus.CurrentVersion != "0.3.1" {
		t.Fatalf("expected mirrored status up_to_date/0.3.1, got %+v", mirrorStatus)
	}

	// Higher-version pending.json (0.3.2) MUST NOT be clobbered by VerifyBoot(0.3.1).
	pPending, bvPending, bundledPending := setupShellEnv(t, "0.3.0", "0.3.1")
	_ = state.WriteJSONAtomic(pPending.PendingFile, state.PendingAppUpdate{
		Version: "0.3.2", FromVersion: "0.3.0", Method: "delta",
		DownloadedBytes: 1234, FullArchiveBytes: 12340,
	})
	_ = state.WriteStatus(pPending, state.UpdateStatus{
		State: "staged_app", CurrentVersion: "0.3.0", BundleVersion: "0.3.0", AvailableVersion: "0.3.2",
	})
	_, _, _, _ = ResolveShellSelection(pPending, bvPending, bundledPending, healthyProbe)
	if err := VerifyBoot(pPending, "0.3.1", 889, time.Millisecond, healthyProbe); err != nil {
		t.Fatal(err)
	}
	var preserved state.UpdateStatus
	if err := state.ReadJSON(pPending.StatusFile, &preserved); err != nil {
		t.Fatal(err)
	}
	if preserved.State != "staged_app" || preserved.AvailableVersion != "0.3.2" || preserved.CurrentVersion != "0.3.1" {
		t.Fatalf("VerifyBoot must preserve newer staged 0.3.2 while updating currentVersion to 0.3.1, got %+v", preserved)
	}

	// Transient status.json write failure returns an error and leaves pendingVerify
	// intact so a subsequent retry succeeds and writes canonical + mirrored status.
	pFail, bvFail, bundledFail := setupShellEnv(t, "0.3.0", "0.3.1")
	_, _, _, _ = ResolveShellSelection(pFail, bvFail, bundledFail, healthyProbe)
	if err := os.MkdirAll(pFail.StatusFile, 0o700); err != nil {
		t.Fatal(err)
	}
	if err := VerifyBoot(pFail, "0.3.1", 890, time.Millisecond, healthyProbe); err == nil {
		t.Fatal("expected VerifyBoot to return error when status.json write fails")
	}
	var stillPending state.ShellActive
	_ = state.ReadJSON(pFail.ShellActiveFile, &stillPending)
	if !stillPending.PendingVerify {
		t.Fatal("pendingVerify must remain true when status.json write fails")
	}
	_ = os.Remove(pFail.StatusFile)
	if err := VerifyBoot(pFail, "0.3.1", 890, time.Millisecond, healthyProbe); err != nil {
		t.Fatalf("retry VerifyBoot after clearing write obstacle failed: %v", err)
	}
	var retried state.UpdateStatus
	if err := state.ReadJSON(pFail.StatusFile, &retried); err != nil || retried.State != "up_to_date" {
		t.Fatalf("expected retried VerifyBoot to write up_to_date status, got %+v err=%v", retried, err)
	}

	// Mirror-only write failure also fails VerifyBoot and keeps pendingVerify until cleared.
	pMir, bvMir, bundledMir := setupShellEnv(t, "0.3.0", "0.3.1")
	mirrorPath := filepath.Join(pMir.ShellRuntimeDir, "update-status.json")
	if err := os.MkdirAll(mirrorPath, 0o700); err != nil {
		t.Fatal(err)
	}
	_, _, _, _ = ResolveShellSelection(pMir, bvMir, bundledMir, healthyProbe)
	if err := VerifyBoot(pMir, "0.3.1", 891, time.Millisecond, healthyProbe); err == nil {
		t.Fatal("expected VerifyBoot to return error when mirror update-status.json write fails")
	}
	var mirPending state.ShellActive
	_ = state.ReadJSON(pMir.ShellActiveFile, &mirPending)
	if !mirPending.PendingVerify {
		t.Fatal("pendingVerify must remain true when mirror status write fails")
	}
	_ = os.Remove(mirrorPath)
	if err := VerifyBoot(pMir, "0.3.1", 891, time.Millisecond, healthyProbe); err != nil {
		t.Fatalf("retry VerifyBoot after clearing mirror obstacle failed: %v", err)
	}
	var mirRetried state.UpdateStatus
	if err := state.ReadJSON(mirrorPath, &mirRetried); err != nil || mirRetried.State != "up_to_date" {
		t.Fatalf("expected retried VerifyBoot to write mirror status, got %+v err=%v", mirRetried, err)
	}

	// Manual DMG/Setup upgrade to 0.3.2 supersedes older 0.3.1 Layer A automatically.
	p3, _, bundled3 := setupShellEnv(t, "0.3.2", "0.3.1")
	bv3 := state.BundleVersion{Version: "0.3.2", EngineVersion: "0.3.0-m159.0.8154.59", Platform: "darwin-arm64"}
	selDir3, selVer3, usedA3, _ := ResolveShellSelection(p3, bv3, bundled3, healthyProbe)
	if usedA3 || selDir3 != bundled3 || selVer3 != "0.3.2" {
		t.Fatalf("expected newer bundle 0.3.2 to supersede stale 0.3.1 Layer A")
	}
}
