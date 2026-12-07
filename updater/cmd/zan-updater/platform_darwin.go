//go:build darwin

package main

import (
	"time"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func makeWritableChecker(installRoot string) func() error {
	return func() error {
		return platform.CheckInstallWritable(installRoot)
	}
}

func makeStagedVerifier() func(stagedDir, expectedTreeSHA string) error {
	return func(stagedDir, expectedTreeSHA string) error {
		return platform.VerifyStagedApp(stagedDir, expectedTreeSHA, true)
	}
}

func makeWindowsActivator(_ state.Paths, _ string) func(stagedDir, version, expectedTreeSHA string) error {
	return nil
}

func applyPendingNow(p state.Paths, pending state.PendingAppUpdate) error {
	return platform.ApplyStagedMacApp(p, pending, true)
}

func waitAndApplyOnExit(p state.Paths, pending state.PendingAppUpdate, watchPID int) error {
	return platform.WaitForBundleIdleAndApply(p, pending, watchPID, 24*time.Hour, true)
}

func cleanupOldInstallArtifacts(installRoot string) {
	if installRoot != "" {
		platform.CleanupOldBackups(installRoot)
	}
}
