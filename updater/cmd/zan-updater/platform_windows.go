//go:build windows

package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func isMachineInstallerMode(installRoot string) bool {
	root, ok := platform.MachineAppLayoutRoot(installRoot)
	if !ok {
		return false
	}
	pf64, err := platform.KnownProgramFilesX64()
	if err != nil {
		return false
	}
	return strings.EqualFold(filepath.Clean(root), filepath.Clean(filepath.Join(pf64, "Zan")))
}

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

func applyPendingNow(p state.Paths, pending state.PendingAppUpdate, _ int) error {
	if pending.Method != "installer" {
		return nil
	}
	selfExe := ""
	if exe, err := os.Executable(); err == nil {
		if resolved, rErr := filepath.EvalSymlinks(exe); rErr == nil {
			exe = resolved
		}
		selfExe = exe
	}
	pf64, err := platform.KnownProgramFilesX64()
	if err != nil {
		return fmt.Errorf("locate 64-bit Program Files: %w", err)
	}
	return applyMachineInstallerPending(p, pending, selfExe, filepath.Join(pf64, "Zan"), platform.ElevateMachineApply)
}

func runMachineApply(args []string) (int, error) {
	if !platform.IsCurrentProcessAdmin() {
		return 5, platform.ErrNotElevated
	}
	fs := flag.NewFlagSet("machine-apply", flag.ContinueOnError)
	envelopePath := fs.String("envelope", "", "Path to signed latest.json envelope")
	installerPath := fs.String("installer", "", "Path to candidate Zan-Setup installer")
	deltaPath := fs.String("delta", "", "Path to candidate zdelta-v1 patch")
	if err := fs.Parse(args); err != nil {
		return 2, err
	}
	if *envelopePath == "" || (*installerPath == "") == (*deltaPath == "") {
		return 2, errors.New("machine-apply requires --envelope and exactly one of --installer or --delta")
	}
	pf64, err := platform.KnownProgramFilesX64()
	if err != nil {
		return 1, fmt.Errorf("locate 64-bit Program Files: %w", err)
	}
	progData, err := platform.KnownProgramData()
	if err != nil {
		return 1, fmt.Errorf("locate ProgramData: %w", err)
	}
	pinned, err := extraTestPinnedKeys()
	if err != nil {
		return 1, err
	}
	selfExe, err := os.Executable()
	if err != nil {
		return 1, err
	}
	installRoot := filepath.Join(pf64, "Zan")
	zanDataDir := filepath.Join(progData, "Zan")
	updaterDataDir := filepath.Join(zanDataDir, "Updater")
	return platform.RunMachineApply(platform.MachineApplyConfig{
		InstallRoot:            installRoot,
		WatermarkPath:          filepath.Join(updaterDataDir, "watermark.json"),
		EnvelopePath:           *envelopePath,
		CandidateInstallerPath: *installerPath,
		CandidateDeltaPath:     *deltaPath,
		PinnedKeys:             pinned,
		IsAdmin:                platform.IsCurrentProcessAdmin,
		PrepareMachineDir: func() error {
			if err := platform.EnsureAdminUpdaterDataDir(progData, zanDataDir, updaterDataDir); err != nil {
				return err
			}
			_ = os.Chdir(updaterDataDir)
			return nil
		},
		AcquireMachineLock: func() (func(), error) {
			return platform.AcquireMachineUpdateLock(updaterDataDir)
		},
		CreatePrivateDir: func() (string, error) {
			return platform.CreateAdminPrivateDir(updaterDataDir)
		},
		ExecSetup:         platform.ExecSetupProcess,
		ApplyMachineDelta: platform.ApplyMachineDeltaWindows,
		VerifySignedExe:   platform.NewSignedExeVerifier(selfExe, testKeysBuild, nil),
		TryInstallLock:    platform.TryMachineInstallerLock,
	})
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
