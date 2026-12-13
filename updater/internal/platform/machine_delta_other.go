//go:build !windows

package platform

import "errors"

func ApplyMachineDeltaWindows(_ MachineDeltaRequest) error {
	return errors.New("machine delta apply is only supported on Windows")
}
