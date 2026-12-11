package client

import (
	"archive/tar"
	"compress/gzip"
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func makeTarGz(t *testing.T, srcDir, topName, outPath string) (string, int64) {
	t.Helper()
	snap, err := tree.ScanDir(srcDir)
	if err != nil {
		t.Fatal(err)
	}
	f, err := os.Create(outPath)
	if err != nil {
		t.Fatal(err)
	}
	h := sha256.New()
	gz := gzip.NewWriter(io.MultiWriter(f, h))
	tw := tar.NewWriter(gz)
	for _, e := range snap.Entries {
		name := topName + "/" + e.Path
		switch e.Type {
		case tree.TypeDir:
			_ = tw.WriteHeader(&tar.Header{Name: name + "/", Mode: 0o755, Typeflag: tar.TypeDir})
		case tree.TypeFile:
			mode := int64(0o644)
			if e.Executable {
				mode = 0o755
			}
			_ = tw.WriteHeader(&tar.Header{Name: name, Mode: mode, Size: e.Size, Typeflag: tar.TypeReg})
			b, _ := os.ReadFile(filepath.Join(srcDir, filepath.FromSlash(e.Path)))
			_, _ = tw.Write(b)
		}
	}
	_ = tw.Close()
	_ = gz.Close()
	st, _ := f.Stat()
	_ = f.Close()
	return hex.EncodeToString(h.Sum(nil)), st.Size()
}

func TestClient_LayerAShellDeltaAndKillSwitch(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	pinned := []keys.PinnedKey{{ID: "rel-1", Role: keys.RoleRelease, PublicKey: pub}}
	now := time.Date(2026, 12, 7, 12, 0, 0, 0, time.UTC)

	shellSrc := t.TempDir()
	_ = os.WriteFile(filepath.Join(shellSrc, "index.html"), []byte("<html>0.3.1</html>"), 0o644)
	shellTar := filepath.Join(t.TempDir(), "zan-shell-0.3.1.tar.gz")
	shellSHA, shellSize, err := tree.PackShellTarGz(shellSrc, shellTar)
	if err != nil {
		t.Fatal(err)
	}
	shellBytes, _ := os.ReadFile(shellTar)

	var currentEnv []byte
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/latest.json":
			_, _ = w.Write(currentEnv)
		case "/releases/0.3.1/zan-shell-0.3.1.tar.gz":
			_, _ = w.Write(shellBytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	// Primary fails (503) to test failover to fallback server.
	failSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
		w.WriteHeader(http.StatusServiceUnavailable)
	}))
	defer failSrv.Close()

	dummySHA := strings.Repeat("b", 64)
	m := &manifest.Manifest{
		SchemaVersion:    1,
		Channel:          manifest.ChannelStable,
		Version:          "0.3.1",
		EngineVersion:    "0.3.0-m159.0.8154.59",
		MinBinaryVersion: "0.3.0",
		PublishedAt:      now.Format(time.RFC3339),
		ExpiresAt:        now.Add(30 * 24 * time.Hour).Format(time.RFC3339),
		RolloutPercent:   100,
		Shell: &manifest.ShellArtifact{
			URL:           "releases/0.3.1/zan-shell-0.3.1.tar.gz",
			SHA256:        shellSHA,
			Size:          shellSize,
			EngineVersion: "0.3.0-m159.0.8154.59",
		},
		Platforms: map[string]manifest.PlatformArtifact{
			"darwin-arm64": {
				Installer:  manifest.FileArtifact{URL: "releases/0.3.1/Zan.dmg", SHA256: dummySHA, Size: 200000000},
				Archive:    manifest.FileArtifact{URL: "releases/0.3.1/Zan.tar.gz", SHA256: dummySHA, Size: 190000000},
				TreeSHA256: dummySHA,
			},
		},
	}
	_, currentEnv, err = manifest.BuildEnvelope(m, map[string]ed25519.PrivateKey{"rel-1": priv})
	if err != nil {
		t.Fatal(err)
	}

	paths := state.NewPaths(t.TempDir())
	_ = os.MkdirAll(paths.ShellRuntimeDir, 0o700)
	cfg := Config{
		Paths:                 paths,
		Bundle:                state.BundleVersion{Version: "0.3.0", EngineVersion: "0.3.0-m159.0.8154.59", Platform: "darwin-arm64"},
		BaseURLs:              []string{failSrv.URL, srv.URL},
		PinnedKeys:            pinned,
		AllowInsecureTestHTTP: true,
		Now:                   func() time.Time { return now.Add(time.Minute) },
	}
	res, err := CheckAndStage(context.Background(), cfg)
	if err != nil {
		t.Fatalf("Layer A CheckAndStage failed: %v", err)
	}
	if res.Status.State != "staged_shell" || res.Status.Layer != "shell" {
		t.Fatalf("unexpected Layer A status: %+v", res.Status)
	}
	if _, err := os.Stat(filepath.Join(paths.ShellRuntimeDir, "update-status.json")); err != nil {
		t.Fatalf("expected update-status.json mirrored into shell-runtime: %v", err)
	}

	// P0-4 remote kill-switch: publish refreshed manifest with shellDenylist: ["0.3.1"].
	m.PublishedAt = now.Add(2 * time.Minute).Format(time.RFC3339)
	m.ShellDenylist = []string{"0.3.1"}
	_, currentEnv, _ = manifest.BuildEnvelope(m, map[string]ed25519.PrivateKey{"rel-1": priv})
	cfg.Now = func() time.Time { return now.Add(3 * time.Minute) }
	// CheckAndStage must evict active.json immediately!
	_, _ = CheckAndStage(context.Background(), cfg)
	if _, err := os.Stat(paths.ShellActiveFile); !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("expected shellDenylist kill-switch to remove active.json, got err=%v", err)
	}
}

func TestClient_LayerBDeltaAndFullFallback(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	pinned := []keys.PinnedKey{{ID: "rel-1", Role: keys.RoleRelease, PublicKey: pub}}
	now := time.Date(2026, 12, 7, 12, 0, 0, 0, time.UTC)

	oldApp := t.TempDir()
	newApp := t.TempDir()
	big := make([]byte, 512*1024)
	_, _ = rand.Read(big)
	_ = os.MkdirAll(filepath.Join(oldApp, "Contents", "MacOS"), 0o755)
	_ = os.MkdirAll(filepath.Join(newApp, "Contents", "MacOS"), 0o755)
	_ = os.WriteFile(filepath.Join(oldApp, "Contents", "MacOS", "Chromium"), big, 0o755)
	_ = os.WriteFile(filepath.Join(newApp, "Contents", "MacOS", "Chromium"), big, 0o755)
	_ = os.WriteFile(filepath.Join(oldApp, "Contents", "ver"), []byte("0.3.0"), 0o644)
	_ = os.WriteFile(filepath.Join(newApp, "Contents", "ver"), []byte("0.3.1"), 0o644)

	deltaFile := filepath.Join(t.TempDir(), "0.3.0-to-0.3.1.zdelta")
	dStats, err := delta.BuildDelta(oldApp, newApp, "darwin-arm64", "0.3.0", "0.3.1", deltaFile)
	if err != nil {
		t.Fatal(err)
	}
	fullTar := filepath.Join(t.TempDir(), "Zan-0.3.1-darwin-arm64.tar.gz")
	fullSHA, fullSize := makeTarGz(t, newApp, "Zan.app", fullTar)

	deltaBytes, _ := os.ReadFile(deltaFile)
	fullBytes, _ := os.ReadFile(fullTar)

	m := &manifest.Manifest{
		SchemaVersion:    1,
		Channel:          manifest.ChannelStable,
		Version:          "0.3.1",
		EngineVersion:    "0.3.1-m159.0.8154.60",
		MinBinaryVersion: "0.3.1",
		PublishedAt:      now.Format(time.RFC3339),
		ExpiresAt:        now.Add(30 * 24 * time.Hour).Format(time.RFC3339),
		RolloutPercent:   100,
		Platforms: map[string]manifest.PlatformArtifact{
			"darwin-arm64": {
				Installer:  manifest.FileArtifact{URL: "releases/0.3.1/Zan-0.3.1.dmg", SHA256: fullSHA, Size: fullSize},
				Archive:    manifest.FileArtifact{URL: "releases/0.3.1/Zan-0.3.1-darwin-arm64.tar.gz", SHA256: fullSHA, Size: fullSize},
				TreeSHA256: dStats.ToTreeSHA,
				Deltas: []manifest.DeltaArtifact{{
					FromVersion:    "0.3.0",
					FromTreeSHA256: dStats.FromTreeSHA,
					URL:            "releases/0.3.1/deltas/darwin-arm64-from-0.3.0.zdelta",
					SHA256:         dStats.DeltaSHA256,
					Size:           dStats.DeltaSize,
					Format:         delta.DeltaFormatV1,
				}},
			},
		},
	}
	_, envBytes, err := manifest.BuildEnvelope(m, map[string]ed25519.PrivateKey{"rel-1": priv})
	if err != nil {
		t.Fatal(err)
	}

	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/latest.json":
			_, _ = w.Write(envBytes)
		case "/releases/0.3.1/deltas/darwin-arm64-from-0.3.0.zdelta":
			if _, _, authenticated := r.BasicAuth(); authenticated {
				w.WriteHeader(http.StatusServiceUnavailable)
				return
			}
			_, _ = w.Write(deltaBytes)
		case "/releases/0.3.1/Zan-0.3.1-darwin-arm64.tar.gz":
			_, _ = w.Write(fullBytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	// Running Chromium on macOS holds a hard link outside the installed bundle.
	// Reproduce that layout after the release artifacts and manifest have been built.
	installedExe := filepath.Join(oldApp, "Contents", "MacOS", "Chromium")
	cloneExe := filepath.Join(t.TempDir(), "Chromium")
	if err := os.Link(installedExe, cloneExe); err != nil {
		t.Fatal(err)
	}
	if runtime.GOOS != "windows" {
		if _, err := tree.HashDirForPlatform(oldApp, "darwin-arm64"); err == nil {
			t.Fatal("release and staging checks must still reject the hard-linked executable")
		}
	}
	// Case 1: The running app still stages the delta.
	paths1 := state.NewPaths(t.TempDir())
	cfg := Config{
		Paths:       paths1,
		Bundle:      state.BundleVersion{Version: "0.3.0", EngineVersion: "0.3.0-m159.0.8154.59", Platform: "darwin-arm64"},
		BundleDir:   oldApp,
		InstallRoot: oldApp,
		BaseURLs:    []string{srv.URL},
		PinnedKeys:  pinned,
		HTTPClient:  srv.Client(),
		Now:         func() time.Time { return now.Add(time.Minute) },
	}
	res1, err := CheckAndStage(context.Background(), cfg)
	if err != nil {
		t.Fatalf("Layer B delta CheckAndStage failed: %v", err)
	}
	if res1.Status.Layer != "delta" || res1.Pending == nil || res1.Pending.DownloadedBytes != dStats.DeltaSize {
		t.Fatalf("expected delta update, got status=%+v pending=%+v", res1.Status, res1.Pending)
	}
	gotHash, _ := tree.HashDir(res1.Pending.StagedPath)
	if gotHash != dStats.ToTreeSHA {
		t.Fatalf("staged delta tree mismatch")
	}

	fallbackLog := func(t *testing.T, testCfg Config) string {
		t.Helper()
		testCfg.Paths = state.NewPaths(t.TempDir())
		res, err := CheckAndStage(context.Background(), testCfg)
		if err != nil || res.Status.Layer != "full" {
			t.Fatalf("expected full fallback: %+v, %v", res, err)
		}
		raw, err := os.ReadFile(filepath.Join(testCfg.Paths.UpdatesDir, "last-delta-fallback.log"))
		if err != nil {
			t.Fatal(err)
		}
		return string(raw)
	}

	t.Run("source scan failure is recorded", func(t *testing.T) {
		missing := cfg
		missing.BundleDir = filepath.Join(t.TempDir(), "missing.app")
		if log := fallbackLog(t, missing); !strings.Contains(log, "scan installed delta base:") {
			t.Fatalf("missing scan diagnostic: %q", log)
		}
	})

	t.Run("delta reconstruction failure is recorded", func(t *testing.T) {
		// Move a required source out of the bundle after the source digest matches.
		saved := filepath.Join(t.TempDir(), "Chromium")
		interrupted := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			if r.URL.Path == "/"+m.Platforms["darwin-arm64"].Deltas[0].URL {
				if err := os.Rename(installedExe, saved); err != nil {
					t.Errorf("move delta source: %v", err)
				}
			}
			srv.Config.Handler.ServeHTTP(w, r)
		}))
		defer interrupted.Close()
		testCfg := cfg
		testCfg.BaseURLs = []string{interrupted.URL}
		testCfg.HTTPClient = interrupted.Client()
		log := fallbackLog(t, testCfg)
		if err := os.Rename(saved, installedExe); err != nil {
			t.Fatal(err)
		}
		if !strings.Contains(log, "apply delta:") {
			t.Fatalf("missing reconstruction diagnostic: %q", log)
		}
	})

	t.Run("private mirror HTTP failure logs only the artifact path and status", func(t *testing.T) {
		mirror, err := url.Parse(srv.URL)
		if err != nil {
			t.Fatal(err)
		}
		mirror.User = url.UserPassword("fixture-user", "fixture-password")
		private := cfg
		private.BaseURLs = []string{mirror.String()}
		log := fallbackLog(t, private)
		want := "download delta: GET " + m.Platforms["darwin-arm64"].Deltas[0].URL + ": HTTP 503"
		if !strings.Contains(log, want) || strings.Contains(log, mirror.Host) ||
			strings.Contains(log, "fixture-user") || strings.Contains(log, "fixture-password") {
			t.Fatal("fallback log must contain the relative delta path and HTTP status without mirror details")
		}
	})

	// Case 2: Modified local app automatically falls back to full archive!
	if err := os.WriteFile(cloneExe, []byte("modified-locally"), 0o755); err != nil {
		t.Fatal(err)
	}
	paths2 := state.NewPaths(t.TempDir())
	res2, err := CheckAndStage(context.Background(), Config{
		Paths:       paths2,
		Bundle:      state.BundleVersion{Version: "0.3.0", EngineVersion: "0.3.0-m159.0.8154.59", Platform: "darwin-arm64"},
		BundleDir:   oldApp,
		InstallRoot: oldApp,
		BaseURLs:    []string{srv.URL},
		PinnedKeys:  pinned,
		HTTPClient:  srv.Client(),
		Now:         func() time.Time { return now.Add(time.Minute) },
	})
	if err != nil {
		t.Fatalf("Layer B full fallback failed: %v", err)
	}
	if res2.Status.Layer != "full" || res2.Pending == nil {
		t.Fatalf("expected full fallback, got status=%+v", res2.Status)
	}
	reason, err := os.ReadFile(filepath.Join(paths2.UpdatesDir, "last-delta-fallback.log"))
	if err != nil || !strings.Contains(string(reason), "installed delta base hash mismatch") {
		t.Fatalf("missing fallback diagnostic: %q, %v", reason, err)
	}
	gotHash2, _ := tree.HashDir(res2.Pending.StagedPath)
	if gotHash2 != dStats.ToTreeSHA {
		t.Fatalf("staged full archive tree mismatch")
	}

	// Case 3: Expired manifest keeps already-staged pending.json intact (P2).
	resExp, err := CheckAndStage(context.Background(), Config{
		Paths:       paths1,
		Bundle:      state.BundleVersion{Version: "0.3.0", EngineVersion: "0.3.0-m159.0.8154.59", Platform: "darwin-arm64"},
		BundleDir:   oldApp,
		InstallRoot: oldApp,
		BaseURLs:    []string{srv.URL},
		PinnedKeys:  pinned,
		HTTPClient:  srv.Client(),
		Now:         func() time.Time { return now.Add(31 * 24 * time.Hour) },
	})
	if !errors.Is(err, manifest.ErrManifestExpired) || resExp.Status.State != "manifest_expired" {
		t.Fatalf("expected manifest_expired, got err=%v status=%+v", err, resExp.Status)
	}
	if _, statErr := os.Stat(paths1.PendingFile); statErr != nil {
		t.Fatalf("expired manifest must not delete already-staged pending.json: %v", statErr)
	}
}
