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
	elevate func(protectedUpdater, workDir, envPath, candidatePath string, isDelta bool) (int, error),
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
	code, err := elevate(protectedUpdater, installRoot, cleanEnv, pending.StagedPath, pending.DeltaFromVersion != "")
	if err != nil {
		if code == 0 {
			code = 1
		}
		return exitCodeError{code: code, err: err}
	}
	if code != 0 {
		return exitCodeError{code: code, err: fmt.Errorf("elevated installer exited with code %d", code)}
	}
	if st := platform.ReadMachineInstallState(installRoot); !st.Complete(pending.Version) {
		return fmt.Errorf("after machine-apply the root holds committed %q, tree %q, staging %v; want %s", st.Committed, st.Tree, st.Staging, pending.Version)
	}
	clearAppliedPending(p, pending)
	return nil
}

// clearAppliedPending drops the staged update just applied and reports Zan up
// to date, under the check lock that writes pending.json and status.json, and
// only while pending.json still names that very candidate: a check that staged
// a newer one meanwhile keeps it and its status. A busy lock leaves everything
// for the next check, which finds the update installed.
func clearAppliedPending(p state.Paths, applied state.PendingAppUpdate) {
	lock, ok, err := acquireCheckLock(p.CheckLockFile, 20, 100*time.Millisecond)
	if err != nil || !ok {
		return
	}
	defer lock.Unlock()
	var now state.PendingAppUpdate
	if err := state.ReadJSON(p.PendingFile, &now); err != nil {
		return
	}
	if now.Version != applied.Version || !strings.EqualFold(now.InstallerSHA256, applied.InstallerSHA256) ||
		filepath.Clean(now.StagedPath) != filepath.Clean(applied.StagedPath) || filepath.Clean(now.EnvelopePath) != filepath.Clean(applied.EnvelopePath) {
		return
	}
	removePending(p, now)
}

// removePending removes pending.json and what it staged, and reports its version up to date. The caller holds the check lock.
func removePending(p state.Paths, pending state.PendingAppUpdate) {
	_ = os.Remove(p.PendingFile)
	for _, staged := range []string{pending.StagedPath, pending.EnvelopePath} {
		if staged == "" {
			continue
		}
		if rel, err := filepath.Rel(filepath.Clean(p.StagedDir), filepath.Clean(staged)); err == nil && rel != "." && !strings.HasPrefix(rel, "..") && !filepath.IsAbs(rel) {
			_ = os.Remove(staged)
		}
	}
	_ = state.WriteStatus(p, state.UpdateStatus{
		State: "up_to_date", CurrentVersion: pending.Version, BundleVersion: pending.Version,
		CheckedAt: time.Now().UTC().Format(time.RFC3339), Message: fmt.Sprintf("Zan %s is up to date.", pending.Version),
	})
}
