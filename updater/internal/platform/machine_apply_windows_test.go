//go:build windows

package platform

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func fileSHA256Hex(t *testing.T, p string) string {
	t.Helper()
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatalf("read %s: %v", p, err)
	}
	sum := sha256.Sum256(b)
	return hex.EncodeToString(sum[:])
}

func TestWindowsAdminPrivateDirAndTamperRejection(t *testing.T) {
	if !IsCurrentProcessAdmin() {
		t.Skip("requires elevated Windows runner")
	}

	// 1. Real C:\ProgramData parent MUST pass parent security check.
	realProgData, err := KnownProgramData()
	if err != nil {
		t.Fatalf("KnownProgramData: %v", err)
	}
	if err := verifyAdminOnlyDir(realProgData, winAllowedParentNonAdminMask, true); err != nil {
		t.Fatalf("real C:\\ProgramData failed parent check: %v", err)
	}

	// 2. Build a ProgramData-like safe parent dir (admin-owned, Users RX+create-subdir, CREATOR OWNER IO Full).
	scratch := t.TempDir()
	safeParent := filepath.Join(scratch, "SafeProgramData")
	if err := createAdminOnlyDirAtomic(safeParent, 0); err != nil {
		t.Fatalf("createAdminOnlyDirAtomic safeParent: %v", err)
	}
	if out, err := exec.Command("icacls.exe", safeParent, "/grant", "*S-1-5-32-545:(OI)(CI)(RX)", "/grant", "*S-1-5-32-545:(CI)(WD,AD,WEA,WA)", "/grant", "*S-1-3-0:(OI)(CI)(IO)(F)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls ProgramData-like parent: %v (%s)", err, string(out))
	}
	zanDir := filepath.Join(safeParent, "Zan")
	updDir := filepath.Join(zanDir, "Updater")

	if err := EnsureAdminUpdaterDataDir(safeParent, zanDir, updDir); err != nil {
		t.Fatalf("EnsureAdminUpdaterDataDir under ProgramData-like parent: %v", err)
	}
	if err := EnsureAdminUpdaterDataDir(safeParent, zanDir, updDir); err != nil {
		t.Fatalf("EnsureAdminUpdaterDataDir idempotent: %v", err)
	}

	// Valid admin-protected watermark written & read back via handle-verified reader MUST succeed.
	wmPath := filepath.Join(updDir, "watermark.json")
	wantWM := MachineWatermark{HighWaterVersion: "0.4.7", HighWaterPublishedAt: time.Now().UTC().Format(time.RFC3339)}
	if err := saveMachineWatermark(wmPath, wantWM, nil); err != nil {
		t.Fatalf("saveMachineWatermark: %v", err)
	}
	gotWM, err := loadMachineWatermark(wmPath, nil)
	if err != nil || gotWM.HighWaterVersion != "0.4.7" {
		t.Fatalf("loadMachineWatermark valid: wm=%+v err=%v", gotWM, err)
	}

	// Independent watermark.json ACL tamper (granting Users Read or Modify) MUST fail closed.
	if out, err := exec.Command("icacls.exe", wmPath, "/grant", "*S-1-5-32-545:(M)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users M on watermark.json: %v (%s)", err, string(out))
	}
	if _, err := loadMachineWatermark(wmPath, nil); !errors.Is(err, ErrCorruptWatermark) {
		t.Fatalf("expected tampered watermark.json ACL to fail with ErrCorruptWatermark, got: %v", err)
	}
	_ = exec.Command("icacls.exe", wmPath, "/remove:g", "*S-1-5-32-545", "/Q").Run()

	// Unsafe parent directory granting Users Modify/Delete-Child MUST fail closed.
	if out, err := exec.Command("icacls.exe", safeParent, "/grant", "*S-1-5-32-545:(M)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users M on safeParent: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(safeParent, zanDir, updDir); err == nil {
		t.Fatalf("expected parent dir granting Users Modify to fail closed")
	}
	_ = exec.Command("icacls.exe", safeParent, "/remove:g", "*S-1-5-32-545", "/Q").Run()

	priv, err := CreateAdminPrivateDir(updDir)
	if err != nil {
		t.Fatalf("CreateAdminPrivateDir: %v", err)
	}
	_ = os.RemoveAll(priv)

	// Granting Users Modify on Updater MUST fail closed.
	if out, err := exec.Command("icacls.exe", updDir, "/grant", "*S-1-5-32-545:(OI)(CI)M", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users M: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(safeParent, zanDir, updDir); err == nil {
		t.Fatalf("expected EnsureAdminUpdaterDataDir to reject non-admin-writable Updater dir")
	}
	if _, err := CreateAdminPrivateDir(updDir); err == nil {
		t.Fatalf("expected CreateAdminPrivateDir to reject non-admin-writable baseDir")
	}
	_ = exec.Command("icacls.exe", updDir, "/remove:g", "*S-1-5-32-545", "/Q").Run()

	// Granting Users RX on Zan dir is allowed, but Modify MUST be rejected.
	if out, err := exec.Command("icacls.exe", zanDir, "/grant", "*S-1-5-32-545:(RX)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users RX on Zan: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(safeParent, zanDir, updDir); err != nil {
		t.Fatalf("expected read-only Users RX on Zan dir to be accepted, got: %v", err)
	}
	if out, err := exec.Command("icacls.exe", zanDir, "/grant", "*S-1-5-32-545:(M)", "/Q").CombinedOutput(); err != nil {
		t.Fatalf("icacls grant Users M on Zan: %v (%s)", err, string(out))
	}
	if err := EnsureAdminUpdaterDataDir(safeParent, zanDir, updDir); err == nil {
		t.Fatalf("expected non-admin-writable Zan dir to fail closed")
	}

	// Reparse point (junction) for Updater MUST fail closed.
	jParent := filepath.Join(scratch, "JParent")
	_ = createAdminOnlyDirAtomic(jParent, 0)
	jTarget := filepath.Join(scratch, "JTarget")
	_ = os.MkdirAll(jTarget, 0o755)
	jZan := filepath.Join(jParent, "Zan")
	_ = createAdminOnlyDirAtomic(jZan, winAllowedNonAdminRXMask)
	jUpd := filepath.Join(jZan, "Updater")
	if out, err := exec.Command("cmd", "/c", "mklink", "/J", jUpd, jTarget).CombinedOutput(); err != nil {
		t.Fatalf("mklink /J %s -> %s failed: %v (%s)", jUpd, jTarget, err, string(out))
	}
	defer exec.Command("cmd", "/c", "rmdir", jUpd).Run()
	if err := EnsureAdminUpdaterDataDir(jParent, jZan, jUpd); err == nil {
		t.Fatalf("expected junction Updater dir to fail closed")
	}
}

func TestWindowsOpenLocalRegularFileGuards(t *testing.T) {
	dir := t.TempDir()
	reg := filepath.Join(dir, "payload.bin")
	if err := os.WriteFile(reg, []byte("ok"), 0o600); err != nil {
		t.Fatal(err)
	}
	type openStep struct {
		root  syscall.Handle
		name  string
		isDir bool
	}
	var steps []openStep
	f, err := openLocalRegularFileObserved(reg, func(root syscall.Handle, name string, isDir bool) {
		steps = append(steps, openStep{root: root, name: name, isDir: isDir})
	})
	if err != nil {
		t.Fatalf("openLocalRegularFileObserved regular: %v", err)
	}
	// Verify step-by-step handle-relative traversal order and exact handle file identity.
	if len(steps) < 3 || steps[0].root != 0 || !strings.HasPrefix(steps[0].name, `\??\`) || !steps[0].isDir {
		t.Fatalf("unexpected volume root step: %+v", steps)
	}
	for i := 1; i < len(steps); i++ {
		if steps[i].root == 0 || strings.Contains(steps[i].name, `\`) {
			t.Fatalf("step %d must open single component relative to verified parent handle: %+v", i, steps[i])
		}
	}
	if last := steps[len(steps)-1]; last.isDir || last.name != "payload.bin" {
		t.Fatalf("unexpected leaf step: %+v", last)
	}
	var gotInfo, wantInfo syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(syscall.Handle(f.Fd()), &gotInfo); err != nil {
		_ = f.Close()
		t.Fatalf("GetFileInformationByHandle opened: %v", err)
	}
	_ = f.Close()
	ref, err := os.Open(reg)
	if err != nil {
		t.Fatal(err)
	}
	_ = syscall.GetFileInformationByHandle(syscall.Handle(ref.Fd()), &wantInfo)
	_ = ref.Close()
	if gotInfo.VolumeSerialNumber != wantInfo.VolumeSerialNumber || gotInfo.FileIndexHigh != wantInfo.FileIndexHigh || gotInfo.FileIndexLow != wantInfo.FileIndexLow {
		t.Fatalf("opened handle identity mismatch: got (%x,%x,%x) want (%x,%x,%x)",
			gotInfo.VolumeSerialNumber, gotInfo.FileIndexHigh, gotInfo.FileIndexLow,
			wantInfo.VolumeSerialNumber, wantInfo.FileIndexHigh, wantInfo.FileIndexLow)
	}

	// Ancestor directory junction MUST stop traversal at the junction BEFORE opening leaf.bin.
	jTarget := filepath.Join(dir, "real-sub")
	_ = os.MkdirAll(jTarget, 0o755)
	_ = os.WriteFile(filepath.Join(jTarget, "leaf.bin"), []byte("ok"), 0o600)
	jLink := filepath.Join(dir, "junc-sub")
	if out, err := exec.Command("cmd", "/c", "mklink", "/J", jLink, jTarget).CombinedOutput(); err != nil {
		t.Fatalf("mklink /J %s -> %s failed: %v (%s)", jLink, jTarget, err, string(out))
	}
	defer exec.Command("cmd", "/c", "rmdir", jLink).Run()
	var jSteps []openStep
	if f, err := openLocalRegularFileObserved(filepath.Join(jLink, "leaf.bin"), func(root syscall.Handle, name string, isDir bool) {
		jSteps = append(jSteps, openStep{root: root, name: name, isDir: isDir})
	}); !errors.Is(err, ErrInvalidCandidate) {
		if f != nil {
			_ = f.Close()
		}
		t.Fatalf("ancestor junction: got err=%v, want ErrInvalidCandidate", err)
	}
	for _, s := range jSteps {
		if s.name == "leaf.bin" {
			t.Fatalf("traversal must stop at junction ancestor and never attempt to open leaf.bin: %+v", jSteps)
		}
	}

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
	if !IsCurrentProcessAdmin() {
		t.Skip("requires elevated Windows runner")
	}
	scratch := t.TempDir()
	updDir := filepath.Join(scratch, "Updater")
	if err := createAdminOnlyDirAtomic(updDir, 0); err != nil {
		t.Fatalf("createAdminOnlyDirAtomic: %v", err)
	}

	unlock, err := AcquireMachineUpdateLock(updDir)
	if err != nil {
		t.Fatalf("first AcquireMachineUpdateLock: %v", err)
	}
	if unlock2, err2 := AcquireMachineUpdateLock(updDir); !errors.Is(err2, ErrMachineUpdateBusy) {
		if unlock2 != nil {
			unlock2()
		}
		unlock()
		t.Fatalf("second AcquireMachineUpdateLock: got err=%v, want ErrMachineUpdateBusy", err2)
	}
	unlock()
	unlock3, err3 := AcquireMachineUpdateLock(updDir)
	if err3 != nil {
		t.Fatalf("third AcquireMachineUpdateLock after release: %v", err3)
	}
	unlock3()
}

// TestWindowsRealRootUpdaterSelfReplacementE2E runs the ACTUAL installed root
// %ProgramFiles%\Zan\zan-updater.exe process to self-replace 0.4.6 -> 0.4.7,
// verifies downgrade rejection by the newly installed 0.4.7 root updater,
// and then runs the new 0.4.7 root updater to upgrade 0.4.7 -> 0.4.8.
func TestWindowsRealRootUpdaterSelfReplacementE2E(t *testing.T) {
	setup47 := os.Getenv("ZAN_WIN_E2E_SETUP47")
	setup48 := os.Getenv("ZAN_WIN_E2E_SETUP48")
	if setup47 == "" || setup48 == "" {
		t.Skip("ZAN_WIN_E2E_SETUP47/48 not set (invoked by test-win-machine-installer.ps1)")
	}
	if !IsCurrentProcessAdmin() {
		t.Fatal("E2E upgrade test requires administrator privileges")
	}
	setup47Bytes, err := os.ReadFile(setup47)
	if err != nil {
		t.Fatalf("read setup47: %v", err)
	}
	setup48Bytes, err := os.ReadFile(setup48)
	if err != nil {
		t.Fatalf("read setup48: %v", err)
	}

	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	pubB64 := base64.StdEncoding.EncodeToString(pub)
	env47Bytes, _, _ := makeTestSignedEnvelopeWithKey(t, "0.4.7", setup47Bytes, false, pub, priv)
	env48Bytes, _, _ := makeTestSignedEnvelopeWithKey(t, "0.4.8", setup48Bytes, false, pub, priv)

	userStage := t.TempDir()
	env47Path := filepath.Join(userStage, "latest-0.4.7.json")
	env48Path := filepath.Join(userStage, "latest-0.4.8.json")
	if err := os.WriteFile(env47Path, env47Bytes, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(env48Path, env48Bytes, 0o600); err != nil {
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
	rootUpdater := filepath.Join(installRoot, "zan-updater.exe")
	rootLauncher := filepath.Join(installRoot, "ZanLauncher.exe")
	updData := filepath.Join(progData, "Zan", "Updater")
	wmPath := filepath.Join(updData, "watermark.json")

	updaterHash46 := fileSHA256Hex(t, rootUpdater)
	launcherHash46 := fileSHA256Hex(t, rootLauncher)

	runRootUpdater := func(workDir, envPath, setupPath string) (string, error) {
		cmd := exec.Command(rootUpdater, "machine-apply", "--envelope", envPath, "--installer", setupPath)
		cmd.Dir = workDir
		cmd.Env = append(os.Environ(), "ZAN_TEST_PINNED_KEY_B64="+pubB64)
		out, err := cmd.CombinedOutput()
		return string(out), err
	}

	holdFile := func(p string) func() {
		u16, err := syscall.UTF16PtrFromString(p)
		if err != nil {
			t.Fatalf("utf16 %s: %v", p, err)
		}
		h, err := syscall.CreateFile(u16, syscall.GENERIC_READ, syscall.FILE_SHARE_READ|syscall.FILE_SHARE_DELETE, nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL, 0)
		if err != nil {
			t.Fatalf("hold %s: %v", p, err)
		}
		return func() { _ = syscall.CloseHandle(h) }
	}

	// Step 1: Real v0.4.6 root zan-updater.exe process self-replaces to v0.4.7 even when
	// launched with CWD inside Application\ (while ZanLauncher.exe is held open).
	releaseLauncher46 := holdFile(rootLauncher)
	out, err := runRootUpdater(filepath.Join(installRoot, MachineAppDirName), env47Path, setup47)
	releaseLauncher46()
	if err != nil {
		t.Fatalf("real root zan-updater.exe (0.4.6 -> 0.4.7) failed: %v\n%s", err, out)
	}
	var bv state.BundleVersion
	if err := state.ReadJSON(filepath.Join(installRoot, MachineAppDirName, "zan-version.json"), &bv); err != nil || bv.Version != "0.4.7" {
		t.Fatalf("after 0.4.7 upgrade: bv=%+v err=%v", bv, err)
	}
	updaterHash47 := fileSHA256Hex(t, rootUpdater)
	launcherHash47 := fileSHA256Hex(t, rootLauncher)
	if updaterHash47 == updaterHash46 {
		t.Fatalf("root zan-updater.exe was NOT replaced during 0.4.6 -> 0.4.7 (sha256 unchanged: %s)", updaterHash47)
	}
	if launcherHash47 == launcherHash46 {
		t.Fatalf("root ZanLauncher.exe was NOT replaced during 0.4.6 -> 0.4.7 (sha256 unchanged: %s)", launcherHash47)
	}
	if _, err := os.Stat(filepath.Join(installRoot, "Application.old")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("Application.old was not cleanly removed after 0.4.7: %v", err)
	}
	wm, err := loadMachineWatermark(wmPath, nil)
	if err != nil || wm.HighWaterVersion != "0.4.7" {
		t.Fatalf("watermark after 0.4.7: wm=%+v err=%v", wm, err)
	}

	// Step 2: Newly installed v0.4.7 root zan-updater.exe MUST reject replay/downgrade of 0.4.7.
	if out, err := runRootUpdater(installRoot, env47Path, setup47); err == nil {
		t.Fatalf("expected v0.4.7 root updater to reject replay of 0.4.7, got exit 0:\n%s", out)
	}

	// Step 3: Newly installed v0.4.7 root zan-updater.exe upgrades cleanly to v0.4.8 while ZanLauncher.exe (0.4.7) is held open.
	releaseLauncher47 := holdFile(rootLauncher)
	out, err = runRootUpdater(installRoot, env48Path, setup48)
	releaseLauncher47()
	if err != nil {
		t.Fatalf("new root zan-updater.exe (0.4.7 -> 0.4.8) failed: %v\n%s", err, out)
	}
	if err := state.ReadJSON(filepath.Join(installRoot, MachineAppDirName, "zan-version.json"), &bv); err != nil || bv.Version != "0.4.8" {
		t.Fatalf("after 0.4.8 upgrade: bv=%+v err=%v", bv, err)
	}
	updaterHash48 := fileSHA256Hex(t, rootUpdater)
	launcherHash48 := fileSHA256Hex(t, rootLauncher)
	if updaterHash48 == updaterHash47 || launcherHash48 == launcherHash47 {
		t.Fatalf("root binaries were NOT replaced during 0.4.7 -> 0.4.8")
	}
	if _, err := os.Stat(filepath.Join(installRoot, "Application.old")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("Application.old was not cleanly removed after 0.4.8: %v", err)
	}
	wm, err = loadMachineWatermark(wmPath, nil)
	if err != nil || wm.HighWaterVersion != "0.4.8" {
		t.Fatalf("watermark after 0.4.8: wm=%+v err=%v", wm, err)
	}
	// Verify zero apply-* residual staging dirs under %ProgramData%\Zan\Updater.
	entries, err := os.ReadDir(updData)
	if err != nil {
		t.Fatalf("readdir %s: %v", updData, err)
	}
	for _, e := range entries {
		if strings.HasPrefix(e.Name(), "apply-") {
			t.Fatalf("residual private staging dir found in %s: %s", updData, e.Name())
		}
	}
}

func TestWindowsRealMachineDeltaApplyE2E(t *testing.T) {
	stage47 := os.Getenv("ZAN_WIN_E2E_DELTA_STAGE47")
	stage48 := os.Getenv("ZAN_WIN_E2E_DELTA_STAGE48")
	if stage47 == "" || stage48 == "" {
		t.Skip("ZAN_WIN_E2E_DELTA_STAGE47/48 not set (invoked by test-win-machine-installer.ps1)")
	}
	if !IsCurrentProcessAdmin() {
		t.Fatal("E2E delta upgrade test requires administrator privileges")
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
	appDir := filepath.Join(installRoot, MachineAppDirName)
	rootUpdater := filepath.Join(installRoot, "zan-updater.exe")
	rootLauncher := filepath.Join(installRoot, "ZanLauncher.exe")
	rootUninst := filepath.Join(installRoot, "Uninstall.exe")
	updData := filepath.Join(progData, "Zan", "Updater")
	wmPath := filepath.Join(updData, "watermark.json")

	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	pubB64 := base64.StdEncoding.EncodeToString(pub)
	userStage := t.TempDir()

	buildDeltaAndEnv := func(fromDir, toDir, fromVer, toVer string) (string, string) {
		t.Helper()
		deltaPath := filepath.Join(userStage, "Zan-Delta-"+toVer+"-from-"+fromVer+"-win32-x64.zdelta")
		stats, err := delta.BuildDelta(fromDir, toDir, "win32-x64", fromVer, toVer, deltaPath)
		if err != nil {
			t.Fatalf("BuildDelta %s->%s: %v", fromVer, toVer, err)
		}
		now := time.Now().UTC()
		m := manifest.Manifest{
			SchemaVersion:    1,
			Channel:          "stable",
			Version:          toVer,
			EngineVersion:    "160.0.8195.19",
			PublishedAt:      now.Add(-5 * time.Minute).Format(time.RFC3339),
			ExpiresAt:        now.Add(7 * 24 * time.Hour).Format(time.RFC3339),
			MinBinaryVersion: "0.4.0",
			RolloutPercent:   100,
			Platforms: map[string]manifest.PlatformArtifact{
				"win32-x64": {
					TreeSHA256: stats.ToTreeSHA,
					Installer: manifest.FileArtifact{
						URL:    "releases/" + toVer + "/Zan-Setup-" + toVer + "-win32-x64.exe",
						SHA256: strings.Repeat("d", 64),
						Size:   stats.DeltaSize * 4,
					},
					Archive: manifest.FileArtifact{
						URL:    "releases/" + toVer + "/Zan-" + toVer + "-win32-x64.zip",
						SHA256: strings.Repeat("b", 64),
						Size:   stats.DeltaSize * 4,
					},
					Deltas: []manifest.DeltaArtifact{{
						FromVersion:    fromVer,
						FromTreeSHA256: stats.FromTreeSHA,
						URL:            "releases/" + toVer + "/deltas/win32-x64-from-" + fromVer + ".zdelta",
						SHA256:         stats.DeltaSHA256,
						Size:           stats.DeltaSize,
						Format:         delta.DeltaFormatV1,
					}},
				},
			},
		}
		rawM, _ := json.Marshal(m)
		sig := ed25519.Sign(priv, append([]byte(manifest.SignatureDomainSep), rawM...))
		rawEnv, _ := json.Marshal(manifest.Envelope{
			SchemaVersion: 1,
			Signed:        base64.StdEncoding.EncodeToString(rawM),
			Sigs:          []manifest.Signature{{KeyID: "test-rel-1", Sig: base64.StdEncoding.EncodeToString(sig)}},
		})
		envPath := filepath.Join(userStage, "Zan-Delta-"+toVer+"-latest.json")
		if err := os.WriteFile(envPath, rawEnv, 0o600); err != nil {
			t.Fatal(err)
		}
		return envPath, deltaPath
	}

	runRootDelta := func(workDir, envPath, deltaPath string) (string, error) {
		cmd := exec.Command(rootUpdater, "machine-apply", "--envelope", envPath, "--delta", deltaPath)
		cmd.Dir = workDir
		cmd.Env = append(os.Environ(), "ZAN_TEST_PINNED_KEY_B64="+pubB64)
		out, err := cmd.CombinedOutput()
		return string(out), err
	}

	holdFile := func(p string) func() {
		u16, err := syscall.UTF16PtrFromString(p)
		if err != nil {
			t.Fatalf("utf16 %s: %v", p, err)
		}
		h, err := syscall.CreateFile(u16, syscall.GENERIC_READ, syscall.FILE_SHARE_READ|syscall.FILE_SHARE_DELETE, nil, syscall.OPEN_EXISTING, syscall.FILE_ATTRIBUTE_NORMAL, 0)
		if err != nil {
			t.Fatalf("hold %s: %v", p, err)
		}
		return func() { _ = syscall.CloseHandle(h) }
	}

	updaterHash46 := fileSHA256Hex(t, rootUpdater)
	launcherHash46 := fileSHA256Hex(t, rootLauncher)
	uninstHash46 := fileSHA256Hex(t, rootUninst)

	env47, delta47 := buildDeltaAndEnv(appDir, stage47, "0.4.6", "0.4.7")
	release46 := holdFile(rootLauncher)
	out, err := runRootDelta(appDir, env47, delta47)
	release46()
	if err != nil {
		t.Fatalf("real delta machine-apply 0.4.6 -> 0.4.7 failed: %v\n%s", err, out)
	}
	if st := ReadMachineInstallState(installRoot); !st.Complete("0.4.7") {
		t.Fatalf("after 0.4.7 delta: state=%+v", st)
	}
	updaterHash47 := fileSHA256Hex(t, rootUpdater)
	launcherHash47 := fileSHA256Hex(t, rootLauncher)
	if updaterHash47 == updaterHash46 || launcherHash47 == launcherHash46 {
		t.Fatalf("root binaries were not updated by 0.4.7 delta")
	}
	if got := fileSHA256Hex(t, rootUninst); got != uninstHash46 {
		t.Fatalf("Uninstall.exe changed during delta upgrade")
	}
	if gotVer, ok := regReadSZMachine(winHKeyLocalMachine, winMachineUninstallSubky, "DisplayVersion"); !ok || gotVer != "0.4.7" {
		t.Fatalf("HKLM DisplayVersion = %q (ok=%v), want 0.4.7", gotVer, ok)
	}
	if _, err := os.Stat(filepath.Join(installRoot, "Application.old")); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("Application.old leftover after 0.4.7 delta: %v", err)
	}
	if wm, err := loadMachineWatermark(wmPath, nil); err != nil || wm.HighWaterVersion != "0.4.7" {
		t.Fatalf("watermark after 0.4.7 delta: wm=%+v err=%v", wm, err)
	}

	if out, err := runRootDelta(installRoot, env47, delta47); err == nil {
		t.Fatalf("replay of 0.4.7 delta unexpectedly succeeded:\n%s", out)
	}

	env48, delta48 := buildDeltaAndEnv(appDir, stage48, "0.4.7", "0.4.8")
	release47 := holdFile(rootLauncher)
	out, err = runRootDelta(installRoot, env48, delta48)
	release47()
	if err != nil {
		t.Fatalf("real delta machine-apply 0.4.7 -> 0.4.8 failed: %v\n%s", err, out)
	}
	if st := ReadMachineInstallState(installRoot); !st.Complete("0.4.8") {
		t.Fatalf("after 0.4.8 delta: state=%+v", st)
	}
	if fileSHA256Hex(t, rootUpdater) == updaterHash47 || fileSHA256Hex(t, rootLauncher) == launcherHash47 {
		t.Fatalf("root binaries were not updated by 0.4.8 delta")
	}
	if got := fileSHA256Hex(t, rootUninst); got != uninstHash46 {
		t.Fatalf("Uninstall.exe changed during 0.4.8 delta upgrade")
	}
	if gotVer, ok := regReadSZMachine(winHKeyLocalMachine, winMachineUninstallSubky, "DisplayVersion"); !ok || gotVer != "0.4.8" {
		t.Fatalf("HKLM DisplayVersion = %q (ok=%v), want 0.4.8", gotVer, ok)
	}
	if wm, err := loadMachineWatermark(wmPath, nil); err != nil || wm.HighWaterVersion != "0.4.8" {
		t.Fatalf("watermark after 0.4.8 delta: wm=%+v err=%v", wm, err)
	}
	entries, err := os.ReadDir(updData)
	if err != nil {
		t.Fatalf("readdir %s: %v", updData, err)
	}
	for _, e := range entries {
		if strings.HasPrefix(e.Name(), "apply-") {
			t.Fatalf("residual private staging dir found in %s: %s", updData, e.Name())
		}
	}
}
