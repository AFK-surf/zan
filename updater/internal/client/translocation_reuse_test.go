package client

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"slices"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func TestStageLayerB_InstallPathBindingAndRunningBundlePersistence(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	pinned := []keys.PinnedKey{{ID: "rel-1", Role: keys.RoleRelease, PublicKey: pub}}
	now := time.Date(2026, 12, 16, 12, 0, 0, 0, time.UTC)

	td := t.TempDir()
	appA := filepath.Join(td, "AppsA", "Zan.app")
	appB := filepath.Join(td, "AppsB", "Zan.app")
	newSrc := filepath.Join(td, "new-app")
	for _, d := range []string{appA, appB, newSrc} {
		if err := os.MkdirAll(filepath.Join(d, "Contents", "Resources"), 0o755); err != nil {
			t.Fatal(err)
		}
	}
	_ = os.WriteFile(filepath.Join(appA, "Contents", "Resources", "ver.txt"), []byte("0.5.2"), 0o644)
	_ = os.WriteFile(filepath.Join(appB, "Contents", "Resources", "ver.txt"), []byte("0.5.2"), 0o644)
	_ = os.WriteFile(filepath.Join(newSrc, "Contents", "Resources", "ver.txt"), []byte("0.5.3"), 0o644)

	newTreeSHA, err := tree.HashDirForPlatform(newSrc, "darwin-arm64")
	if err != nil {
		t.Fatal(err)
	}
	tarPath := filepath.Join(td, "Zan-0.5.3-darwin-arm64.tar.gz")
	tarSHA, tarSize := makeTarGz(t, newSrc, "Zan.app", tarPath)
	tarBytes, err := os.ReadFile(tarPath)
	if err != nil {
		t.Fatal(err)
	}

	m := &manifest.Manifest{
		SchemaVersion:    1,
		Channel:          "stable",
		Version:          "0.5.3",
		EngineVersion:    "160.0.0.0",
		MinBinaryVersion: "0.5.3",
		PublishedAt:      now.Format(time.RFC3339),
		ExpiresAt:        now.Add(24 * time.Hour).Format(time.RFC3339),
		RolloutPercent:   100,
		Platforms: map[string]manifest.PlatformArtifact{
			"darwin-arm64": {
				TreeSHA256: newTreeSHA,
				Installer: manifest.FileArtifact{
					URL:    "releases/0.5.3/Zan-0.5.3-darwin-arm64.dmg",
					SHA256: tarSHA,
					Size:   tarSize,
				},
				Archive: manifest.FileArtifact{
					URL:    "releases/0.5.3/Zan-0.5.3-darwin-arm64.tar.gz",
					SHA256: tarSHA,
					Size:   tarSize,
				},
			},
		},
	}
	_, envRaw, err := manifest.BuildEnvelope(m, map[string]ed25519.PrivateKey{"rel-1": priv})
	if err != nil {
		t.Fatal(err)
	}

	downloads := 0
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/latest.json":
			_, _ = w.Write(envRaw)
		case "/releases/0.5.3/Zan-0.5.3-darwin-arm64.tar.gz":
			downloads++
			_, _ = w.Write(tarBytes)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()

	paths := state.NewPaths(filepath.Join(td, "SharedUserData"))
	transUUID1 := filepath.Join(td, "AppTranslocation", "UUID-1", "d", "Zan.app")
	transUUID2 := filepath.Join(td, "AppTranslocation", "UUID-2", "d", "Zan.app")

	makeCfg := func(installRoot, runningDir string) Config {
		return Config{
			Paths:                 paths,
			Bundle:                state.BundleVersion{Version: "0.5.2", EngineVersion: "160.0.0.0", Platform: "darwin-arm64"},
			BundleDir:             installRoot,
			InstallRoot:           installRoot,
			RunningBundleDir:      runningDir,
			BaseURLs:              []string{srv.URL},
			PinnedKeys:            pinned,
			AllowInsecureTestHTTP: true,
			Now:                   func() time.Time { return now },
		}
	}

	// 1. Stage for App A running under UUID-1.
	resA1, err := CheckAndStage(context.Background(), makeCfg(appA, transUUID1))
	if err != nil {
		t.Fatalf("CheckAndStage appA UUID-1 failed: %v", err)
	}
	if downloads != 1 || resA1.Pending == nil || resA1.Pending.InstallPath != appA || resA1.Pending.RunningBundlePath != transUUID1 {
		t.Fatalf("unexpected initial stage result: downloads=%d pending=%+v", downloads, resA1.Pending)
	}

	// 2. Same App A under rotated UUID-2 reuses staged bundle (no redownload), persists UUID-2,
	//    and keeps prior UUID-1 in ExtraRunningPaths so the exit watcher still covers exiting UUID-1 helpers.
	resA2, err := CheckAndStage(context.Background(), makeCfg(appA, transUUID2))
	if err != nil {
		t.Fatalf("CheckAndStage appA UUID-2 failed: %v", err)
	}
	if downloads != 1 {
		t.Fatalf("expected staged reuse without redownload for same InstallRoot, got downloads=%d", downloads)
	}
	if resA2.Pending == nil || resA2.Pending.RunningBundlePath != transUUID2 {
		t.Fatalf("expected updated RunningBundlePath=%q, got %+v", transUUID2, resA2.Pending)
	}
	if !slices.Equal(resA2.Pending.ExtraRunningPaths, []string{transUUID1}) {
		t.Fatalf("expected ExtraRunningPaths to retain previous UUID-1 [%q], got %v", transUUID1, resA2.Pending.ExtraRunningPaths)
	}
	var persisted state.PendingAppUpdate
	if err := state.ReadJSON(paths.PendingFile, &persisted); err != nil || persisted.RunningBundlePath != transUUID2 {
		t.Fatalf("expected persisted RunningBundlePath=%q, got %+v err=%v", transUUID2, persisted, err)
	}

	// 3. Persistence error when updating RunningBundlePath must be returned, not swallowed.
	//    Keep StateFile & StatusFile in a separate writable dir so CheckAndStage passes state.json
	//    persistence and specifically hits WriteJSONAtomic(PendingFile) inside stageLayerB reuse.
	if runtime.GOOS != "windows" && os.Geteuid() != 0 {
		roPendingDir := filepath.Join(td, "ro-pending-dir")
		if err := os.MkdirAll(roPendingDir, 0o700); err != nil {
			t.Fatal(err)
		}
		roPendingFile := filepath.Join(roPendingDir, "pending.json")
		if err := state.WriteJSONAtomic(roPendingFile, persisted); err != nil {
			t.Fatal(err)
		}
		writableStateDir := filepath.Join(td, "writable-state-dir")
		roPaths := paths
		roPaths.StateFile = filepath.Join(writableStateDir, "state.json")
		roPaths.StatusFile = filepath.Join(writableStateDir, "status.json")
		roPaths.PendingFile = roPendingFile

		if err := os.Chmod(roPendingDir, 0o500); err != nil {
			t.Fatal(err)
		}
		roCfg := makeCfg(appA, transUUID1)
		roCfg.Paths = roPaths
		_, roErr := CheckAndStage(context.Background(), roCfg)
		_ = os.Chmod(roPendingDir, 0o700)
		if roErr == nil {
			t.Fatal("expected error when pending.json RunningBundlePath update cannot be persisted")
		}
		if _, stErr := os.Stat(roPaths.StateFile); stErr != nil {
			t.Fatalf("expected state.json to have been written before failing on PendingFile: %v", stErr)
		}
		var unchanged state.PendingAppUpdate
		if err := state.ReadJSON(roPendingFile, &unchanged); err != nil || unchanged.RunningBundlePath != transUUID2 {
			t.Fatalf("expected on-disk pending.json to retain old RunningBundlePath=%q, got %+v err=%v", transUUID2, unchanged, err)
		}
	}

	// 4. Different App B sharing the same UserData must NOT reuse App A's pending.json;
	//    it stages and rebinds pending.json to App B.
	resB, err := CheckAndStage(context.Background(), makeCfg(appB, appB))
	if err != nil {
		t.Fatalf("CheckAndStage appB failed: %v", err)
	}
	if downloads != 2 {
		t.Fatalf("expected appB not to reuse appA's pending.json (want downloads=2), got %d", downloads)
	}
	if resB.Pending == nil || resB.Pending.InstallPath != appB || resB.Pending.RunningBundlePath != "" {
		t.Fatalf("expected pending.json bound to appB without translocated path, got %+v", resB.Pending)
	}
}
