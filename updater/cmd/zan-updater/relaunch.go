package main

import (
	"errors"
	"flag"
	"fmt"
	"os"
	"path/filepath"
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
	UserDataDir string
	WaitPID     int
	Target      string
	Timeout     time.Duration
}

func runRelaunch(args []string) error {
	fs := flag.NewFlagSet("relaunch", flag.ExitOnError)
	userData := fs.String("user-data-dir", defaultUserDataDir(), "Zan User Data directory")
	waitPID := fs.Int("wait-pid", 0, "Browser PID to wait for before applying pending update and relaunching")
	target := fs.String("target", "", "Absolute path to Zan.app (macOS) or ZanLauncher.exe (Windows)")
	timeout := fs.Duration("timeout", 30*time.Second, "Maximum time to wait for browser exit")
	_ = fs.Parse(args)

	return executeRelaunch(relaunchOptions{
		UserDataDir: *userData,
		WaitPID:     *waitPID,
		Target:      *target,
		Timeout:     *timeout,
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

	var relaunchLock *state.FileLock
	if opts.UserDataDir != "" {
		paths := state.NewPaths(opts.UserDataDir)
		if lock, ok, err := state.TryLock(paths.RelaunchLockFile); err == nil && ok {
			relaunchLock = lock
			defer relaunchLock.Unlock()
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

	if opts.UserDataDir != "" && deps.applyPending != nil {
		paths := state.NewPaths(opts.UserDataDir)
		applyDeadline := deps.now().Add(deps.applyTimeout)
		for {
			var pending state.PendingAppUpdate
			if err := state.ReadJSON(paths.PendingFile, &pending); err != nil {
				// No pending update (or already applied by an exiting watcher).
				break
			}
			applyErr := deps.applyPending(paths, pending, 0)
			if applyErr == nil {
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
	return deps.launchTarget(opts.Target, opts.UserDataDir)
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
