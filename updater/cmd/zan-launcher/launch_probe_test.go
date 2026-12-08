package main

import (
	"os"
	"os/exec"
	"strconv"
	"testing"
	"time"
)

func TestHelperProcess(t *testing.T) {
	mode := os.Getenv("ZAN_PROBE_HELPER_MODE")
	if mode == "" {
		return
	}
	switch mode {
	case "exit0":
		os.Exit(0)
	case "exit-code":
		code, _ := strconv.Atoi(os.Getenv("ZAN_PROBE_HELPER_CODE"))
		if code == 0 {
			code = 1
		}
		os.Exit(code)
	case "sleep":
		time.Sleep(10 * time.Second)
		os.Exit(0)
	default:
		os.Exit(2)
	}
}

func helperCmd(t *testing.T, mode string, code int) *exec.Cmd {
	t.Helper()
	cmd := exec.Command(os.Args[0], "-test.run=^TestHelperProcess$")
	cmd.Env = append(os.Environ(),
		"ZAN_PROBE_HELPER_MODE="+mode,
		"ZAN_PROBE_HELPER_CODE="+strconv.Itoa(code),
	)
	return cmd
}

func assertChannelClosedImmediately(t *testing.T, done <-chan struct{}) {
	t.Helper()
	select {
	case <-done:
	default:
		t.Fatalf("expected done channel to already be closed after early exit")
	}
}

func TestProbeEarlyExitZero(t *testing.T) {
	cmd := helperCmd(t, "exit0", 0)
	if err := cmd.Start(); err != nil {
		t.Fatalf("start helper: %v", err)
	}
	outcome, waitErr, done := probeEarlyExit(cmd, 2*time.Second)
	if outcome != LaunchExitedZero || waitErr != nil {
		t.Fatalf("expected LaunchExitedZero/nil, got outcome=%v err=%v", outcome, waitErr)
	}
	assertChannelClosedImmediately(t, done)
}

func TestProbeEarlyExitCrash(t *testing.T) {
	cmd := helperCmd(t, "exit-code", 42)
	if err := cmd.Start(); err != nil {
		t.Fatalf("start helper: %v", err)
	}
	outcome, waitErr, done := probeEarlyExit(cmd, 2*time.Second)
	if outcome != LaunchEarlyCrash || waitErr == nil {
		t.Fatalf("expected LaunchEarlyCrash/non-nil, got outcome=%v err=%v", outcome, waitErr)
	}
	assertChannelClosedImmediately(t, done)
}

func TestProbeEarlyExitStillRunning(t *testing.T) {
	cmd := helperCmd(t, "sleep", 0)
	if err := cmd.Start(); err != nil {
		t.Fatalf("start helper: %v", err)
	}
	outcome, waitErr, done := probeEarlyExit(cmd, 80*time.Millisecond)
	t.Cleanup(func() {
		_ = cmd.Process.Kill()
		<-done
	})
	if outcome != LaunchStillRunning || waitErr != nil {
		t.Fatalf("expected LaunchStillRunning/nil, got outcome=%v err=%v", outcome, waitErr)
	}
}
