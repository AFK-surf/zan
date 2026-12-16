//go:build darwin

package main

import (
	"os"
	"path/filepath"
	"slices"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
)

func TestExecuteRelaunchDarwinPrefersBoundRealInstallPathOverTranslocatedTarget(t *testing.T) {
	td := t.TempDir()
	translocatedTarget := filepath.Join(td, "AppTranslocation", "UUID-1", "d", "Zan.app")
	realApp := filepath.Join(td, "Applications", "Zan.app")
	if err := os.MkdirAll(translocatedTarget, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(realApp, 0o755); err != nil {
		t.Fatal(err)
	}
	userData := filepath.Join(td, "UserData")
	paths := state.NewPaths(userData)
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{
		Version:           "0.5.3",
		InstallPath:       realApp,
		RunningBundlePath: translocatedTarget,
	}); err != nil {
		t.Fatal(err)
	}

	var gotTarget string
	var gotExtra []string
	err := executeRelaunch(relaunchOptions{
		UserDataDir:      userData,
		WaitPID:          5150,
		Target:           translocatedTarget,
		RunningBundleDir: translocatedTarget,
		Timeout:          time.Second,
	}, relaunchDeps{
		probe: &fakeProbe{remaining: 0},
		applyPending: func(_ state.Paths, p state.PendingAppUpdate, _ int) error {
			gotExtra = append([]string(nil), p.ExtraRunningPaths...)
			return nil
		},
		launchTarget: func(target, _ string) error {
			gotTarget = target
			return nil
		},
	})
	if err != nil {
		t.Fatalf("executeRelaunch failed: %v", err)
	}
	if gotTarget != realApp {
		t.Fatalf("expected relaunch to open real install path %q, got %q", realApp, gotTarget)
	}
	if !slices.Equal(gotExtra, []string{translocatedTarget}) {
		t.Fatalf("expected ExtraRunningPaths=[%q], got %v", translocatedTarget, gotExtra)
	}
}

func TestExecuteRelaunchDarwinSkipsPendingForDifferentInstallSharingUserData(t *testing.T) {
	td := t.TempDir()
	appA := filepath.Join(td, "Applications", "ZanA.app")
	appB := filepath.Join(td, "Applications", "ZanB.app")
	transB := filepath.Join(td, "AppTranslocation", "UUID-B", "d", "ZanB.app")
	for _, dir := range []string{appA, appB, transB} {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	userData := filepath.Join(td, "UserData")
	paths := state.NewPaths(userData)
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{
		Version:           "0.5.3",
		InstallPath:       appA,
		RunningBundlePath: filepath.Join(td, "AppTranslocation", "UUID-A", "d", "ZanA.app"),
	}); err != nil {
		t.Fatal(err)
	}

	// 1. Relaunching real App B must NOT apply App A's pending update.
	applied := 0
	var launchedTarget string
	if err := executeRelaunch(relaunchOptions{
		UserDataDir: userData,
		WaitPID:     6001,
		Target:      appB,
		Timeout:     time.Second,
	}, relaunchDeps{
		probe: &fakeProbe{remaining: 0},
		applyPending: func(_ state.Paths, _ state.PendingAppUpdate, _ int) error {
			applied++
			return nil
		},
		launchTarget: func(target, _ string) error {
			launchedTarget = target
			return nil
		},
	}); err != nil {
		t.Fatalf("executeRelaunch for appB failed: %v", err)
	}
	if applied != 0 {
		t.Fatalf("expected 0 apply attempts for mismatched appB, got %d", applied)
	}
	if launchedTarget != appB {
		t.Fatalf("expected launch of %q, got %q", appB, launchedTarget)
	}

	// 2. Relaunching translocated App B must NOT blindly redirect to App A.
	applied = 0
	launchedTarget = ""
	if err := executeRelaunch(relaunchOptions{
		UserDataDir: userData,
		WaitPID:     6002,
		Target:      transB,
		Timeout:     time.Second,
	}, relaunchDeps{
		probe: &fakeProbe{remaining: 0},
		applyPending: func(_ state.Paths, _ state.PendingAppUpdate, _ int) error {
			applied++
			return nil
		},
		launchTarget: func(target, _ string) error {
			launchedTarget = target
			return nil
		},
	}); err != nil {
		t.Fatalf("executeRelaunch for transB failed: %v", err)
	}
	if applied != 0 {
		t.Fatalf("expected 0 apply attempts for mismatched translocated transB, got %d", applied)
	}
	if launchedTarget != transB {
		t.Fatalf("expected launch of %q without cross-install redirect, got %q", transB, launchedTarget)
	}
}

func TestRunApplyRejectsMismatchedInstallRoot(t *testing.T) {
	td := t.TempDir()
	appA := filepath.Join(td, "Applications", "ZanA.app")
	appB := filepath.Join(td, "Applications", "ZanB.app")
	for _, dir := range []string{appA, appB} {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	userData := filepath.Join(td, "UserData")
	paths := state.NewPaths(userData)
	if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{
		Version:     "0.5.3",
		InstallPath: appA,
	}); err != nil {
		t.Fatal(err)
	}

	code, err := runApply([]string{
		"--user-data-dir", userData,
		"--install-root", appB,
		"--running-bundle-dir", appB,
	})
	if code == 0 || err == nil {
		t.Fatalf("expected runApply to reject mismatched --install-root, got code=%d err=%v", code, err)
	}
	// Pending file belonging to App A must remain intact.
	if _, statErr := os.Stat(paths.PendingFile); statErr != nil {
		t.Fatalf("mismatched runApply must leave pending.json intact, err=%v", statErr)
	}
}
