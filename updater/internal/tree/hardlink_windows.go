//go:build windows

package tree

import "os"

func checkNoHardlink(_ os.FileInfo, _ string) error {
	return nil
}
