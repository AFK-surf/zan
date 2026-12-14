package main

import (
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
)

func writeLastCheck(t *testing.T, paths state.Paths, at string) {
	t.Helper()
	if err := state.WriteJSONAtomic(paths.StateFile, state.ClientState{DeviceBucket: 7, LastCheckAt: at}); err != nil {
		t.Fatalf("write state: %v", err)
	}
}

// A check that is not due returns before its startup delay: no updater left asleep per launch.
func TestRunCheckNotDueSkipsStartupDelay(t *testing.T) {
	dir := t.TempDir()
	writeLastCheck(t, state.NewPaths(dir), time.Now().UTC().Format(time.RFC3339))

	start := time.Now()
	err := runCheck([]string{"--user-data-dir", dir, "--startup-delay", "5s", "--min-interval", "4h"})
	if err != nil {
		t.Fatalf("runCheck: %v", err)
	}
	if took := time.Since(start); took > time.Second {
		t.Fatalf("a check not due must return at once, took %v", took)
	}
}

func TestCheckedRecently(t *testing.T) {
	now := time.Now().UTC()
	cases := []struct {
		name     string
		last     string // "" writes no state file
		interval time.Duration
		force    bool
		want     bool
	}{
		{"fresh", now.Format(time.RFC3339), 4 * time.Hour, false, true},
		{"force", now.Format(time.RFC3339), 4 * time.Hour, true, false},
		{"zero interval", now.Format(time.RFC3339), 0, false, false},
		{"stale", now.Add(-5 * time.Hour).Format(time.RFC3339), 4 * time.Hour, false, false},
		{"never checked", "", 4 * time.Hour, false, false},
		{"unparsable", "yesterday", 4 * time.Hour, false, false},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			paths := state.NewPaths(t.TempDir())
			if c.last != "" {
				writeLastCheck(t, paths, c.last)
			}
			if got := checkedRecently(paths, c.interval, c.force); got != c.want {
				t.Fatalf("checkedRecently = %v, want %v", got, c.want)
			}
		})
	}
}
