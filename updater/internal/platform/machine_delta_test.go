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
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

type fakeMachineDeltaHost struct {
	inspectErr  map[string]int
	lockedPaths map[string]bool
	grantErr    error
	metaErr     error
	grantedDir  string
	metaUpdates []string
}

func newFakeMachineDeltaHost() *fakeMachineDeltaHost {
	return &fakeMachineDeltaHost{
		inspectErr:  map[string]int{},
		lockedPaths: map[string]bool{},
	}
}

func (h *fakeMachineDeltaHost) inspect(path string, _ bool) (bool, error) {
	_, err := os.Lstat(path)
	exists := err == nil
	if code, ok := h.inspectErr[filepath.Clean(path)]; ok {
		return exists, machineFailf(code, "fake inspect failure on %s", path)
	}
	return exists, nil
}

func (h *fakeMachineDeltaHost) locked(path string) bool {
	return h.lockedPaths[filepath.Clean(path)]
}

func (h *fakeMachineDeltaHost) grantAppContainer(dir string) error {
	h.grantedDir = dir
	return h.grantErr
}

func (h *fakeMachineDeltaHost) updateUninstallMeta(installRoot, version string, _ uint32) error {
	if h.metaErr != nil {
		return h.metaErr
	}
	h.metaUpdates = append(h.metaUpdates, installRoot+"|"+version)
	return nil
}

type machineDeltaFixture struct {
	t           *testing.T
	root        string
	envPath     string
	deltaPath   string
	wmPath      string
	pinned      []keys.PinnedKey
	stats       *delta.BuildStats
	instSHA     string
	host        *fakeMachineDeltaHost
	uninstBytes string
}

func populateMachineTree(t *testing.T, dir, ver, extra string) {
	t.Helper()
	files := map[string]string{
		"chrome.exe":        "chrome " + ver + " " + strings.Repeat("C", 4096),
		"chrome.dll":        "dll " + ver + " " + strings.Repeat("D", 4096),
		"ZanLauncher.exe":   "launcher " + ver,
		"zan-updater.exe":   "updater " + ver,
		"zan.ico":           "ico " + ver,
		"zan-version.json":  `{"version":"` + ver + `","engineVersion":"160.0.8195.19","platform":"win32-x64"}`,
		"locales/en-US.pak": strings.Repeat("shared-locale-data-", 1000) + extra,
	}
	for rel, body := range files {
		p := filepath.Join(dir, filepath.FromSlash(rel))
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(p, []byte(body), 0o644); err != nil {
			t.Fatal(err)
		}
	}
}

func newMachineDeltaFixture(t *testing.T) *machineDeltaFixture {
	t.Helper()
	parent := t.TempDir()
	root := filepath.Join(parent, "Zan")
	appDir := filepath.Join(root, MachineAppDirName)
	if err := os.MkdirAll(appDir, 0o755); err != nil {
		t.Fatal(err)
	}
	populateMachineTree(t, appDir, "0.4.6", "v6")
	uninstBytes := "signed-machine-uninstaller-0.4.6"
	for name, body := range map[string]string{
		"ZanLauncher.exe": "launcher 0.4.6",
		"zan-updater.exe": "updater 0.4.6",
		"zan.ico":         "ico 0.4.6",
		"Uninstall.exe":   uninstBytes,
		".zan-installed":  "zan=0.4.6\r\n" + MachineLayoutMarkerLine + "\r\n",
	} {
		if err := os.WriteFile(filepath.Join(root, name), []byte(body), 0o644); err != nil {
			t.Fatal(err)
		}
	}

	targetTree := t.TempDir()
	populateMachineTree(t, targetTree, "0.4.7", "v7")

	stage := t.TempDir()
	deltaPath := filepath.Join(stage, "Zan-Delta-0.4.7-from-0.4.6-win32-x64.zdelta")
	stats, err := delta.BuildDelta(appDir, targetTree, "win32-x64", "0.4.6", "0.4.7", deltaPath)
	if err != nil {
		t.Fatalf("BuildDelta: %v", err)
	}

	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	instSum := sha256.Sum256([]byte("official-setup-0.4.7"))
	instSHA := hex.EncodeToString(instSum[:])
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
		Platforms: map[string]manifest.PlatformArtifact{
			"win32-x64": {
				TreeSHA256: stats.ToTreeSHA,
				Installer: manifest.FileArtifact{
					URL:    "releases/0.4.7/Zan-Setup-0.4.7-win32-x64.exe",
					SHA256: instSHA,
					Size:   stats.DeltaSize * 4,
				},
				Archive: manifest.FileArtifact{
					URL:    "releases/0.4.7/Zan-0.4.7-win32-x64.zip",
					SHA256: strings.Repeat("b", 64),
					Size:   stats.DeltaSize * 4,
				},
				Deltas: []manifest.DeltaArtifact{{
					FromVersion:    "0.4.6",
					FromTreeSHA256: stats.FromTreeSHA,
					URL:            "releases/0.4.7/deltas/win32-x64-from-0.4.6.zdelta",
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
	envPath := filepath.Join(stage, "Zan-Delta-0.4.7-latest.json")
	if err := os.WriteFile(envPath, rawEnv, 0o600); err != nil {
		t.Fatal(err)
	}

	return &machineDeltaFixture{
		t:           t,
		root:        root,
		envPath:     envPath,
		deltaPath:   deltaPath,
		wmPath:      filepath.Join(t.TempDir(), "watermark.json"),
		pinned:      []keys.PinnedKey{{ID: "test-rel-1", Role: keys.RoleRelease, PublicKey: pub}},
		stats:       stats,
		instSHA:     instSHA,
		host:        newFakeMachineDeltaHost(),
		uninstBytes: uninstBytes,
	}
}

func (f *machineDeltaFixture) read(rel string) string {
	f.t.Helper()
	b, err := os.ReadFile(filepath.Join(f.root, filepath.FromSlash(rel)))
	if err != nil {
		f.t.Fatalf("read %s: %v", rel, err)
	}
	return string(b)
}

func TestRunMachineApplyDeltaHappyPathAndReplayRefusal(t *testing.T) {
	f := newMachineDeltaFixture(t)
	progData := t.TempDir()
	var createdPrivDir string
	lockHeld := false
	applySawLock, wmSawLock := false, false

	cfg := MachineApplyConfig{
		InstallRoot:        f.root,
		WatermarkPath:      f.wmPath,
		EnvelopePath:       f.envPath,
		CandidateDeltaPath: f.deltaPath,
		PinnedKeys:         f.pinned,
		IsAdmin:            func() bool { return true },
		ReadWatermarkFile:  plainReadWM,
		WriteWatermarkFile: func(p string, data []byte) error {
			wmSawLock = lockHeld
			return plainWriteWM(p, data)
		},
		TryInstallLock: func() (func(), bool, error) {
			lockHeld = true
			return func() { lockHeld = false }, true, nil
		},
		CreatePrivateDir: func() (string, error) {
			d, err := os.MkdirTemp(progData, "priv-*")
			createdPrivDir = d
			return d, err
		},
		ApplyMachineDelta: func(req MachineDeltaRequest) error {
			applySawLock = lockHeld
			if req.DeltaPath == f.deltaPath || filepath.Dir(req.DeltaPath) != createdPrivDir {
				t.Errorf("delta not copied into private dir: got %q privDir %q", req.DeltaPath, createdPrivDir)
			}
			if req.TempBaseDir != createdPrivDir {
				t.Errorf("TempBaseDir = %q, want %q", req.TempBaseDir, createdPrivDir)
			}
			if req.StagingSHA256 != f.instSHA {
				t.Errorf("StagingSHA256 = %q, want official installer sha %q", req.StagingSHA256, f.instSHA)
			}
			return newMachineDeltaActivator(req.InstallRoot, f.host).apply(req)
		},
	}

	code, err := RunMachineApply(cfg)
	if code != 0 || err != nil {
		t.Fatalf("RunMachineApply delta failed: code=%d err=%v", code, err)
	}
	if !applySawLock || !wmSawLock {
		t.Fatalf("apply and watermark must share installer lock: applySawLock=%v wmSawLock=%v", applySawLock, wmSawLock)
	}
	if _, err := os.Stat(createdPrivDir); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("private dir %q was not cleaned up: %v", createdPrivDir, err)
	}
	gotTreeSHA, err := tree.HashDirForPlatform(filepath.Join(f.root, MachineAppDirName), "win32-x64")
	if err != nil || gotTreeSHA != f.stats.ToTreeSHA {
		t.Fatalf("upgraded tree hash = %s, want %s (err=%v)", gotTreeSHA, f.stats.ToTreeSHA, err)
	}
	if got := f.read("ZanLauncher.exe"); got != "launcher 0.4.7" {
		t.Fatalf("root ZanLauncher.exe = %q", got)
	}
	if got := f.read("zan-updater.exe"); got != "updater 0.4.7" {
		t.Fatalf("root zan-updater.exe = %q", got)
	}
	if got := f.read("zan.ico"); got != "ico 0.4.7" {
		t.Fatalf("root zan.ico = %q", got)
	}
	if got := f.read("Uninstall.exe"); got != f.uninstBytes {
		t.Fatalf("Uninstall.exe was modified: got %q want %q", got, f.uninstBytes)
	}
	if got := f.read(".zan-installed"); got != "zan=0.4.7\r\n"+MachineLayoutMarkerLine+"\r\n" {
		t.Fatalf(".zan-installed = %q", got)
	}
	for _, leftover := range []string{"Application.staging", "Application.old", ".zan-staging", "ZanLauncher.exe.old", "zan-updater.exe.old"} {
		if _, err := os.Lstat(filepath.Join(f.root, leftover)); !errors.Is(err, os.ErrNotExist) {
			t.Fatalf("leftover %s after delta apply", leftover)
		}
	}
	if len(f.host.metaUpdates) != 1 || f.host.metaUpdates[0] != f.root+"|0.4.7" {
		t.Fatalf("metaUpdates = %v", f.host.metaUpdates)
	}
	var wm MachineWatermark
	if err := state.ReadJSON(f.wmPath, &wm); err != nil || wm.HighWaterVersion != "0.4.7" {
		t.Fatalf("watermark = %+v err=%v", wm, err)
	}

	// Replay of already-recorded 0.4.7 must be refused with MachineConflictExitCode.
	code, err = RunMachineApply(cfg)
	if code != MachineConflictExitCode || !errors.Is(err, ErrMachineInstallConflict) {
		t.Fatalf("replay: code=%d err=%v, want %d/ErrMachineInstallConflict", code, err, MachineConflictExitCode)
	}
}

func TestRunMachineApplyDeltaGuardsAndRollback(t *testing.T) {
	t.Run("tampered delta rejected before apply", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		badDelta := filepath.Join(t.TempDir(), "tampered.zdelta")
		if err := os.WriteFile(badDelta, []byte("not-a-signed-delta"), 0o600); err != nil {
			t.Fatal(err)
		}
		applied := false
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: badDelta,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir:  func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(MachineDeltaRequest) error { applied = true; return nil },
		})
		if code == 0 || !errors.Is(err, ErrInvalidCandidate) || applied {
			t.Fatalf("tampered delta: code=%d err=%v applied=%v", code, err, applied)
		}
	})

	t.Run("both installer and delta candidates rejected", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, EnvelopePath: f.envPath,
			CandidateInstallerPath: f.deltaPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
		})
		if code == 0 || !errors.Is(err, ErrInvalidCandidate) {
			t.Fatalf("both candidates: code=%d err=%v", code, err)
		}
	})

	t.Run("browser running returns exit code 3 without touching root or watermark", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		f.host.lockedPaths[filepath.Join(f.root, MachineAppDirName, "chrome.dll")] = true
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(req MachineDeltaRequest) error {
				return newMachineDeltaActivator(req.InstallRoot, f.host).apply(req)
			},
		})
		if code != MachineBrowserRunningExitCode || err == nil {
			t.Fatalf("browser running: code=%d err=%v, want %d", code, err, MachineBrowserRunningExitCode)
		}
		if got := f.read(".zan-installed"); !strings.Contains(got, "zan=0.4.6") {
			t.Fatalf("root modified when browser locked: %q", got)
		}
		if _, statErr := os.Stat(f.wmPath); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("watermark written when browser locked")
		}
	})

	t.Run("base tree mismatch refuses without modifying root", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		if err := os.WriteFile(filepath.Join(f.root, MachineAppDirName, "chrome.dll"), []byte("corrupted"), 0o644); err != nil {
			t.Fatal(err)
		}
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(req MachineDeltaRequest) error {
				return newMachineDeltaActivator(req.InstallRoot, f.host).apply(req)
			},
		})
		if code != MachineStageFailedExitCode || err == nil {
			t.Fatalf("base mismatch: code=%d err=%v, want %d", code, err, MachineStageFailedExitCode)
		}
		if _, statErr := os.Lstat(filepath.Join(f.root, MachineStagingMarkerFile)); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf(".zan-staging left behind after base mismatch")
		}
	})

	t.Run("unsafe ACL refuses with exit code 13", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		f.host.inspectErr[filepath.Join(f.root, MachineAppDirName)] = MachineUnsafeACLExitCode
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(req MachineDeltaRequest) error {
				return newMachineDeltaActivator(req.InstallRoot, f.host).apply(req)
			},
		})
		if code != MachineUnsafeACLExitCode || err == nil {
			t.Fatalf("unsafe ACL: code=%d err=%v, want %d", code, err, MachineUnsafeACLExitCode)
		}
	})

	t.Run("activation failure rolls back tree and root binaries to 0.4.6", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		f.host.metaErr = errors.New("injected HKLM write failure")
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir: func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(req MachineDeltaRequest) error {
				return newMachineDeltaActivator(req.InstallRoot, f.host).apply(req)
			},
		})
		if code != MachineStageFailedExitCode || err == nil {
			t.Fatalf("meta failure: code=%d err=%v, want %d", code, err, MachineStageFailedExitCode)
		}
		if st := ReadMachineInstallState(f.root); !st.Complete("0.4.6") {
			t.Fatalf("rollback left incomplete state: %+v", st)
		}
		if got := f.read("ZanLauncher.exe"); got != "launcher 0.4.6" {
			t.Fatalf("ZanLauncher.exe after rollback = %q", got)
		}
		if got := f.read("zan-updater.exe"); got != "updater 0.4.6" {
			t.Fatalf("zan-updater.exe after rollback = %q", got)
		}
		if got := f.read("Uninstall.exe"); got != f.uninstBytes {
			t.Fatalf("Uninstall.exe after rollback = %q", got)
		}
		if _, statErr := os.Stat(f.wmPath); !errors.Is(statErr, os.ErrNotExist) {
			t.Fatalf("watermark written after rollback")
		}
	})

	t.Run("missing Uninstall.exe refuses delta without modifying root", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		if err := os.Remove(filepath.Join(f.root, "Uninstall.exe")); err != nil {
			t.Fatal(err)
		}
		applied := false
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir:  func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(MachineDeltaRequest) error { applied = true; return nil },
		})
		if code == 0 || err == nil || applied {
			t.Fatalf("incomplete root: code=%d err=%v applied=%v", code, err, applied)
		}
	})

	t.Run("receipt records watermark without applying delta", func(t *testing.T) {
		f := newMachineDeltaFixture(t)
		fakeSetupCommits(t, f.root, "0.4.7")
		applied := false
		code, err := RunMachineApply(MachineApplyConfig{
			InstallRoot: f.root, WatermarkPath: f.wmPath, EnvelopePath: f.envPath, CandidateDeltaPath: f.deltaPath,
			PinnedKeys: f.pinned, IsAdmin: func() bool { return true },
			ReadWatermarkFile: plainReadWM, WriteWatermarkFile: plainWriteWM,
			CreatePrivateDir:  func() (string, error) { return t.TempDir(), nil },
			ApplyMachineDelta: func(MachineDeltaRequest) error { applied = true; return nil },
		})
		if code != 0 || err != nil || applied {
			t.Fatalf("receipt: code=%d err=%v applied=%v", code, err, applied)
		}
		var wm MachineWatermark
		if err := state.ReadJSON(f.wmPath, &wm); err != nil || wm.HighWaterVersion != "0.4.7" {
			t.Fatalf("receipt watermark = %+v err=%v", wm, err)
		}
	})
}
