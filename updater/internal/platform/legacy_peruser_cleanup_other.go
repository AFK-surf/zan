//go:build !windows

package platform

import "os"

func isReparsePath(path string) bool {
	fi, err := os.Lstat(path)
	return err == nil && fi.Mode()&os.ModeSymlink != 0
}
func CleanupLegacyPerUserInstall(machineInstallRoot, userDataDir string) {}
