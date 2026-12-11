//go:build !darwin && !windows

package main

import (
	"errors"
	"os/exec"

	"github.com/AFK-surf/zan/updater/internal/state"
)

func isMachineInstallerMode(_ string) bool                                                           { return false }
func maybeHandOffRelaunchToRoot(_ []string) (bool, error)                                            { return false, nil }
func runMachineApply(_ []string) (int, error)                                                        { return 2, errors.New("machine-apply is only supported on Windows") }
func makeWritableChecker(_ string) func() error                                                      { return nil }
func makeStagedVerifier() func(stagedDir, expectedTreeSHA string) error                            { return nil }
func makeWindowsActivator(_ state.Paths, _ string) func(stagedDir, version, expectedTreeSHA string) error { return nil }
func applyPendingNow(_ state.Paths, _ state.PendingAppUpdate, _ int) error                         { return nil }
func waitAndApplyOnExit(_ state.Paths, _ state.PendingAppUpdate, _ int) error                      { return nil }
func cleanupOldInstallArtifacts(_ state.Paths, _ string)                                           {}
func launchRelaunchTarget(target, userDataDir string) error {
	if userDataDir != "" {
		return exec.Command(target, "--user-data-dir="+userDataDir).Start()
	}
	return exec.Command(target).Start()
}
