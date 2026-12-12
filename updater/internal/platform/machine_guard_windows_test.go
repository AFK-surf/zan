//go:build windows

package platform

import (
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
)

func TestInspectMachineInstallPath(t *testing.T) {
	pf, err := KnownProgramFilesX64()
	if err != nil {
		t.Fatal(err)
	}
	sys := filepath.Join(os.Getenv("SystemRoot"), "System32")
	for _, safe := range []struct {
		path    string
		wantDir bool
	}{{pf, true}, {sys, true}, {filepath.Join(sys, "kernel32.dll"), false}} {
		if ok, err := InspectMachineInstallPath(safe.path, safe.wantDir); !ok || err != nil {
			t.Errorf("%s: exists=%v err=%v, want a safe existing object", safe.path, ok, err)
		}
	}
	if _, err := InspectMachineInstallPath(filepath.Join(sys, "kernel32.dll"), true); !errors.Is(err, ErrMachinePathReparse) {
		t.Errorf("file where a directory belongs: %v", err)
	}

	tmp := t.TempDir()
	if ok, err := InspectMachineInstallPath(filepath.Join(tmp, "absent", "Zan"), true); ok || err != nil {
		t.Errorf("absent path: exists=%v err=%v", ok, err)
	}
	// A user temp directory always fails the ACL rule: the current user owns it
	// or holds full control of it, and is not an administrator SID.
	if ok, err := InspectMachineInstallPath(tmp, true); !ok || !errors.Is(err, ErrMachinePathUnsafe) {
		t.Errorf("user-writable directory: exists=%v err=%v", ok, err)
	}
	target := filepath.Join(tmp, "target")
	if err := os.Mkdir(target, 0o755); err != nil {
		t.Fatal(err)
	}
	junction := filepath.Join(tmp, "junction")
	if out, err := exec.Command("cmd", "/c", "mklink", "/J", junction, target).CombinedOutput(); err != nil {
		t.Fatalf("mklink /J: %v %s", err, out)
	}
	if ok, err := InspectMachineInstallPath(junction, true); !ok || !errors.Is(err, ErrMachinePathReparse) {
		t.Errorf("junction: exists=%v err=%v", ok, err)
	}
}
