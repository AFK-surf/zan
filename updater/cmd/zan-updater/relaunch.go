package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
)

type relaunchDeps struct {
	probe        platform.ProcessProbe
	applyPending func(state.Paths, state.PendingAppUpdate, int) error
	launchTarget func(target, userDataDir string) error
	sleep        func(time.Duration)
	now          func() time.Time
	pollInterval time.Duration
	applyTimeout time.Duration
}

type relaunchOptions struct {
	UserDataDir      string
	WaitPID          int
	Target           string
	RunningBundleDir string
	Timeout          time.Duration
}

type relaunchDoneRecord struct {
	WaitPID         int   `json:"waitPid"`
	CompletedAtUnix int64 `json:"completedAtUnix"`
}

const relaunchDedupeWindowSec = 3600

func runRelaunch(args []string) error {
	fs := flag.NewFlagSet("relaunch", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	waitPID := fs.Int("wait-pid", 0, "Browser PID to wait for before applying pending update and relaunching")
	target := fs.String("target", "", "Absolute path to Zan.app (macOS) or ZanLauncher.exe (Windows)")
	runningBundleDir := fs.String("running-bundle-dir", "", "Currently running app bundle directory (macOS App Translocation)")
	timeout := fs.Duration("timeout", 30*time.Second, "Maximum time to wait for browser exit")
	_ = fs.Parse(args)

	return executeRelaunch(relaunchOptions{
		UserDataDir:      *userData,
		WaitPID:          *waitPID,
		Target:           *target,
		RunningBundleDir: *runningBundleDir,
		Timeout:          *timeout,
	}, relaunchDeps{
		probe:        platform.OSProbe{},
		applyPending: applyPendingNow,
		launchTarget: launchRelaunchTarget,
		sleep:        time.Sleep,
		now:          time.Now,
		pollInterval: 100 * time.Millisecond,
		applyTimeout: 10 * time.Second,
	})
}

func executeRelaunch(opts relaunchOptions, deps relaunchDeps) error {
	if opts.Target == "" || !filepath.IsAbs(opts.Target) {
		return errors.New("relaunch requires an absolute --target path")
	}
	if _, err := os.Stat(opts.Target); err != nil {
		return fmt.Errorf("relaunch target unavailable: %w", err)
	}
	if opts.Timeout <= 0 {
		opts.Timeout = 30 * time.Second
	}
	if deps.pollInterval <= 0 {
		deps.pollInterval = 100 * time.Millisecond
	}
	if deps.applyTimeout <= 0 {
		deps.applyTimeout = 10 * time.Second
	}
	if deps.now == nil {
		deps.now = time.Now
	}
	if deps.sleep == nil {
		deps.sleep = time.Sleep
	}

	var donePath string
	if opts.UserDataDir != "" {
		paths := state.NewPaths(opts.UserDataDir)
		lock, ok, err := state.TryLock(paths.RelaunchLockFile)
		if err != nil {
			return fmt.Errorf("acquire relaunch lock: %w", err)
		}
		if !ok {
			// Another zan-updater relaunch helper already owns this User Data
			// directory's restart; exit cleanly without issuing a duplicate launch.
			return nil
		}
		lock.WritePID()
		defer lock.Unlock()

		donePath = filepath.Join(paths.UpdatesDir, "relaunch-done.json")
		if opts.WaitPID > 0 {
			var prev relaunchDoneRecord
			if err := state.ReadJSON(donePath, &prev); err == nil && prev.WaitPID == opts.WaitPID {
				age := deps.now().Unix() - prev.CompletedAtUnix
				if age >= -5 && age <= relaunchDedupeWindowSec {
					// Only treat as a duplicate of the completed restart when the
					// target PID is already gone (a still-live PID would be a
					// recycled OS process, not the already-exited browser).
					stillAlive := false
					if deps.probe != nil {
						stillAlive, _, _ = deps.probe.WaitOrCheckAlive(opts.WaitPID, 0)
					}
					if !stillAlive {
						return nil
					}
				}
			}
		}
	}

	if opts.WaitPID > 0 && deps.probe != nil {
		deadline := deps.now().Add(opts.Timeout)
		for {
			stillAlive, _, _ := deps.probe.WaitOrCheckAlive(opts.WaitPID, deps.pollInterval)
			if !stillAlive {
				break
			}
			if !deps.now().Before(deadline) {
				return fmt.Errorf("timed out waiting for pid %d to exit", opts.WaitPID)
			}
			deps.sleep(deps.pollInterval)
		}
	}

	launchTarget := opts.Target
	if opts.UserDataDir != "" && deps.applyPending != nil {
		paths := state.NewPaths(opts.UserDataDir)
		applyDeadline := deps.now().Add(deps.applyTimeout)
		for {
			var pending state.PendingAppUpdate
			if err := state.ReadJSON(paths.PendingFile, &pending); err != nil {
				// No pending update (or already applied by an exiting watcher).
				break
			}
			nextTarget := launchTarget
			if runtime.GOOS == "darwin" {
				allowApply, resolvedTarget := resolveDarwinPendingRelaunch(launchTarget, pending)
				if !allowApply {
					// Pending update belongs to a different installation sharing this User Data dir.
					break
				}
				nextTarget = resolvedTarget
				if opts.RunningBundleDir != "" && !state.SamePath(opts.RunningBundleDir, pending.InstallPath) {
					pending.ExtraRunningPaths = append(pending.ExtraRunningPaths, opts.RunningBundleDir)
				}
			}
			applyErr := deps.applyPending(paths, pending, 0)
			if applyErr == nil {
				launchTarget = nextTarget
				break
			}
			if deps.now().Before(applyDeadline) && isRetryableApplyBusy(applyErr) {
				deps.sleep(deps.pollInterval)
				continue
			}
			// Fail open on launch so the user is never stranded with a closed browser.
			fmt.Fprintf(os.Stderr, "zan-updater relaunch: apply pending failed: %v\n", applyErr)
			break
		}
	}

	if deps.launchTarget == nil {
		return errors.New("relaunch launcher not configured")
	}
	if err := deps.launchTarget(launchTarget, opts.UserDataDir); err != nil {
		return err
	}
	if donePath != "" && opts.WaitPID > 0 {
		_ = state.WriteJSONAtomic(donePath, relaunchDoneRecord{
			WaitPID:         opts.WaitPID,
			CompletedAtUnix: deps.now().Unix(),
		})
	}
	return nil
}

func resolveDarwinPendingRelaunch(target string, pending state.PendingAppUpdate) (bool, string) {
	if strings.Contains(target, "/AppTranslocation/") {
		if pending.RunningBundlePath == "" || !state.SamePath(pending.RunningBundlePath, target) {
			return false, target
		}
		if pending.InstallPath == "" ||
			!filepath.IsAbs(pending.InstallPath) ||
			strings.Contains(pending.InstallPath, "/AppTranslocation/") ||
			pending.InstallPath == "/Volumes" ||
			strings.HasPrefix(pending.InstallPath, "/Volumes/") {
			return false, target
		}
		st, err := os.Stat(pending.InstallPath)
		if err != nil || !st.IsDir() {
			return false, target
		}
		return true, pending.InstallPath
	}
	if pending.InstallPath != "" && !state.SamePath(pending.InstallPath, target) {
		return false, target
	}
	return true, target
}

func isRetryableApplyBusy(err error) bool {
	if err == nil {
		return false
	}
	// Avoid darwin-only symbol reference on Windows/Linux builds while matching
	// `platform.ErrBundleBusy` ("other processes are still running inside target app bundle").
	return errors.Is(err, os.ErrExist) || containsBusyMarker(err.Error())
}

func containsBusyMarker(msg string) bool {
	for _, needle := range []string{"still running inside target app bundle", "bundle busy"} {
		if len(msg) >= len(needle) {
			for i := 0; i <= len(msg)-len(needle); i++ {
				if msg[i:i+len(needle)] == needle {
					return true
				}
			}
		}
	}
	return false
}
