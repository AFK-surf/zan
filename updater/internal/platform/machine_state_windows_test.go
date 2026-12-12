//go:build windows

package platform

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"testing"
)

// TestWindowsRealMachineApplyRowsE2E drives the installed root zan-updater.exe
// machine-apply and the ZANSFX02 Setups themselves through the rows of
// ClassifyMachineApply on the real %ProgramFiles%\Zan, starting from an
// installed 0.4.6 (test-win-machine-installer.ps1 -Format sfx, T16).
func TestWindowsRealMachineApplyRowsE2E(t *testing.T) {
	setup47, setup48 := os.Getenv("ZAN_WIN_E2E_SFX47"), os.Getenv("ZAN_WIN_E2E_SFX48")
	if setup47 == "" || setup48 == "" {
		t.Skip("ZAN_WIN_E2E_SFX47/48 not set (invoked by test-win-machine-installer.ps1 -Format sfx)")
	}
	if !IsCurrentProcessAdmin() {
		t.Fatal("requires administrator privileges")
	}
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	stage := t.TempDir()
	envFor := func(ver, setup string) string {
		raw, err := os.ReadFile(setup)
		if err != nil {
			t.Fatal(err)
		}
		env, _, _ := makeTestSignedEnvelopeWithKey(t, ver, raw, false, pub, priv)
		p := filepath.Join(stage, "latest-"+ver+".json")
		if err := os.WriteFile(p, env, 0o600); err != nil {
			t.Fatal(err)
		}
		return p
	}
	env47, env48 := envFor("0.4.7", setup47), envFor("0.4.8", setup48)

	pf64, err := KnownProgramFilesX64()
	if err != nil {
		t.Fatal(err)
	}
	root := filepath.Join(pf64, "Zan")
	machineApply := func(env, setup string) int {
		t.Helper()
		cmd := exec.Command(filepath.Join(root, "zan-updater.exe"), "machine-apply", "--envelope", env, "--installer", setup)
		cmd.Dir = root
		cmd.Env = append(os.Environ(), "ZAN_TEST_PINNED_KEY_B64="+base64.StdEncoding.EncodeToString(pub))
		out, err := cmd.CombinedOutput()
		var exitErr *exec.ExitError
		if err != nil && !errors.As(err, &exitErr) {
			t.Fatalf("machine-apply: %v\n%s", err, out)
		}
		t.Logf("machine-apply %s -> %d\n%s", filepath.Base(env), cmd.ProcessState.ExitCode(), out)
		return cmd.ProcessState.ExitCode()
	}
	runSetup := func(setup string) int {
		t.Helper()
		cmd := exec.Command(setup, "/S")
		_ = cmd.Run()
		return cmd.ProcessState.ExitCode()
	}
	write := func(rel, body string) {
		t.Helper()
		if err := os.WriteFile(filepath.Join(root, rel), []byte(body), 0o644); err != nil {
			t.Fatal(err)
		}
	}
	marker := func(ver string) string { return "zan=" + ver + "\r\n" + MachineLayoutMarkerLine + "\r\n" }

	// resume: Setup 0.4.7 swapped its tree and stopped before its marker.
	if code := runSetup(setup47); code != 0 {
		t.Fatalf("Setup 0.4.7: %d", code)
	}
	write(".zan-installed", marker("0.4.6"))
	write(MachineStagingMarkerFile, marker("0.4.7")+"sha256="+fileSHA256Hex(t, setup47)+"\r\n")
	if code := machineApply(env47, setup47); code != 0 {
		t.Fatalf("resume: machine-apply exited %d", code)
	}
	if st := ReadMachineInstallState(root); !st.Complete("0.4.7") {
		t.Fatalf("resume: root %+v", st)
	}

	// conflict: committed 0.4.6, Application 0.4.8 half installed, candidate 0.4.7.
	if code := runSetup(setup48); code != 0 {
		t.Fatalf("Setup 0.4.8: %d", code)
	}
	write(".zan-installed", marker("0.4.6"))
	write(MachineStagingMarkerFile, marker("0.4.8")+"sha256="+fileSHA256Hex(t, setup48)+"\r\n")
	if code := machineApply(env47, setup47); code != MachineConflictExitCode {
		t.Fatalf("conflict: machine-apply exited %d, want %d", code, MachineConflictExitCode)
	}
	if code := runSetup(setup47); code != MachineConflictExitCode {
		t.Fatalf("conflict: Setup 0.4.7 by hand exited %d, want %d", code, MachineConflictExitCode)
	}
	if st := ReadMachineInstallState(root); st.Tree != "0.4.8" {
		t.Fatalf("conflict: the 0.4.8 tree was replaced: %+v", st)
	}

	// receipt: 0.4.8 finished but was never recorded; no Setup runs (the sentinel survives).
	write(".zan-installed", marker("0.4.8"))
	if err := os.Remove(filepath.Join(root, MachineStagingMarkerFile)); err != nil {
		t.Fatal(err)
	}
	write(filepath.Join(MachineAppDirName, "receipt-sentinel"), "x")
	if code := machineApply(env48, setup48); code != 0 {
		t.Fatalf("receipt: machine-apply exited %d", code)
	}
	if _, err := os.Stat(filepath.Join(root, MachineAppDirName, "receipt-sentinel")); err != nil {
		t.Fatalf("receipt ran Setup: %v", err)
	}
	// replay: the same again is refused.
	if code := machineApply(env48, setup48); code == 0 {
		t.Fatal("replay of a recorded 0.4.8 succeeded")
	}
	_ = os.Remove(filepath.Join(root, MachineAppDirName, "receipt-sentinel"))
}
