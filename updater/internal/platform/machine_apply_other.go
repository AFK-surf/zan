//go:build !windows

package platform

import (
	"fmt"
	"os"
	"path/filepath"
	"syscall"
)

func openLocalRegularFile(p string) (*os.File, error) {
	if p == "" || !filepath.IsAbs(p) {
		return nil, fmt.Errorf("%w: path must be absolute", ErrInvalidCandidate)
	}
	f, err := os.OpenFile(filepath.Clean(p), os.O_RDONLY|syscall.O_NOFOLLOW, 0)
	if err != nil {
		return nil, fmt.Errorf("%w: open %q: %v", ErrInvalidCandidate, p, err)
	}
	fi, err := f.Stat()
	if err != nil {
		_ = f.Close()
		return nil, fmt.Errorf("%w: stat %q: %v", ErrInvalidCandidate, p, err)
	}
	if !fi.Mode().IsRegular() {
		_ = f.Close()
		return nil, fmt.Errorf("%w: %q is not a regular file", ErrInvalidCandidate, p)
	}
	return f, nil
}
