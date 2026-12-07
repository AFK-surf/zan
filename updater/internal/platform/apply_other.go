//go:build !darwin && !windows

package platform

import (
	"errors"
	"path/filepath"
	"os"
	"syscall"
	"time"
)

// OSProbe implements ProcessProbe on Linux/other Unix platforms.
type OSProbe struct{}

func (OSProbe) HasActiveBrowserInstance(userDataDir string) bool {
	target, err := os.Readlink(filepath.Join(userDataDir, "SingletonLock"))
	if err != nil {
		return false
	}
	pid, ok := ParseSingletonLockPID(target)
	if !ok {
		return false
	}
	err = syscall.Kill(pid, 0)
	return err == nil || errors.Is(err, syscall.EPERM)
}

func (OSProbe) WaitOrCheckAlive(pid int, holdDuration time.Duration) (bool, int, bool) {
	deadline := time.Now().Add(holdDuration)
	for time.Now().Before(deadline) {
		err := syscall.Kill(pid, 0)
		if err != nil && !errors.Is(err, syscall.EPERM) {
			return false, 0, false
		}
		time.Sleep(100 * time.Millisecond)
	}
	err := syscall.Kill(pid, 0)
	return err == nil || errors.Is(err, syscall.EPERM), 0, false
}
