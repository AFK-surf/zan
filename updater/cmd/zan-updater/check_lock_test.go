package main

import (
	"path/filepath"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/state"
)

// An observer holding the check lock for an instant (the browser asking whether a check is
// running) must not make a starting check give up; an updater that keeps it must.
func TestAcquireCheckLockOutlastsAShortHolderOnly(t *testing.T) {
	path := filepath.Join(t.TempDir(), "updates", "check.lock")

	observer, ok, err := state.TryLock(path)
	if err != nil || !ok {
		t.Fatalf("observer lock: ok=%v err=%v", ok, err)
	}
	go func() {
		time.Sleep(60 * time.Millisecond)
		observer.Unlock()
	}()
	lock, ok, err := acquireCheckLock(path, 5, 40*time.Millisecond)
	if err != nil || !ok {
		t.Fatalf("a check must outlast a 60ms observer: ok=%v err=%v", ok, err)
	}

	// Held for good by a running check: the next one gives up after its tries, without error.
	start := time.Now()
	_, ok2, err2 := acquireCheckLock(path, 3, 20*time.Millisecond)
	if err2 != nil || ok2 {
		t.Fatalf("a held lock must not be taken: ok=%v err=%v", ok2, err2)
	}
	if waited := time.Since(start); waited < 40*time.Millisecond || waited > 2*time.Second {
		t.Fatalf("3 tries 20ms apart should wait about 40ms, waited %v", waited)
	}
	lock.Unlock()

	// Free: taken at the first try.
	lock3, ok3, err3 := acquireCheckLock(path, 1, time.Hour)
	if err3 != nil || !ok3 {
		t.Fatalf("a free lock is taken at once: ok=%v err=%v", ok3, err3)
	}
	lock3.Unlock()
}
