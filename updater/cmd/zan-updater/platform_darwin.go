//go:build darwin

package main

import (
	"errors"
	"os/exec"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func isMachineInstallerMode(_ string) bool { return false }

func maybeHandOffRelaunchToRoot(_ []string) (bool, error) { return false, nil }

func runMachineApply(_ []string) (int, error) {
	return 2, errors.New("machine-apply is only supported on Windows")
}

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

func applyPendingNow(p state.Paths, pending state.PendingAppUpdate, callerPID int) error {
	return platform.ApplyStagedMacApp(p, pending, callerPID, true)
}

func waitAndApplyOnExit(p state.Paths, pending state.PendingAppUpdate, watchPID int) error {
	return platform.WaitForBundleIdleAndApply(p, pending, watchPID, 24*time.Hour, true)
}

func cleanupOldInstallArtifacts(_ state.Paths, installRoot string) {
	if installRoot != "" {
		platform.CleanupOldBackups(installRoot)
	}
}

func launchRelaunchTarget(target, userDataDir string) error {
	if strings.HasSuffix(target, ".app") {
		args := []string{"-n", target}
		if userDataDir != "" {
			args = append(args, "--args", "--user-data-dir="+userDataDir)
		}
		// /usr/bin/open submits the launch request to LaunchServices and exits
		// promptly; waiting for its exit code surfaces invalid/unopenable bundles.
		return exec.Command("/usr/bin/open", args...).Run()
	}
	if userDataDir != "" {
		return exec.Command(target, "--user-data-dir="+userDataDir).Start()
	}
	return exec.Command(target).Start()
}
