package main

import (
	"os/exec"
	"time"
)

const (
	exitCodeEngineSpawnFailed = 127
	exitCodeEngineEarlyCrash  = 126
	defaultEarlyCrashWindow   = 500 * time.Millisecond
)

// LaunchOutcome summarizes the bounded startup observation of chrome.exe.
// Honest OS capability boundary: this catches spawn failure (127) and
// immediate non-zero exit within the probe window (126, e.g. missing
// chrome.dll / loader error); it does NOT prove that a GPU window painted
// after the window expires.
type LaunchOutcome int

const (
	LaunchStillRunning LaunchOutcome = iota
	LaunchExitedZero
	LaunchEarlyCrash
)

// probeEarlyExit observes an already-started cmd for up to window:
//   - exits with code 0 within window (e.g. Chromium singleton handoff): LaunchExitedZero
//   - exits with non-zero code within window: LaunchEarlyCrash
//   - still alive when window elapses: LaunchStillRunning (child left untouched)
//
// The returned done channel is closed as soon as cmd.Wait() finishes, so reading
// <-done after an early exit returns immediately without blocking.
func probeEarlyExit(cmd *exec.Cmd, window time.Duration) (LaunchOutcome, error, <-chan struct{}) {
	errCh := make(chan error, 1)
	done := make(chan struct{})
	go func() {
		errCh <- cmd.Wait()
		close(done)
	}()
	timer := time.NewTimer(window)
	defer timer.Stop()
	select {
	case err := <-errCh:
		<-done
		if err == nil {
			return LaunchExitedZero, nil, done
		}
		return LaunchEarlyCrash, err, done
	case <-timer.C:
		return LaunchStillRunning, nil, done
	}
}
