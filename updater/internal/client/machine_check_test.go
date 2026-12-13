package client

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func buildSignedMachineTestEnvelope(t *testing.T, ver string, includeShell bool) ([]byte, []keys.PinnedKey) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now().UTC()
	m := manifest.Manifest{
		SchemaVersion:    1,
		Channel:          "stable",
		Version:          ver,
		EngineVersion:    "160.0.8195.19",
		PublishedAt:      now.Format(time.RFC3339),
		ExpiresAt:        now.Add(7 * 24 * time.Hour).Format(time.RFC3339),
		MinBinaryVersion: "0.4.0",
		RolloutPercent:   100,
		Platforms: map[string]manifest.PlatformArtifact{
			"win32-x64": {
				TreeSHA256: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
				Installer: manifest.FileArtifact{
					URL:    "releases/" + ver + "/Zan-Setup-" + ver + "-win32-x64.exe",
					SHA256: "dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd",
					Size:   2048,
				},
				Archive: manifest.FileArtifact{
					URL:    "releases/" + ver + "/Zan-" + ver + "-win32-x64.zip",
					SHA256: "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
					Size:   1024,
				},
			},
		},
	}
	if includeShell {
		m.Shell = &manifest.ShellArtifact{
			EngineVersion: "160.0.8195.19",
			URL:           "releases/" + ver + "/shell.tar.gz",
			SHA256:        "cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc",
			Size:          512,
		}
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
	pinned := []keys.PinnedKey{{ID: "test-rel-1", Role: keys.RoleRelease, PublicKey: pub}}
	return rawEnv, pinned
}

func TestCheckAndStageMachineInstallReportsPermissionRequiredBeforePendingAndShell(t *testing.T) {
	rawEnv, pinned := buildSignedMachineTestEnvelope(t, "0.4.7", true)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/latest.json" {
			_, _ = w.Write(rawEnv)
			return
		}
		t.Errorf("machine read-only check must not download payloads, got request %s", r.URL.Path)
		w.WriteHeader(http.StatusForbidden)
	}))
	defer srv.Close()

	for _, tc := range []struct {
		name           string
		seedPending    bool
	}{
		{name: "clean_profile", seedPending: false},
		{name: "preexisting_matching_pending", seedPending: true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			root := t.TempDir()
			appDir := filepath.Join(root, platform.MachineAppDirName)
			if err := os.MkdirAll(appDir, 0o755); err != nil {
				t.Fatal(err)
			}
			if err := os.WriteFile(filepath.Join(appDir, "zan-version.json"), []byte(`{"version":"0.4.6","engineVersion":"160.0.8195.19","platform":"win32-x64"}`), 0o644); err != nil {
				t.Fatal(err)
			}
			ud := t.TempDir()
			paths := state.NewPaths(ud)
			if tc.seedPending {
				staged := filepath.Join(ud, "stale-staged")
				if err := os.MkdirAll(staged, 0o755); err != nil {
					t.Fatal(err)
				}
				if err := state.WriteJSONAtomic(paths.PendingFile, state.PendingAppUpdate{
					Version:    "0.4.7",
					TreeSHA256: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
					StagedPath: staged,
					Method:     "full",
				}); err != nil {
					t.Fatal(err)
				}
			}

			res, err := CheckAndStage(context.Background(), Config{
				Paths:                 paths,
				Bundle:                state.BundleVersion{Version: "0.4.6", EngineVersion: "160.0.8195.19", Platform: "win32-x64"},
				BundleDir:             appDir,
				InstallRoot:           root,
				BaseURLs:              []string{srv.URL},
				PinnedKeys:            pinned,
				AllowInsecureTestHTTP: true,
				CheckInstallWritable:  func() error { return platform.ErrMachineInstallUpdate },
			})
			if !errors.Is(err, platform.ErrMachineInstallUpdate) {
				t.Fatalf("err = %v, want ErrMachineInstallUpdate", err)
			}
			if res == nil || res.Status.State != "permission_required" || res.Status.AvailableVersion != "0.4.7" {
				t.Fatalf("unexpected status: %+v", res)
			}
			var persisted state.UpdateStatus
			if err := state.ReadJSON(paths.StatusFile, &persisted); err != nil {
				t.Fatalf("read status.json: %v", err)
			}
			if persisted.State != "permission_required" || persisted.AvailableVersion != "0.4.7" || persisted.Message == "" {
				t.Fatalf("unexpected persisted status.json: %+v", persisted)
			}
			// Verify zero files were written into the machine install root
			entries, err := os.ReadDir(root)
			if err != nil {
				t.Fatal(err)
			}
			if len(entries) != 1 || entries[0].Name() != platform.MachineAppDirName {
				t.Fatalf("machine install root was modified: %v", entries)
			}
		})
	}
}

func TestCheckAndStageMachineInstallerDownloadsVerifiesAndReuses(t *testing.T) {
	installerBytes := []byte("fake-signed-zan-setup-0.4.7-exe-payload")
	sum := sha256.Sum256(installerBytes)
	shaHex := hex.EncodeToString(sum[:])

	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	now := time.Now().UTC()
	signEnv := func(exp time.Time) []byte {
		m := manifest.Manifest{
			SchemaVersion:    1,
			Channel:          "stable",
			Version:          "0.4.7",
			EngineVersion:    "160.0.8195.19",
			PublishedAt:      now.Format(time.RFC3339),
			ExpiresAt:        exp.Format(time.RFC3339),
			MinBinaryVersion: "0.4.0",
			RolloutPercent:   100,
			Platforms: map[string]manifest.PlatformArtifact{
				"win32-x64": {
					TreeSHA256: "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
					Installer: manifest.FileArtifact{
						URL:    "releases/0.4.7/Zan-Setup-0.4.7-win32-x64.exe",
						SHA256: shaHex,
						Size:   int64(len(installerBytes)),
					},
					Archive: manifest.FileArtifact{
						URL:    "releases/0.4.7/Zan-0.4.7-win32-x64.zip",
						SHA256: "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
						Size:   1024,
					},
				},
			},
		}
		rawM, _ := json.Marshal(m)
		sig := ed25519.Sign(priv, append([]byte(manifest.SignatureDomainSep), rawM...))
		out, _ := json.Marshal(manifest.Envelope{
			SchemaVersion: 1,
			Signed:        base64.StdEncoding.EncodeToString(rawM),
			Sigs:          []manifest.Signature{{KeyID: "test-rel-1", Sig: base64.StdEncoding.EncodeToString(sig)}},
		})
		return out
	}
	rawEnv := signEnv(now.Add(7 * 24 * time.Hour))
	rawEnvRenewed := signEnv(now.Add(14 * 24 * time.Hour))
	rawEnvThird := signEnv(now.Add(21 * 24 * time.Hour))
	currentEnv := rawEnv
	pinned := []keys.PinnedKey{{ID: "test-rel-1", Role: keys.RoleRelease, PublicKey: pub}}

	installerDownloads := 0
	serveTampered := false
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/latest.json":
			_, _ = w.Write(currentEnv)
		case "/releases/0.4.7/Zan-Setup-0.4.7-win32-x64.exe":
			installerDownloads++
			if serveTampered {
				_, _ = w.Write([]byte("corrupted-bytes-same-length-mismatch!!"))
				return
			}
			_, _ = w.Write(installerBytes)
		default:
			w.WriteHeader(http.StatusNotFound)
		}
	}))
	defer srv.Close()

	root := t.TempDir()
	appDir := filepath.Join(root, platform.MachineAppDirName)
	_ = os.MkdirAll(appDir, 0o755)
	_ = os.WriteFile(filepath.Join(appDir, "zan-version.json"), []byte(`{"version":"0.4.6","engineVersion":"160.0.8195.19","platform":"win32-x64"}`), 0o644)

	// 1. Tampered installer download MUST fail and leave no pending.json.
	serveTampered = true
	udBad := t.TempDir()
	pathsBad := state.NewPaths(udBad)
	_, err = CheckAndStage(context.Background(), Config{
		Paths: pathsBad, Bundle: state.BundleVersion{Version: "0.4.6", EngineVersion: "160.0.8195.19", Platform: "win32-x64"},
		BundleDir: appDir, InstallRoot: root, BaseURLs: []string{srv.URL}, PinnedKeys: pinned,
		AllowInsecureTestHTTP: true, MachineInstallerMode: true,
	})
	if err == nil {
		t.Fatalf("expected tampered installer download to fail")
	}
	if _, statErr := os.Stat(pathsBad.PendingFile); !errors.Is(statErr, os.ErrNotExist) {
		t.Fatalf("pending.json must not exist after tampered download")
	}

	// 2. Clean download succeeds, writes pending.json + envelope, zero writes to install root.
	serveTampered = false
	installerDownloads = 0
	ud := t.TempDir()
	paths := state.NewPaths(ud)
	cfg := Config{
		Paths: paths, Bundle: state.BundleVersion{Version: "0.4.6", EngineVersion: "160.0.8195.19", Platform: "win32-x64"},
		BundleDir: appDir, InstallRoot: root, BaseURLs: []string{srv.URL}, PinnedKeys: pinned,
		AllowInsecureTestHTTP: true, MachineInstallerMode: true,
	}
	res, err := CheckAndStage(context.Background(), cfg)
	if err != nil {
		t.Fatalf("CheckAndStage machine installer failed: %v", err)
	}
	if res.Status.State != "staged_app" || res.Pending == nil || res.Pending.Method != "installer" || res.Pending.InstallerSHA256 != shaHex {
		t.Fatalf("unexpected result: status=%+v pending=%+v", res.Status, res.Pending)
	}
	if installerDownloads != 1 {
		t.Fatalf("expected 1 download, got %d", installerDownloads)
	}

	// 3. Renewed envelope reuses cached installer without re-downloading AND refreshes StagedDir envelope.
	currentEnv = rawEnvRenewed
	res2, err := CheckAndStage(context.Background(), cfg)
	if err != nil || res2.Status.State != "staged_app" {
		t.Fatalf("second CheckAndStage failed: res=%+v err=%v", res2, err)
	}
	if installerDownloads != 1 {
		t.Fatalf("expected cached reuse (1 download), got %d", installerDownloads)
	}
	gotEnv, readErr := os.ReadFile(res2.Pending.EnvelopePath)
	if readErr != nil || string(gotEnv) != string(rawEnvRenewed) {
		t.Fatalf("expected cached reuse to refresh envelope with renewed bytes, err=%v", readErr)
	}

	// 4. P1-3 regression: tampering pending.json.EnvelopePath to point outside StagedDir MUST NOT
	// overwrite the external file; reuse writes only to deterministic finalEnv and rewrites pending.json.
	outsideFile := filepath.Join(t.TempDir(), "do-not-overwrite.txt")
	const sentinel = "precious-user-data-outside-staging"
	if err := os.WriteFile(outsideFile, []byte(sentinel), 0o600); err != nil {
		t.Fatal(err)
	}
	tamperedPending := *res2.Pending
	tamperedPending.EnvelopePath = outsideFile
	if err := state.WriteJSONAtomic(paths.PendingFile, tamperedPending); err != nil {
		t.Fatal(err)
	}
	currentEnv = rawEnvThird
	res3, err := CheckAndStage(context.Background(), cfg)
	if err != nil || res3.Status.State != "staged_app" {
		t.Fatalf("third CheckAndStage failed: res=%+v err=%v", res3, err)
	}
	if installerDownloads != 1 {
		t.Fatalf("expected cached reuse (1 download), got %d", installerDownloads)
	}
	gotOutside, err := os.ReadFile(outsideFile)
	if err != nil || string(gotOutside) != sentinel {
		t.Fatalf("external file was modified! got=%q err=%v", string(gotOutside), err)
	}
	expectedFinalEnv := filepath.Join(paths.StagedDir, "Zan-Setup-0.4.7-latest.json")
	if res3.Pending.EnvelopePath != expectedFinalEnv {
		t.Fatalf("rebuilt pending.EnvelopePath = %q, want %q", res3.Pending.EnvelopePath, expectedFinalEnv)
	}
	var persistedPending state.PendingAppUpdate
	if err := state.ReadJSON(paths.PendingFile, &persistedPending); err != nil {
		t.Fatalf("read rebuilt pending.json: %v", err)
	}
	if persistedPending.EnvelopePath != expectedFinalEnv {
		t.Fatalf("persisted pending.EnvelopePath = %q, want %q", persistedPending.EnvelopePath, expectedFinalEnv)
	}
	gotFinalEnv, err := os.ReadFile(expectedFinalEnv)
	if err != nil || string(gotFinalEnv) != string(rawEnvThird) {
		t.Fatalf("finalEnv not refreshed with latest envelope: err=%v", err)
	}

	// 5. Zero writes to machine install root.
	entries, _ := os.ReadDir(root)
	if len(entries) != 1 || entries[0].Name() != platform.MachineAppDirName {
		t.Fatalf("machine install root was modified: %v", entries)
	}

	// 6. Installed 0.4.7 is up to date, unless this installer left 0.4.7 half done: then the feed's
	// 0.4.7 is staged again, flagged resume, for machine-apply to finish. A half install that
	// machine-apply would refuse (another installer's, or a tree nobody claims) is never staged.
	same := cfg
	same.Paths = state.NewPaths(t.TempDir())
	same.Bundle.Version = "0.4.7"
	finished := platform.MachineInstallState{Committed: "0.4.7", Tree: "0.4.7", Intact: true}
	same.MachineState = &finished
	if r, err := CheckAndStage(context.Background(), same); err != nil || r.Status.State != "up_to_date" || r.Pending != nil {
		t.Fatalf("finished 0.4.7: res=%+v err=%v", r, err)
	}
	ours := platform.MachineInstallState{Committed: "0.4.7", Tree: "0.4.7", Intact: true, Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaHex}
	same.MachineState = &ours
	if r, err := CheckAndStage(context.Background(), same); err != nil || r.Status.State != "staged_app" || r.Pending == nil || r.Pending.Version != "0.4.7" || !r.Pending.Resume {
		t.Fatalf("our unfinished 0.4.7: res=%+v err=%v", r, err)
	}
	// The browser's About page offers the same version only for this flag (zan_updater_policy.h).
	var onDisk state.PendingAppUpdate
	if err := state.ReadJSON(same.Paths.PendingFile, &onDisk); err != nil || !onDisk.Resume {
		t.Fatalf("pending.json resume = %+v, %v", onDisk, err)
	}
	// Swapped but not committed: the check compares with the committed 0.4.6 and stages 0.4.7 as a
	// newer version, still flagged resume, as About reads the 0.4.7 tree.
	swapped := platform.MachineInstallState{Committed: "0.4.6", Tree: "0.4.7", Intact: true, Staging: true, StagingVersion: "0.4.7", StagingSHA256: shaHex}
	same.MachineState = &swapped
	same.Bundle.Version = "0.4.6"
	same.Paths = state.NewPaths(t.TempDir())
	if r, err := CheckAndStage(context.Background(), same); err != nil || r.Status.State != "staged_app" || r.Pending == nil || !r.Pending.Resume {
		t.Fatalf("swapped, uncommitted 0.4.7: res=%+v err=%v", r, err)
	}
	for name, st := range map[string]platform.MachineInstallState{
		"another installer's 0.4.7": {Committed: "0.4.6", Tree: "0.4.7", Intact: true, Staging: true, StagingVersion: "0.4.7", StagingSHA256: strings.Repeat("b", 64)},
		"a 0.4.7 tree nobody claims": {Committed: "0.4.6", Tree: "0.4.7", Intact: true},
	} {
		st := st
		same.MachineState = &st
		same.Bundle.Version = "0.4.6"
		r, err := CheckAndStage(context.Background(), same)
		if err != nil || r.Status.State != "error" || r.Pending != nil || !strings.Contains(r.Status.Message, "Zan Setup") {
			t.Fatalf("%s: res=%+v err=%v", name, r, err)
		}
		if _, err := os.Stat(same.Paths.PendingFile); !errors.Is(err, os.ErrNotExist) {
			t.Fatalf("%s: the resume offer was kept: %v", name, err)
		}
	}

}

func TestCheckAndStageMachineDeltaReuseAndFallbacks(t *testing.T) {
	baseTree := t.TempDir()
	newTree := t.TempDir()
	writeTree := func(dir, ver, extra string) {
		t.Helper()
		for rel, body := range map[string]string{
			"chrome.exe":       "chrome-" + ver + "-" + strings.Repeat("A", 4096),
			"ZanLauncher.exe":  "launcher-" + ver,
			"zan-updater.exe":  "updater-" + ver,
			"zan-version.json": `{"version":"` + ver + `","engineVersion":"160.0.8195.19","platform":"win32-x64"}`,
			"payload.dat":      strings.Repeat("shared-unchanged-block-", 2000) + extra,
		} {
			p := filepath.Join(dir, filepath.FromSlash(rel))
			if err := os.WriteFile(p, []byte(body), 0o644); err != nil {
				t.Fatal(err)
			}
		}
	}
	writeTree(baseTree, "0.4.6", "v6")
	writeTree(newTree, "0.4.7", "v7")

	deltaPath := filepath.Join(t.TempDir(), "win32-x64-from-0.4.6.zdelta")
	stats, err := delta.BuildDelta(baseTree, newTree, "win32-x64", "0.4.6", "0.4.7", deltaPath)
	if err != nil {
		t.Fatalf("BuildDelta: %v", err)
	}
	deltaBytes, err := os.ReadFile(deltaPath)
	if err != nil {
		t.Fatal(err)
	}
	installerBytes := make([]byte, stats.DeltaSize*4+1024)
	for i := range installerBytes {
		installerBytes[i] = byte(i % 251)
	}
	instSum := sha256.Sum256(installerBytes)
	instSHA := hex.EncodeToString(instSum[:])

	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	pinned := []keys.PinnedKey{{ID: "test-rel-1", Role: keys.RoleRelease, PublicKey: pub}}
	now := time.Now().UTC()

	signManifest := func(exp time.Time, deltaSizeOverride int64) []byte {
		dSize := stats.DeltaSize
		if deltaSizeOverride > 0 {
			dSize = deltaSizeOverride
		}
		m := manifest.Manifest{
			SchemaVersion:    1,
			Channel:          "stable",
			Version:          "0.4.7",
			EngineVersion:    "160.0.8195.19",
			PublishedAt:      now.Format(time.RFC3339),
			ExpiresAt:        exp.Format(time.RFC3339),
			MinBinaryVersion: "0.4.0",
			RolloutPercent:   100,
			Platforms: map[string]manifest.PlatformArtifact{
				"win32-x64": {
					TreeSHA256: stats.ToTreeSHA,
					Installer: manifest.FileArtifact{
						URL:    "releases/0.4.7/Zan-Setup-0.4.7-win32-x64.exe",
						SHA256: instSHA,
						Size:   int64(len(installerBytes)),
					},
					Archive: manifest.FileArtifact{
						URL:    "releases/0.4.7/Zan-0.4.7-win32-x64.zip",
						SHA256: strings.Repeat("b", 64),
						Size:   int64(len(installerBytes)),
					},
					Deltas: []manifest.DeltaArtifact{{
						FromVersion:    "0.4.6",
						FromTreeSHA256: stats.FromTreeSHA,
						URL:            "releases/0.4.7/deltas/win32-x64-from-0.4.6.zdelta",
						SHA256:         stats.DeltaSHA256,
						Size:           dSize,
						Format:         delta.DeltaFormatV1,
					}},
				},
			},
		}
		rawM, _ := json.Marshal(m)
		sig := ed25519.Sign(priv, append([]byte(manifest.SignatureDomainSep), rawM...))
		out, _ := json.Marshal(manifest.Envelope{
			SchemaVersion: 1,
			Signed:        base64.StdEncoding.EncodeToString(rawM),
			Sigs:          []manifest.Signature{{KeyID: "test-rel-1", Sig: base64.StdEncoding.EncodeToString(sig)}},
		})
		return out
	}

	rawEnv1 := signManifest(now.Add(7*24*time.Hour), 0)
	rawEnv2 := signManifest(now.Add(14*24*time.Hour), 0)
	rawEnvOversized := signManifest(now.Add(7*24*time.Hour), int64(len(installerBytes)))
	currentEnv := rawEnv1
	failDeltaDownload := false
	deltaDownloads, instDownloads := 0, 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/latest.json":
			_, _ = w.Write(currentEnv)
		case "/releases/0.4.7/deltas/win32-x64-from-0.4.6.zdelta":
			deltaDownloads++
			if failDeltaDownload {
				w.WriteHeader(http.StatusInternalServerError)
				return
			}
			_, _ = w.Write(deltaBytes)
		case "/releases/0.4.7/Zan-Setup-0.4.7-win32-x64.exe":
			instDownloads++
			_, _ = w.Write(installerBytes)
		default:
			w.WriteHeader(http.StatusNotFound)
		}
	}))
	defer srv.Close()

	makeRoot := func() (string, string) {
		root := t.TempDir()
		appDir := filepath.Join(root, platform.MachineAppDirName)
		if err := os.MkdirAll(appDir, 0o755); err != nil {
			t.Fatal(err)
		}
		writeTree(appDir, "0.4.6", "v6")
		for _, prog := range []string{"ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe"} {
			if err := os.WriteFile(filepath.Join(root, prog), []byte(prog), 0o755); err != nil {
				t.Fatal(err)
			}
		}
		if err := os.WriteFile(filepath.Join(root, ".zan-installed"), []byte("zan=0.4.6\r\n"+platform.MachineLayoutMarkerLine+"\r\n"), 0o644); err != nil {
			t.Fatal(err)
		}
		gotBase, err := tree.HashInstalledDeltaBase(appDir, "win32-x64")
		if err != nil || gotBase != stats.FromTreeSHA {
			t.Fatalf("base hash mismatch: got=%s want=%s err=%v", gotBase, stats.FromTreeSHA, err)
		}
		return root, appDir
	}

	root, appDir := makeRoot()
	ms := platform.ReadMachineInstallState(root)
	ud := t.TempDir()
	paths := state.NewPaths(ud)
	cfg := Config{
		Paths:                 paths,
		Bundle:                state.BundleVersion{Version: "0.4.6", EngineVersion: "160.0.8195.19", Platform: "win32-x64"},
		BundleDir:             appDir,
		InstallRoot:           root,
		BaseURLs:              []string{srv.URL},
		PinnedKeys:            pinned,
		AllowInsecureTestHTTP: true,
		MachineInstallerMode:  true,
		MachineState:          &ms,
	}

	// 1. Happy path downloads only .zdelta, zero installer download, zero root writes.
	res, err := CheckAndStage(context.Background(), cfg)
	if err != nil {
		t.Fatalf("machine delta CheckAndStage failed: %v", err)
	}
	if res.Status.State != "staged_app" || res.Status.Layer != "delta" || res.Status.DownloadedBytes != stats.DeltaSize || res.Status.FullArchiveBytes != int64(len(installerBytes)) {
		t.Fatalf("unexpected delta status: %+v", res.Status)
	}
	if res.Pending == nil || res.Pending.Method != "installer" || res.Pending.DeltaFromVersion != "0.4.6" || res.Pending.InstallerSHA256 != stats.DeltaSHA256 {
		t.Fatalf("unexpected delta pending: %+v", res.Pending)
	}
	if deltaDownloads != 1 || instDownloads != 0 {
		t.Fatalf("downloads = (delta=%d, inst=%d), want (1, 0)", deltaDownloads, instDownloads)
	}

	// 2. Cache reuse with renewed envelope skips re-download and refreshes envelope bytes.
	currentEnv = rawEnv2
	res2, err := CheckAndStage(context.Background(), cfg)
	if err != nil || res2.Pending == nil || res2.Pending.DeltaFromVersion != "0.4.6" {
		t.Fatalf("delta cache reuse failed: res=%+v err=%v", res2, err)
	}
	if deltaDownloads != 1 || instDownloads != 0 {
		t.Fatalf("cache reuse downloads = (delta=%d, inst=%d), want (1, 0)", deltaDownloads, instDownloads)
	}
	if gotEnv, err := os.ReadFile(res2.Pending.EnvelopePath); err != nil || string(gotEnv) != string(rawEnv2) {
		t.Fatalf("cached delta envelope not refreshed: err=%v", err)
	}
	stagedDeltaPath := res2.Pending.StagedPath

	// 3. Base tree tamper triggers automatic fallback to full installer and prunes stale .zdelta.
	if err := os.WriteFile(filepath.Join(appDir, "payload.dat"), []byte("tampered-base"), 0o644); err != nil {
		t.Fatal(err)
	}
	res3, err := CheckAndStage(context.Background(), cfg)
	if err != nil || res3.Pending == nil || res3.Pending.DeltaFromVersion != "" || res3.Pending.InstallerSHA256 != instSHA {
		t.Fatalf("base-mismatch fallback failed: res=%+v err=%v", res3, err)
	}
	if instDownloads != 1 {
		t.Fatalf("expected 1 installer fallback download, got %d", instDownloads)
	}
	if _, err := os.Stat(stagedDeltaPath); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("stale .zdelta was not pruned on fallback: %v", err)
	}
	fbLog, err := os.ReadFile(filepath.Join(paths.UpdatesDir, "last-delta-fallback.log"))
	if err != nil || !strings.Contains(string(fbLog), "base hash mismatch") {
		t.Fatalf("last-delta-fallback.log = %q, err=%v", string(fbLog), err)
	}

	// 4. Delta HTTP failure falls back cleanly to full installer.
	root2, appDir2 := makeRoot()
	ms2 := platform.ReadMachineInstallState(root2)
	currentEnv = rawEnv1
	failDeltaDownload = true
	instDownloads = 0
	cfg2 := cfg
	cfg2.Paths = state.NewPaths(t.TempDir())
	cfg2.InstallRoot, cfg2.BundleDir, cfg2.MachineState = root2, appDir2, &ms2
	res4, err := CheckAndStage(context.Background(), cfg2)
	if err != nil || res4.Pending == nil || res4.Pending.DeltaFromVersion != "" || instDownloads != 1 {
		t.Fatalf("delta-error fallback failed: res=%+v err=%v instDownloads=%d", res4, err, instDownloads)
	}

	// 5. Oversized delta (>=80% of installer) falls back cleanly to full installer.
	failDeltaDownload = false
	currentEnv = rawEnvOversized
	instDownloads = 0
	cfg3 := cfg2
	cfg3.Paths = state.NewPaths(t.TempDir())
	res5, err := CheckAndStage(context.Background(), cfg3)
	if err != nil || res5.Pending == nil || res5.Pending.DeltaFromVersion != "" || instDownloads != 1 {
		t.Fatalf("oversized-delta fallback failed: res=%+v err=%v instDownloads=%d", res5, err, instDownloads)
	}

	// 6. Incomplete machine root (!Intact) skips delta and falls back to full installer.
	currentEnv = rawEnv1
	instDownloads = 0
	incomplete := ms2
	incomplete.Intact = false
	cfg4 := cfg2
	cfg4.Paths = state.NewPaths(t.TempDir())
	cfg4.MachineState = &incomplete
	res6, err := CheckAndStage(context.Background(), cfg4)
	if err != nil || res6.Pending == nil || res6.Pending.DeltaFromVersion != "" || instDownloads != 1 {
		t.Fatalf("incomplete-root fallback failed: res=%+v err=%v instDownloads=%d", res6, err, instDownloads)
	}
}
