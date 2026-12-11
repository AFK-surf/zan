//go:build windows

package main

import (
	"os/exec"
	"path/filepath"
	"syscall"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func makeWritableChecker(installRoot string) func() error {
	return func() error {
		if _, ok := platform.MachineAppLayoutRoot(installRoot); ok {
			return platform.ErrMachineInstallUpdate
		}
		if !platform.IsInstalledMode(installRoot) {
			return platform.ErrPortableInstall
		}
		return nil
	}
}

func makeStagedVerifier() func(stagedDir, expectedTreeSHA string) error {
	return nil
}

func makeWindowsActivator(p state.Paths, installRoot string) func(stagedDir, version, expectedTreeSHA string) error {
	if _, ok := platform.MachineAppLayoutRoot(installRoot); ok {
		return nil
	}
	return func(stagedDir, version, expectedTreeSHA string) error {
		return platform.ActivateWindowsVersionedApp(p, installRoot, stagedDir, version, expectedTreeSHA)
	}
}

func applyPendingNow(_ state.Paths, _ state.PendingAppUpdate, _ int) error {
	return nil
}

func waitAndApplyOnExit(_ state.Paths, _ state.PendingAppUpdate, _ int) error {
	return nil
}

func cleanupOldInstallArtifacts(p state.Paths, installRoot string) {
	if _, ok := platform.MachineAppLayoutRoot(installRoot); ok {
		return
	}
	var ptr platform.WindowsCurrentPointer
	if err := state.ReadJSON(filepath.Join(installRoot, "current.json"), &ptr); err == nil && ptr.AppDir != "" {
		platform.CleanupOldWindowsVersions(p, installRoot, ptr.AppDir)
	}
}

func launchRelaunchTarget(target, userDataDir string) error {
	var args []string
	if userDataDir != "" {
		args = append(args, "--user-data-dir="+userDataDir)
	}
	cmd := exec.Command(target, args...)
	cmd.SysProcAttr = &syscall.SysProcAttr{
		CreationFlags: 0x00000008 | 0x00000200, // DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP
	}
	return cmd.Start()
}
