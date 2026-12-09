//go:build windows

package state

import (
	"os"
	"path/filepath"
	"syscall"
	"unsafe"
)

var (
	modKernel32      = syscall.NewLazyDLL("kernel32.dll")
	procLockFileEx   = modKernel32.NewProc("LockFileEx")
	procUnlockFileEx = modKernel32.NewProc("UnlockFileEx")
)

const (
	lockfileExclusiveLock   = 0x00000002
	lockfileFailImmediately = 0x00000001
)

// FileLock holds an exclusive Win32 LockFileEx lock.
type FileLock struct {
	f *os.File
}

// WritePID is a no-op on Windows where LockFileEx enforces mandatory locking.
func (l *FileLock) WritePID() {}

// QueryLockHolderPID is unused on Windows (macOS watcher coordination only).
func QueryLockHolderPID(_ string) (int, bool) { return 0, false }

// TryLock acquires a non-blocking exclusive file lock on Windows.
func TryLock(lockPath string) (*FileLock, bool, error) {
	if err := os.MkdirAll(filepath.Dir(lockPath), 0o700); err != nil {
		return nil, false, err
	}
	f, err := os.OpenFile(lockPath, os.O_CREATE|os.O_RDWR, 0o600)
	if err != nil {
		return nil, false, err
	}
	var ov syscall.Overlapped
	r1, _, err := procLockFileEx.Call(
		uintptr(f.Fd()),
		uintptr(lockfileExclusiveLock|lockfileFailImmediately),
		0,
		1,
		0,
		uintptr(unsafe.Pointer(&ov)),
	)
	if r1 == 0 {
		_ = f.Close()
		// ERROR_LOCK_VIOLATION (33)
		if errno, ok := err.(syscall.Errno); ok && errno == 33 {
			return nil, false, nil
		}
		return nil, false, err
	}
	return &FileLock{f: f}, true, nil
}

// Unlock releases the Win32 file lock.
func (l *FileLock) Unlock() {
	if l == nil || l.f == nil {
		return
	}
	var ov syscall.Overlapped
	_, _, _ = procUnlockFileEx.Call(uintptr(l.f.Fd()), 0, 1, 0, uintptr(unsafe.Pointer(&ov)))
	_ = l.f.Close()
	l.f = nil
}
