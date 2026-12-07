//go:build !windows

package tree

import (
	"fmt"
	"os"
	"syscall"
)

func checkNoHardlink(info os.FileInfo, rel string) error {
	if st, ok := info.Sys().(*syscall.Stat_t); ok && st.Nlink > 1 {
		return fmt.Errorf("hardlinked file not allowed in bundle tree: %q (nlink=%d)", rel, st.Nlink)
	}
	return nil
}
