//go:build !windows

package state

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
)

// FileLock holds an exclusive advisory file lock.
type FileLock struct {
	f *os.File
}

// WritePID records the current process ID into the locked file for diagnostics
// and cross-process coordination on Unix (where flock is advisory).
func (l *FileLock) WritePID() {
	if l == nil || l.f == nil {
		return
	}
	_, _ = l.f.Seek(0, 0)
	_ = l.f.Truncate(0)
	_, _ = fmt.Fprintf(l.f, "%d\n", os.Getpid())
}

// TryLock acquires a non-blocking exclusive flock on lockPath AND sets a
// POSIX F_WRLCK record lock on the same fd so other processes can query
// lock ownership read-only via QueryLockHolderPID (F_GETLK) without ever
// contending with TryLock.
func TryLock(lockPath string) (*FileLock, bool, error) {
	if err := os.MkdirAll(filepath.Dir(lockPath), 0o700); err != nil {
		return nil, false, err
	}
	f, err := os.OpenFile(lockPath, os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		return nil, false, err
	}
	if err := syscall.Flock(int(f.Fd()), syscall.LOCK_EX|syscall.LOCK_NB); err != nil {
		_ = f.Close()
		if errors.Is(err, syscall.EWOULDBLOCK) || errors.Is(err, syscall.EAGAIN) {
			return nil, false, nil
		}
		return nil, false, err
	}
	fl := syscall.Flock_t{
		Type:   syscall.F_WRLCK,
		Whence: 0,
		Start:  0,
		Len:    0,
	}
	_ = syscall.FcntlFlock(f.Fd(), syscall.F_SETLK, &fl)
	return &FileLock{f: f}, true, nil
}

// QueryLockHolderPID checks via read-only fcntl(F_GETLK) whether ANOTHER
// process currently holds the exclusive lock on lockPath, returning its PID.
// Unlike TryLock, this NEVER acquires any lock and therefore can NEVER contend
// with or block a concurrent TryLock caller even if the probing process pauses.
func QueryLockHolderPID(lockPath string) (int, bool) {
	f, err := os.Open(lockPath)
	if err != nil {
		return 0, false
	}
	defer f.Close()
	fl := syscall.Flock_t{
		Type:   syscall.F_RDLCK,
		Whence: 0,
		Start:  0,
		Len:    0,
	}
	if err := syscall.FcntlFlock(f.Fd(), syscall.F_GETLK, &fl); err != nil {
		return 0, false
	}
	if fl.Type != syscall.F_UNLCK {
		if fl.Pid > 0 {
			return int(fl.Pid), true
		}
		// On Darwin, BSD flock(2) conflicts report fl.Type == F_WRLCK with
		// fl.Pid == -1 (open-file-description lock); read the PID written by
		// WritePID() without ever acquiring the lock.
		if raw, rerr := os.ReadFile(lockPath); rerr == nil {
			if pid, perr := strconv.Atoi(strings.TrimSpace(string(raw))); perr == nil && pid > 0 {
				return pid, true
			}
		}
		return 0, true
	}
	return 0, false
}

// Unlock releases the exclusive lock.
func (l *FileLock) Unlock() {
	if l == nil || l.f == nil {
		return
	}
	_ = syscall.Flock(int(l.f.Fd()), syscall.LOCK_UN)
	_ = l.f.Close()
	l.f = nil
}
