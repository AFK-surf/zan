//go:build windows

package platform

import (
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"testing"

	"github.com/AFK-surf/zan/updater/internal/state"
)

func TestWindowsAdminPrivateDirAndTamperRejection(t *testing.T) {
	if !IsCurrentProcessAdmin() {
		t.Skip("requires elevated Windows runner")
	}
	root := t.TempDir()
	zanDir := filepath.Join(root, "Zan")
	updDir := filepath.Join(zanDir, "Updater")

	if err := EnsureAdminUpdaterDataDir(root, zanDir, updDir); err != nil {
		t.Fatalf("EnsureAdminUpdaterDataDir fresh: %v", err)
	}
	// Idempotent re-verification on already-protected dirs MUST succeed.
	if err := EnsureAdminUpdaterDataDir(root, zanDir, updDir); err != nil {
		t.Fatalf("EnsureAdminUpdaterDataDir idempotent: %v", err)
	}
	priv, err := CreateAdminPrivateDir(updDir)
	if err != nil {
		t.Fatalf("CreateAdminPrivateDir: %v", err)
	}
	_ = os.RemoveAll(priv)

	// Granting Users Modify on Updater MUST fail closed.
	cmd := exec.Command("icacls.exe", updDir, "/grant", "*S-1-5-32-545:(OI)(CI)M", "/Q")
	if out, err := cmd.CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users M: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(root, zanDir, updDir); err == nil {
		t.Fatalf("expected EnsureAdminUpdaterDataDir to reject non-admin-writable Updater dir")
	}
	if _, err := CreateAdminPrivateDir(updDir); err == nil {
		t.Fatalf("expected CreateAdminPrivateDir to reject non-admin-writable baseDir")
	}
	_ = exec.Command("icacls.exe", updDir, "/remove:g", "*S-1-5-32-545", "/Q").Run()

	// Granting Users Read+Execute on parent Zan dir is allowed, but Modify MUST be rejected.
	if out, err := exec.Command("icacls.exe", zanDir, "/grant", "*S-1-5-32-545:(RX)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users RX on Zan: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(root, zanDir, updDir); err != nil {
		t.Fatalf("expected read-only Users RX on parent Zan dir to be accepted, got: %v", err)
	}
	if out, err := exec.Command("icacls.exe", zanDir, "/grant", "*S-1-5-32-545:(M)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users M on Zan: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(root, zanDir, updDir); err == nil {
		t.Fatalf("expected non-admin-writable parent Zan dir to fail closed")
	}

	// Reparse point (junction) for Updater MUST fail closed.
	jRoot := t.TempDir()
	jTarget := filepath.Join(jRoot, "target")
	jZan := filepath.Join(jRoot, "Zan")
	jUpd := filepath.Join(jZan, "Updater")
	_ = os.MkdirAll(jTarget, 0o755)
	_ = os.MkdirAll(jZan, 0o755)
	if err := exec.Command("cmd", "/c", "mklink", "/J", jUpd, jTarget).Run(); err == nil {
		if err := EnsureAdminUpdaterDataDir(jRoot, jZan, jUpd); err == nil {
			t.Fatalf("expected junction Updater dir to fail closed")
		}
		_ = exec.Command("cmd", "/c", "rmdir", jUpd).Run()
	}
}

func TestWindowsOpenLocalRegularFileGuards(t *testing.T) {
	dir := t.TempDir()
	reg := filepath.Join(dir, "payload.bin")
	if err := os.WriteFile(reg, []byte("ok"), 0o600); err != nil {
		t.Fatal(err)
	}
	f, err := openLocalRegularFile(reg)
	if err != nil {
		t.Fatalf("openLocalRegularFile regular: %v", err)
	}
	_ = f.Close()

	for _, bad := range []string{
		`\\localhost\c$\Windows\win.ini`,
		`\\.\NUL`,
		`\\?\C:\Windows\win.ini`,
		dir,
	} {
		if f, err := openLocalRegularFile(bad); !errors.Is(err, ErrInvalidCandidate) {
			if f != nil {
				_ = f.Close()
			}
			t.Fatalf("openLocalRegularFile(%q): got err=%v, want ErrInvalidCandidate", bad, err)
		}
	}
}

func TestWindowsAcquireMachineUpdateLockContention(t *testing.T) {
	unlock, err := AcquireMachineUpdateLock()
	if err != nil {
		t.Fatalf("first AcquireMachineUpdateLock: %v", err)
	}
	if unlock2, err2 := AcquireMachineUpdateLock(); !errors.Is(err2, ErrMachineUpdateBusy) {
		if unlock2 != nil {
			unlock2()
		}
		unlock()
		t.Fatalf("second AcquireMachineUpdateLock: got err=%v, want ErrMachineUpdateBusy", err2)
	}
	unlock()
	unlock3, err3 := AcquireMachineUpdateLock()
	if err3 != nil {
		t.Fatalf("third AcquireMachineUpdateLock after release: %v", err3)
	}
	unlock3()
}

// TestWindowsRealMachineApplyNSISUpgrade executes a full, non-mocked Windows
// PF64 upgrade (0.4.6 -> 0.4.7) via RunMachineApply when ZAN_WIN_E2E_SETUP47 is
// provided by scripts/release/test-win-machine-installer.ps1.
func TestWindowsRealMachineApplyNSISUpgrade(t *testing.T) {
	setup47 := os.Getenv("ZAN_WIN_E2E_SETUP47")
	if setup47 == "" {
		t.Skip("ZAN_WIN_E2E_SETUP47 not set (invoked by test-win-machine-installer.ps1)")
	}
	if !IsCurrentProcessAdmin() {
		t.Fatal("E2E upgrade test requires administrator privileges")
	}
	setupBytes, err := os.ReadFile(setup47)
	if err != nil {
		t.Fatalf("read setup47: %v", err)
	}
	rawEnv, pinned, _ := makeTestSignedEnvelope(t, "0.4.7", setupBytes, false)

	userStage := t.TempDir()
	envPath := filepath.Join(userStage, "latest.json")
	if err := os.WriteFile(envPath, rawEnv, 0o600); err != nil {
		t.Fatal(err)
	}

	pf64, err := KnownProgramFilesX64()
	if err != nil {
		t.Fatalf("KnownProgramFilesX64: %v", err)
	}
	progData, err := KnownProgramData()
	if err != nil {
		t.Fatalf("KnownProgramData: %v", err)
	}
	installRoot := filepath.Join(pf64, "Zan")
	zanData := filepath.Join(progData, "Zan")
	updData := filepath.Join(zanData, "Updater")
	if err := EnsureAdminUpdaterDataDir(progData, zanData, updData); err != nil {
		t.Fatalf("EnsureAdminUpdaterDataDir: %v", err)
	}
	wmPath := filepath.Join(updData, "watermark.json")
	_ = os.Remove(wmPath)

	code, err := RunMachineApply(MachineApplyConfig{
		InstallRoot:            installRoot,
		WatermarkPath:          wmPath,
		EnvelopePath:           envPath,
		CandidateInstallerPath: setup47,
		PinnedKeys:             pinned,
		IsAdmin:                IsCurrentProcessAdmin,
		AcquireMachineLock:     AcquireMachineUpdateLock,
		CreatePrivateDir: func() (string, error) {
			return CreateAdminPrivateDir(updData)
		},
		ExecSetup: ExecSetupProcess,
	})
	if err != nil || code != 0 {
		t.Fatalf("RunMachineApply real NSIS upgrade failed: code=%d err=%v", code, err)
	}

	var bv state.BundleVersion
	if err := state.ReadJSON(filepath.Join(installRoot, MachineAppDirName, "zan-version.json"), &bv); err != nil {
		t.Fatalf("read upgraded zan-version.json: %v", err)
	}
	if bv.Version != "0.4.7" {
		t.Fatalf("installed version = %q, want 0.4.7", bv.Version)
	}
	if _, err := os.Stat(filepath.Join(installRoot, "Application.old")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("Application.old was not cleanly removed: %v", err)
	}
	wm, err := loadMachineWatermark(wmPath)
	if err != nil || wm.HighWaterVersion != "0.4.7" {
		t.Fatalf("watermark after real upgrade: wm=%+v err=%v", wm, err)
	}
}
