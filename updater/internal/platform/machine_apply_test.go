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
	"path/filepath"
	"slices"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
)

func makeTestSignedEnvelopeWithKey(t *testing.T, ver string, installerBytes []byte, expired bool, pub ed25519.PublicKey, priv ed25519.PrivateKey) ([]byte, []keys.PinnedKey, string) {
	t.Helper()
	sum := sha256.Sum256(installerBytes)
	shaHex := hex.EncodeToString(sum[:])
	now := time.Now().UTC()
	exp := now.Add(7 * 24 * time.Hour)
	if expired {
		exp = now.Add(-1 * time.Hour)
	}
	m := manifest.Manifest{
		SchemaVersion:    1,
		Channel:          "stable",
		Version:          ver,
		EngineVersion:    "160.0.8195.19",
		PublishedAt:      now.Add(-5 * time.Minute).Format(time.RFC3339),
		ExpiresAt:        exp.Format(time.RFC3339),
		MinBinaryVersion: "0.4.0",
		RolloutPercent:   100,
		Platforms: map[string]manifest.PlatformArtifact{
			"win32-x64": {
				TreeSHA256: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
				Installer: manifest.FileArtifact{
					URL:    "releases/" + ver + "/Zan-Setup-" + ver + "-win32-x64.exe",
					SHA256: shaHex,
					Size:   int64(len(installerBytes)),
				},
				Archive: manifest.FileArtifact{
					URL:    "releases/" + ver + "/Zan-" + ver + "-win32-x64.zip",
					SHA256: "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
					Size:   1024,
				},
			},
		},
	}
	rawM, err := json.Marshal(m)
	if err != nil {
		t.Fatal(err)
	}
	sig := ed25519.Sign(priv, append([]byte(manifest.SignatureDomainSep), rawM...))
	env := manifest.Envelope{
		SchemaVersion: 1,
		Signed:        base64.StdEncoding.EncodeToString(rawM),
		Sigs: []manifest.Signature{
			{KeyID: "test-rel-1", Sig: base64.StdEncoding.EncodeToString(sig)},
		},
	}
	rawEnv, err := json.Marshal(env)
	if err != nil {
		t.Fatal(err)
	}
	return rawEnv, []keys.PinnedKey{{ID: "test-rel-1", Role: keys.RoleRelease, PublicKey: pub}}, shaHex
}

func makeTestSignedEnvelope(t *testing.T, ver string, installerBytes []byte, expired bool) ([]byte, []keys.PinnedKey, string) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return makeTestSignedEnvelopeWithKey(t, ver, installerBytes, expired, pub, priv)
}

func makeFakeMachineInstallRoot(t *testing.T, ver string) string {
	t.Helper()
	root := t.TempDir()
	appDir := filepath.Join(root, MachineAppDirName)
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(appDir, "chrome.exe"), []byte("chrome"), 0o755); err != nil {
		t.Fatal(err)
	}
	fakeSetupCommits(t, root, ver)
	return root
}

// fakeSetupCommits leaves root as a finished Setup of ver does: tree, committed marker, no staging.
func fakeSetupCommits(t *testing.T, root, ver string) {
	t.Helper()
	if err := os.WriteFile(filepath.Join(root, MachineAppDirName, "zan-version.json"), []byte(`{"version":"`+ver+`","platform":"win32-x64"}`), 0o644); err != nil {
		t.Error(err)
	}
	if err := os.WriteFile(filepath.Join(root, ".zan-installed"), []byte("zan="+ver+"\r\n"+MachineLayoutMarkerLine+"\r\n"), 0o644); err != nil {
		t.Error(err)
	}
	for _, prog := range []string{"ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe"} {
		if err := os.WriteFile(filepath.Join(root, prog), []byte(prog+" "+ver), 0o755); err != nil {
			t.Error(err)
		}
	}
	_ = os.Remove(filepath.Join(root, MachineStagingMarkerFile))
}

func plainReadWM(path string, _ int64) ([]byte, error) { return os.ReadFile(path) }
func plainWriteWM(path string, data []byte) error      { return os.WriteFile(path, data, 0o600) }

func TestValidateStagedInstallerCandidate(t *testing.T) {
	stagedDir := t.TempDir()
	payload := []byte("fake-nsis-setup-payload")
	sum := sha256.Sum256(payload)
	shaHex := hex.EncodeToString(sum[:])

	goodExe := filepath.Join(stagedDir, "Zan-Setup-0.4.7-win32-x64.exe")
	if err := os.WriteFile(goodExe, payload, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := ValidateStagedInstallerCandidate(stagedDir, goodExe, shaHex, int64(len(payload))); err != nil {
		t.Fatalf("expected valid candidate to pass, got: %v", err)
	}

	// Path traversal outside stagedDir MUST be rejected.
	outsideDir := t.TempDir()
	outsideExe := filepath.Join(outsideDir, "evil.exe")
	if err := os.WriteFile(outsideExe, payload, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := ValidateStagedInstallerCandidate(stagedDir, outsideExe, shaHex, int64(len(payload))); !errors.Is(err, ErrInvalidCandidate) {
		t.Fatalf("expected ErrInvalidCandidate for path escape, got: %v", err)
	}

	// Symlink inside stagedDir MUST be rejected.
	linkExe := filepath.Join(stagedDir, "link.exe")
	if err := os.Symlink(outsideExe, linkExe); err == nil {
		if err := ValidateStagedInstallerCandidate(stagedDir, linkExe, shaHex, int64(len(payload))); !errors.Is(err, ErrInvalidCandidate) {
			t.Fatalf("expected ErrInvalidCandidate for symlink, got: %v", err)
		}
	}

	// Tampered bytes (SHA-256 mismatch) MUST be rejected.
	if err := os.WriteFile(goodExe, []byte("tampered-payload-bytes!"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := ValidateStagedInstallerCandidate(stagedDir, goodExe, shaHex, int64(len(payload))); !errors.Is(err, ErrInvalidCandidate) {
		t.Fatalf("expected ErrInvalidCandidate for sha256 mismatch, got: %v", err)
	}
}

func TestRunMachineApplyHappyPathPrivateCopyAndWatermark(t *testing.T) {
	root := makeFakeMachineInstallRoot(t, "0.4.6")
	payload := []byte("signed-zan-setup-0.4.7-bytes")
	rawEnv, pinned, _ := makeTestSignedEnvelope(t, "0.4.7", payload, false)

	userDir := t.TempDir()
	envPath := filepath.Join(userDir, "latest.json")
	candPath := filepath.Join(userDir, "Zan-Setup-0.4.7-win32-x64.exe")
	if err := os.WriteFile(envPath, rawEnv, 0o600); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(candPath, payload, 0o600); err != nil {
		t.Fatal(err)
	}

	progData := t.TempDir()
	wmPath := filepath.Join(progData, "watermark.json")
	var executedExe string
	var executedArgs []string
	var createdPrivDir string

	code, err := RunMachineApply(MachineApplyConfig{
		InstallRoot:            root,
		WatermarkPath:          wmPath,
		EnvelopePath:           envPath,
		CandidateInstallerPath: candPath,
		PinnedKeys:             pinned,
		IsAdmin:                func() bool { return true },
		ReadWatermarkFile:      plainReadWM,
		WriteWatermarkFile:     plainWriteWM,
		CreatePrivateDir: func() (string, error) {
			d, err := os.MkdirTemp(progData, "priv-*")
			createdPrivDir = d
			return d, err
		},
		ExecSetup: func(exePath string, args []string) (int, error) {
			executedExe = exePath
			executedArgs = append([]string(nil), args...)
			if exePath == candPath {
				t.Errorf("ExecSetup executed user candidate path directly instead of private copy")
			}
			got, readErr := os.ReadFile(exePath)
			if readErr != nil || string(got) != string(payload) {
				t.Errorf("private copy mismatch: err=%v len=%d", readErr, len(got))
			}
			fakeSetupCommits(t, root, "0.4.7")
			return 0, nil
		},
	})
	if err != nil || code != 0 {
		t.Fatalf("RunMachineApply failed: code=%d err=%v", code, err)
	}
	if !slices.Equal(executedArgs, []string{"/S"}) {
		t.Fatalf("ExecSetup args = %v, want [/S]", executedArgs)
	}
	if executedExe == "" || filepath.Dir(executedExe) != createdPrivDir {
		t.Fatalf("ExecSetup path %q not inside private dir %q", executedExe, createdPrivDir)
	}
	if _, statErr := os.Stat(createdPrivDir); !errors.Is(statErr, os.ErrNotExist) {
		t.Fatalf("private dir %q was not cleaned up after RunMachineApply", createdPrivDir)
	}

	var wm MachineWatermark
	if err := state.ReadJSON(wmPath, &wm); err != nil {
		t.Fatalf("read watermark.json: %v", err)
	}
	if wm.HighWaterVersion != "0.4.7" {
		t.Fatalf("HighWaterVersion = %q, want 0.4.7", wm.HighWaterVersion)
	}
}

func TestRunMachineApplyNegativeGuards(t *testing.T) {
	root := makeFakeMachineInstallRoot(t, "0.4.6")
	payload := []byte("signed-zan-setup-0.4.7-bytes")
	rawEnv, pinned, _ := makeTestSignedEnvelope(t, "0.4.7", payload, false)

	userDir := t.TempDir()
	envPath := filepath.Join(userDir, "latest.json")
	candPath := filepath.Join(userDir, "Zan-Setup-0.4.7-win32-x64.exe")
	_ = os.WriteFile(envPath, rawEnv, 0o600)
	_ = os.WriteFile(candPath, payload, 0o600)

	execCalled := false
	neverExec := func(string, []string) (int, error) {
		execCalled = true
		return 0, nil
	}
	mkPriv := func() (string, error) { return t.TempDir(), nil }

	// 1. Non-admin caller MUST be rejected with ErrNotElevated (code 5) before touching machine dir.
	prepCalled := false
	code, err := RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: envPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return false },
		PrepareMachineDir: func() error { prepCalled = true; return nil },
		CreatePrivateDir:  mkPriv, ExecSetup: neverExec,
	})
	if code != 5 || !errors.Is(err, ErrNotElevated) || execCalled || prepCalled {
		t.Fatalf("non-admin: code=%d err=%v execCalled=%v prepCalled=%v", code, err, execCalled, prepCalled)
	}

	// 2. Invalid/unsigned envelope MUST fail BEFORE PrepareMachineDir is invoked.
	badEnvPath := filepath.Join(userDir, "bad-sig.json")
	_ = os.WriteFile(badEnvPath, []byte(`{"schemaVersion":1,"signed":"e30=","sigs":[{"keyId":"test-rel-1","sig":"AAAA"}]}`), 0o600)
	prepCalled = false
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: badEnvPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		PrepareMachineDir: func() error { prepCalled = true; return nil },
		CreatePrivateDir:  mkPriv, ExecSetup: neverExec,
	})
	if code == 0 || err == nil || execCalled || prepCalled {
		t.Fatalf("tampered sig: code=%d err=%v execCalled=%v prepCalled=%v", code, err, execCalled, prepCalled)
	}

	// 3. Relative/non-existent candidate path MUST fail BEFORE PrepareMachineDir is invoked.
	prepCalled = false
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: envPath, CandidateInstallerPath: "relative/setup.exe",
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		PrepareMachineDir: func() error { prepCalled = true; return nil },
		CreatePrivateDir:  mkPriv, ExecSetup: neverExec,
	})
	if code == 0 || !errors.Is(err, ErrInvalidCandidate) || execCalled || prepCalled {
		t.Fatalf("relative candidate: code=%d err=%v execCalled=%v prepCalled=%v", code, err, execCalled, prepCalled)
	}

	// 4. Tampered candidate installer bytes MUST be rejected before ExecSetup.
	tamperedPath := filepath.Join(userDir, "tampered.exe")
	_ = os.WriteFile(tamperedPath, []byte("evil-tampered-bytes-not-matching"), 0o600)
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: envPath, CandidateInstallerPath: tamperedPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: mkPriv, ExecSetup: neverExec,
	})
	if code == 0 || !errors.Is(err, ErrInvalidCandidate) || execCalled {
		t.Fatalf("tampered: code=%d err=%v execCalled=%v", code, err, execCalled)
	}

	// 5. A downgrade candidate (0.4.5 < installed 0.4.6) MUST be refused without running Setup.
	oldEnv, oldPinned, _ := makeTestSignedEnvelope(t, "0.4.5", payload, false)
	oldEnvPath := filepath.Join(userDir, "old.json")
	_ = os.WriteFile(oldEnvPath, oldEnv, 0o600)
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: oldEnvPath, CandidateInstallerPath: candPath,
		PinnedKeys: oldPinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: mkPriv, ExecSetup: neverExec,
	})
	if code != MachineConflictExitCode || !errors.Is(err, ErrMachineInstallConflict) || execCalled {
		t.Fatalf("downgrade: code=%d err=%v execCalled=%v", code, err, execCalled)
	}

	// 6. Expired manifest MUST be rejected before PrepareMachineDir.
	expEnv, expPinned, _ := makeTestSignedEnvelope(t, "0.4.8", payload, true)
	expEnvPath := filepath.Join(userDir, "expired.json")
	_ = os.WriteFile(expEnvPath, expEnv, 0o600)
	prepCalled = false
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: expEnvPath, CandidateInstallerPath: candPath,
		PinnedKeys: expPinned, IsAdmin: func() bool { return true },
		PrepareMachineDir: func() error { prepCalled = true; return nil },
		CreatePrivateDir:  mkPriv, ExecSetup: neverExec,
	})
	if code == 0 || err == nil || execCalled || prepCalled {
		t.Fatalf("expired: code=%d err=%v execCalled=%v prepCalled=%v", code, err, execCalled, prepCalled)
	}

	// 7. Corrupt watermark.json MUST fail closed (never reset).
	badWM := filepath.Join(t.TempDir(), "watermark.json")
	_ = os.WriteFile(badWM, []byte("{corrupt"), 0o600)
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, WatermarkPath: badWM, EnvelopePath: envPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: mkPriv, ExecSetup: neverExec,
	})
	if code == 0 || err == nil || execCalled {
		t.Fatalf("corrupt watermark: code=%d err=%v execCalled=%v", code, err, execCalled)
	}

	// 8. Non-zero Setup exit code (e.g. 3 = browser running) MUST propagate and NOT advance watermark.
	wmNoAdvance := filepath.Join(t.TempDir(), "watermark.json")
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, WatermarkPath: wmNoAdvance, EnvelopePath: envPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: mkPriv, ExecSetup: func(string, []string) (int, error) { return 3, nil },
	})
	if code != 3 || err != nil {
		t.Fatalf("busy exit code: code=%d err=%v, want (3, nil)", code, err)
	}
	if _, statErr := os.Stat(wmNoAdvance); !errors.Is(statErr, os.ErrNotExist) {
		t.Fatalf("watermark must not be written when Setup exits non-zero")
	}

	// 9. Lock contention MUST return code 4 (ErrMachineUpdateBusy) without executing Setup.
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, EnvelopePath: envPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		AcquireMachineLock: func() (func(), error) { return nil, ErrMachineUpdateBusy },
		CreatePrivateDir:   mkPriv, ExecSetup: neverExec,
	})
	if code != 4 || !errors.Is(err, ErrMachineUpdateBusy) || execCalled {
		t.Fatalf("lock busy: code=%d err=%v execCalled=%v", code, err, execCalled)
	}

	// 10. Setup exiting 0 without actually upgrading zan-version.json MUST fail and NOT advance watermark.
	wmMismatch := filepath.Join(t.TempDir(), "watermark.json")
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, WatermarkPath: wmMismatch, EnvelopePath: envPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: mkPriv, ExecSetup: func(string, []string) (int, error) { return 0, nil },
	})
	if code == 0 || err == nil {
		t.Fatalf("version mismatch after setup exit 0: expected error, got code=%d err=%v", code, err)
	}
	if _, statErr := os.Stat(wmMismatch); !errors.Is(statErr, os.ErrNotExist) {
		t.Fatalf("watermark must not advance when installed version did not change after setup exit 0")
	}
}

func TestParseMachineWatermarkStrictValidation(t *testing.T) {
	badCases := map[string]string{
		"null":             `null`,
		"empty_obj":        `{}`,
		"unknown_field":    `{"highWaterVersion":"0.4.7","highWaterPublishedAt":"2026-12-11T00:00:00Z","extra":1}`,
		"trailing_garbage": `{"highWaterVersion":"0.4.7","highWaterPublishedAt":"2026-12-11T00:00:00Z"} {}`,
		"bad_semver":       `{"highWaterVersion":"not-semver","highWaterPublishedAt":"2026-12-11T00:00:00Z"}`,
		"bad_rfc3339":      `{"highWaterVersion":"0.4.7","highWaterPublishedAt":"not-a-timestamp"}`,
		"missing_pub_at":   `{"highWaterVersion":"0.4.7"}`,
		"pub_without_ver":  `{"highWaterPublishedAt":"2026-12-11T00:00:00Z","revokedKeyIds":["k1"]}`,
		"empty_revoked_id": `{"revokedKeyIds":[""]}`,
	}
	for name, body := range badCases {
		t.Run(name, func(t *testing.T) {
			if _, err := parseMachineWatermark([]byte(body)); !errors.Is(err, ErrCorruptWatermark) {
				t.Fatalf("case %s: got err=%v, want ErrCorruptWatermark", name, err)
			}
		})
	}

	// Revocation-only watermark (no highWaterVersion yet) MUST be accepted.
	wm, err := parseMachineWatermark([]byte(`{"revokedKeyIds":["compromised-rel-1"]}`))
	if err != nil || !slices.Equal(wm.RevokedKeyIds, []string{"compromised-rel-1"}) {
		t.Fatalf("revocation-only watermark failed: wm=%+v err=%v", wm, err)
	}
}

func TestRunMachineApplyPersistsRootRevocationEvenWhenPausedOrSetupFails(t *testing.T) {
	root := makeFakeMachineInstallRoot(t, "0.4.6")
	payload := []byte("signed-zan-setup-0.4.7-bytes")
	sum := sha256.Sum256(payload)
	shaHex := hex.EncodeToString(sum[:])

	rootPub, rootPriv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	pinned := []keys.PinnedKey{{ID: "test-root-1", Role: keys.RoleRoot, PublicKey: rootPub}}

	makeRootRevokedEnv := func(paused bool) []byte {
		now := time.Now().UTC()
		m := manifest.Manifest{
			SchemaVersion:    1,
			Channel:          "stable",
			Version:          "0.4.7",
			EngineVersion:    "160.0.8195.19",
			PublishedAt:      now.Add(-5 * time.Minute).Format(time.RFC3339),
			ExpiresAt:        now.Add(7 * 24 * time.Hour).Format(time.RFC3339),
			MinBinaryVersion: "0.4.0",
			RolloutPercent:   100,
			Paused:           paused,
			RevokedKeyIds:    []string{"compromised-rel-key"},
			Platforms: map[string]manifest.PlatformArtifact{
				"win32-x64": {
					TreeSHA256: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
					Installer: manifest.FileArtifact{
						URL:    "releases/0.4.7/Zan-Setup-0.4.7-win32-x64.exe",
						SHA256: shaHex,
						Size:   int64(len(payload)),
					},
					Archive: manifest.FileArtifact{
						URL:    "releases/0.4.7/Zan-Setup-0.4.7-win32-x64.zip",
						SHA256: "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
						Size:   1024,
					},
				},
			},
		}
		rawM, _ := json.Marshal(m)
		sig := ed25519.Sign(rootPriv, append([]byte(manifest.SignatureDomainSep), rawM...))
		rawEnv, _ := json.Marshal(manifest.Envelope{
			SchemaVersion: 1,
			Signed:        base64.StdEncoding.EncodeToString(rawM),
			Sigs:          []manifest.Signature{{KeyID: "test-root-1", Sig: base64.StdEncoding.EncodeToString(sig)}},
		})
		return rawEnv
	}

	userDir := t.TempDir()
	candPath := filepath.Join(userDir, "Zan-Setup-0.4.7-win32-x64.exe")
	_ = os.WriteFile(candPath, payload, 0o600)

	// Case 1: Paused manifest still persists root revocation without advancing version.
	pausedEnvPath := filepath.Join(userDir, "paused.json")
	_ = os.WriteFile(pausedEnvPath, makeRootRevokedEnv(true), 0o600)
	wmPaused := filepath.Join(t.TempDir(), "watermark.json")
	code, err := RunMachineApply(MachineApplyConfig{
		InstallRoot: root, WatermarkPath: wmPaused, EnvelopePath: pausedEnvPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
		ExecSetup:        func(string, []string) (int, error) { t.Fatal("paused must not run setup"); return 0, nil },
	})
	if code == 0 || err == nil {
		t.Fatalf("paused manifest should fail: code=%d err=%v", code, err)
	}
	wm, loadErr := loadMachineWatermark(wmPaused, plainReadWM)
	if loadErr != nil || wm.HighWaterVersion != "" || !slices.Equal(wm.RevokedKeyIds, []string{"compromised-rel-key"}) {
		t.Fatalf("paused revocation not persisted cleanly: wm=%+v err=%v", wm, loadErr)
	}

	// Case 2: Non-zero Setup exit still persists root revocation without advancing version.
	activeEnvPath := filepath.Join(userDir, "active.json")
	_ = os.WriteFile(activeEnvPath, makeRootRevokedEnv(false), 0o600)
	wmFail := filepath.Join(t.TempDir(), "watermark.json")
	code, err = RunMachineApply(MachineApplyConfig{
		InstallRoot: root, WatermarkPath: wmFail, EnvelopePath: activeEnvPath, CandidateInstallerPath: candPath,
		PinnedKeys: pinned, IsAdmin: func() bool { return true },
		ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
		CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
		ExecSetup:        func(string, []string) (int, error) { return 3, nil },
	})
	if code != 3 || err != nil {
		t.Fatalf("setup failure: code=%d err=%v, want (3, nil)", code, err)
	}
	wm, loadErr = loadMachineWatermark(wmFail, plainReadWM)
	if loadErr != nil || wm.HighWaterVersion != "" || !slices.Equal(wm.RevokedKeyIds, []string{"compromised-rel-key"}) {
		t.Fatalf("setup-fail revocation not persisted cleanly: wm=%+v err=%v", wm, loadErr)
	}
}
