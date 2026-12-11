package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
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

// applyMachineInstallerPending is the low-privilege PF64 apply coordinator shared
// by Windows applyPendingNow and cross-platform end-to-end tests.
func applyMachineInstallerPending(
	p state.Paths,
	pending state.PendingAppUpdate,
	selfExe string,
	installRoot string,
	elevate func(protectedUpdater, workDir, envPath, installerPath string) (int, error),
) error {
	if pending.Method != "installer" {
		return nil
	}
	if selfExe != "" && strings.EqualFold(filepath.Base(filepath.Dir(selfExe)), platform.MachineAppDirName) {
		return fmt.Errorf("machine installer apply must be invoked from root zan-updater.exe, not %s", selfExe)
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
	// Move our own CWD to installRoot (outside Application\) before elevating so
	// this waiting low-privilege helper never holds a directory lock during NSIS swap.
	_ = os.Chdir(installRoot)
	// Elevate the root zan-updater.exe (outside Application\) with CWD at installRoot
	// so neither the process image nor CWD locks Application during NSIS tree swap.
	protectedUpdater := filepath.Join(installRoot, "zan-updater.exe")
	code, err := elevate(protectedUpdater, installRoot, cleanEnv, pending.StagedPath)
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
