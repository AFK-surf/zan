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
	"time"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

type exitCodeError struct {
	code int
	err  error
}

func (e exitCodeError) Error() string { return e.err.Error() }
func (e exitCodeError) Unwrap() error { return e.err }
func (e exitCodeError) ExitCode() int { return e.code }

func isMachineInstallerMode(installRoot string) bool {
	_, ok := platform.MachineAppLayoutRoot(installRoot)
	return ok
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

func maybeHandOffRelaunchToRoot(args []string) (bool, error) {
	exe, err := os.Executable()
	if err != nil {
		return false, nil
	}
	if resolved, err := filepath.EvalSymlinks(exe); err == nil {
		exe = resolved
	}
	exeDir := filepath.Dir(exe)
	if !strings.EqualFold(filepath.Base(exeDir), platform.MachineAppDirName) {
		return false, nil
	}
	installRoot := filepath.Dir(exeDir)
	rootUpdater := filepath.Join(installRoot, "zan-updater.exe")
	info, err := os.Stat(rootUpdater)
	if err != nil || info.IsDir() {
		return false, nil
	}
	cmd := exec.Command(rootUpdater, append([]string{"relaunch"}, args...)...)
	cmd.Dir = installRoot
	cmd.SysProcAttr = &syscall.SysProcAttr{
		HideWindow:    true,
		CreationFlags: 0x08000000, // CREATE_NO_WINDOW
	}
	if err := cmd.Start(); err != nil {
		return false, fmt.Errorf("hand off relaunch to root updater: %w", err)
	}
	return true, nil
}

func applyPendingNow(p state.Paths, pending state.PendingAppUpdate, _ int) error {
	if pending.Method != "installer" {
		return nil
	}
	if exe, err := os.Executable(); err == nil {
		if resolved, rErr := filepath.EvalSymlinks(exe); rErr == nil {
			exe = resolved
		}
		if strings.EqualFold(filepath.Base(filepath.Dir(exe)), platform.MachineAppDirName) {
			return fmt.Errorf("machine installer apply must be invoked from root zan-updater.exe, not %s", exe)
		}
	}
	if err := platform.ValidateStagedInstallerCandidate(p.StagedDir, pending.StagedPath, pending.InstallerSHA256, pending.DownloadedBytes); err != nil {
		return err
	}
	cleanBase := filepath.Clean(p.StagedDir)
	cleanEnv := filepath.Clean(pending.EnvelopePath)
	relEnv, relErr := filepath.Rel(cleanBase, cleanEnv)
	if relErr != nil || relEnv == "." || relEnv == ".." || strings.HasPrefix(relEnv, ".."+string(filepath.Separator)) || filepath.IsAbs(relEnv) {
		return fmt.Errorf("%w: envelope path escapes staged directory", platform.ErrInvalidCandidate)
	}
	pf64, err := platform.KnownProgramFilesX64()
	if err != nil {
		return fmt.Errorf("locate 64-bit Program Files: %w", err)
	}
	installRoot := filepath.Join(pf64, "Zan")
	// Elevate the root zan-updater.exe (outside Application\) with CWD at installRoot
	// so neither the process image nor CWD locks Application during NSIS tree swap.
	protectedUpdater := filepath.Join(installRoot, "zan-updater.exe")
	code, err := platform.ElevateMachineApplyWindows(protectedUpdater, installRoot, cleanEnv, pending.StagedPath)
	if err != nil {
		if code == 0 {
			code = 1
		}
		return exitCodeError{code: code, err: err}
	}
	if code != 0 {
		return exitCodeError{code: code, err: fmt.Errorf("elevated installer exited with code %d", code)}
	}
	var installedBV state.BundleVersion
	if err := state.ReadJSON(filepath.Join(installRoot, platform.MachineAppDirName, "zan-version.json"), &installedBV); err != nil {
		return fmt.Errorf("verify installed version after machine-apply: %w", err)
	}
	if installedBV.Version != pending.Version {
		return fmt.Errorf("installed version %q does not match expected %q after machine-apply", installedBV.Version, pending.Version)
	}
	_ = os.Remove(p.PendingFile)
	_ = os.Remove(pending.StagedPath)
	_ = os.Remove(cleanEnv)
	_ = state.WriteStatus(p, state.UpdateStatus{
		State: "up_to_date", CurrentVersion: installedBV.Version, BundleVersion: installedBV.Version,
		CheckedAt: time.Now().UTC().Format(time.RFC3339), Message: fmt.Sprintf("Zan %s is up to date.", installedBV.Version),
	})
	return nil
}

func runMachineApply(args []string) (int, error) {
	if !platform.IsCurrentProcessAdmin() {
		return 5, platform.ErrNotElevated
	}
	fs := flag.NewFlagSet("machine-apply", flag.ContinueOnError)
	envelopePath := fs.String("envelope", "", "Path to signed latest.json envelope")
	installerPath := fs.String("installer", "", "Path to candidate Zan-Setup installer")
	if err := fs.Parse(args); err != nil {
		return 2, err
	}
	if *envelopePath == "" || *installerPath == "" {
		return 2, errors.New("machine-apply requires --envelope and --installer")
	}
	pf64, err := platform.KnownProgramFilesX64()
	if err != nil {
		return 1, fmt.Errorf("locate 64-bit Program Files: %w", err)
	}
	progData, err := platform.KnownProgramData()
	if err != nil {
		return 1, fmt.Errorf("locate ProgramData: %w", err)
	}
	installRoot := filepath.Join(pf64, "Zan")
	zanDataDir := filepath.Join(progData, "Zan")
	updaterDataDir := filepath.Join(zanDataDir, "Updater")
	if err := platform.EnsureAdminUpdaterDataDir(progData, zanDataDir, updaterDataDir); err != nil {
		return 1, fmt.Errorf("prepare machine updater directory: %w", err)
	}
	_ = os.Chdir(updaterDataDir)
	return platform.RunMachineApply(platform.MachineApplyConfig{
		InstallRoot: installRoot, WatermarkPath: filepath.Join(updaterDataDir, "watermark.json"),
		EnvelopePath: *envelopePath, CandidateInstallerPath: *installerPath,
		IsAdmin: platform.IsCurrentProcessAdmin, AcquireMachineLock: platform.AcquireMachineUpdateLock,
		CreatePrivateDir: func() (string, error) { return platform.CreateAdminPrivateDir(updaterDataDir) },
		ExecSetup:        platform.ExecSetupProcess,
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
