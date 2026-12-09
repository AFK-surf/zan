package main

import (
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
)

type fakeProbe struct {
	remaining int
	checks    int
}

func (f *fakeProbe) HasActiveBrowserInstance(_ string) bool { return false }

func (f *fakeProbe) WaitOrCheckAlive(_ int, _ time.Duration) (bool, int, bool) {
	f.checks++
	if f.remaining > 0 {
		f.remaining--
		return true, 0, false
	}
	return false, 0, true
}

func TestExecuteRelaunchWaitsAppliesPendingAndLaunches(t *testing.T) {
	td := t.TempDir()
	target := filepath.Join(td, "ZanLauncher.exe")
	if err := os.WriteFile(target, []byte("stub"), 0o755); err != nil {
		t.Fatal(err)
	}
	userData := filepath.Join(td, "Custom User Data")
	paths := state.NewPaths(userData)
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{
		Version:     "0.3.5",
		FromVersion: "0.3.4",
		Method:      "delta",
	}); err != nil {
		t.Fatal(err)
	}

	probe := &fakeProbe{remaining: 3}
	var appliedVer string
	var launchedTarget string
	var launchedUserData string
	now := time.Unix(1000, 0)
	err := executeRelaunch(relaunchOptions{
		UserDataDir: userData,
		WaitPID:     4242,
		Target:      target,
		Timeout:     5 * time.Second,
	}, relaunchDeps{
		probe: probe,
		applyPending: func(_ state.Paths, p state.PendingAppUpdate, callerPID int) error {
			if callerPID != 0 {
				t.Fatalf("expected callerPID=0, got %d", callerPID)
			}
			appliedVer = p.Version
			return nil
		},
		launchTarget: func(path, ud string) error {
			launchedTarget = path
			launchedUserData = ud
			return nil
		},
		sleep:        func(d time.Duration) { now = now.Add(d) },
		now:          func() time.Time { return now },
		pollInterval: 50 * time.Millisecond,
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if probe.checks != 4 {
		t.Fatalf("expected 4 pid checks, got %d", probe.checks)
	}
	if appliedVer != "0.3.5" {
		t.Fatalf("expected pending version 0.3.5 applied, got %q", appliedVer)
	}
	if launchedTarget != target {
		t.Fatalf("expected launch %q, got %q", target, launchedTarget)
	}
	if launchedUserData != userData {
		t.Fatalf("expected custom user-data-dir %q forwarded, got %q", userData, launchedUserData)
	}
}

func TestExecuteRelaunchRetriesOnBundleBusyUntilWatcherYields(t *testing.T) {
	td := t.TempDir()
	target := filepath.Join(td, "Zan.app")
	if err := os.MkdirAll(target, 0o755); err != nil {
		t.Fatal(err)
	}
	userData := filepath.Join(td, "User Data With Spaces")
	paths := state.NewPaths(userData)
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{Version: "0.3.5"}); err != nil {
		t.Fatal(err)
	}

	attempts := 0
	launched := 0
	now := time.Unix(3000, 0)
	err := executeRelaunch(relaunchOptions{
		UserDataDir: userData,
		WaitPID:     77,
		Target:      target,
		Timeout:     time.Second,
	}, relaunchDeps{
		probe: &fakeProbe{remaining: 0},
		applyPending: func(p state.Paths, _ state.PendingAppUpdate, _ int) error {
			attempts++
			if attempts < 3 {
				return errors.New("other processes are still running inside target app bundle: pids=[999]")
			}
			_ = os.Remove(p.PendingFile)
			return nil
		},
		launchTarget: func(_, ud string) error {
			if ud != userData {
				t.Fatalf("expected %q, got %q", userData, ud)
			}
			launched++
			return nil
		},
		sleep:        func(d time.Duration) { now = now.Add(d) },
		now:          func() time.Time { return now },
		pollInterval: 50 * time.Millisecond,
		applyTimeout: time.Second,
	})
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if attempts != 3 || launched != 1 {
		t.Fatalf("expected 3 apply attempts and 1 launch, got attempts=%d launched=%d", attempts, launched)
	}
	if _, statErr := os.Stat(paths.PendingFile); !errors.Is(statErr, os.ErrNotExist) {
		t.Fatalf("expected pending.json removed after apply retry, stat err=%v", statErr)
	}
}

func TestExecuteRelaunchFailsOpenToLaunchIfApplyFails(t *testing.T) {
	td := t.TempDir()
	target := filepath.Join(td, "Zan.app")
	if err := os.MkdirAll(target, 0o755); err != nil {
		t.Fatal(err)
	}
	userData := filepath.Join(td, "UserData")
	paths := state.NewPaths(userData)
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{Version: "0.3.5"}); err != nil {
		t.Fatal(err)
	}

	launched := 0
	err := executeRelaunch(relaunchOptions{
		UserDataDir: userData,
		WaitPID:     123,
		Target:      target,
		Timeout:     time.Second,
	}, relaunchDeps{
		probe: &fakeProbe{remaining: 0},
		applyPending: func(_ state.Paths, _ state.PendingAppUpdate, _ int) error {
			return errors.New("simulated swap failure")
		},
		launchTarget: func(_, _ string) error {
			launched++
			return nil
		},
	})
	if err != nil {
		t.Fatalf("expected fail-open launch on apply error, got %v", err)
	}
	if launched != 1 {
		t.Fatalf("expected exactly 1 launch, got %d", launched)
	}
}

func TestExecuteRelaunchTimeoutSkipsApplyAndLaunch(t *testing.T) {
	td := t.TempDir()
	target := filepath.Join(td, "ZanLauncher.exe")
	if err := os.WriteFile(target, []byte("stub"), 0o755); err != nil {
		t.Fatal(err)
	}
	userData := filepath.Join(td, "UserData")
	paths := state.NewPaths(userData)
	_ = state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{Version: "0.3.5"})

	applied := 0
	launched := 0
	now := time.Unix(2000, 0)
	err := executeRelaunch(relaunchOptions{
		UserDataDir: userData,
		WaitPID:     9999,
		Target:      target,
		Timeout:     200 * time.Millisecond,
	}, relaunchDeps{
		probe:        &fakeProbe{remaining: 100},
		applyPending: func(_ state.Paths, _ state.PendingAppUpdate, _ int) error { applied++; return nil },
		launchTarget: func(_, _ string) error { launched++; return nil },
		sleep:        func(d time.Duration) { now = now.Add(d) },
		now:          func() time.Time { return now },
		pollInterval: 50 * time.Millisecond,
	})
	if err == nil {
		t.Fatal("expected timeout error when browser PID never exits")
	}
	if applied != 0 || launched != 0 {
		t.Fatalf("timeout must skip apply (%d) and launch (%d)", applied, launched)
	}
}

func TestExecuteRelaunchRejectsRelativeTarget(t *testing.T) {
	err := executeRelaunch(relaunchOptions{Target: "ZanLauncher.exe"}, relaunchDeps{})
	if err == nil {
		t.Fatal("expected error for relative target path")
	}
}
