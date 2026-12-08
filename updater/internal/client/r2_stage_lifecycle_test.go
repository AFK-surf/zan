package client

import (
	"context"
	"errors"
	"net/http"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
)

type reviewOfflineTransport func(*http.Request) (*http.Response, error)

func (f reviewOfflineTransport) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }

func TestR2FailedDownloadDoesNotLeaveDanglingOwnership(t *testing.T) {
	root := t.TempDir()
	if err := state.WriteJSONAtomic(filepath.Join(root, installer.MarkerFile), installer.InstallManifest{Format: "zan-manifest-v1", Version: "1.0", AppDir: "app-1.0"}); err != nil {
		t.Fatal(err)
	}
	cfg := Config{Paths: state.NewPaths(t.TempDir()), Bundle: state.BundleVersion{Platform: "win32-x64", Version: "1.0"}, InstallRoot: root, ActivateWindowsApp: func(string, string, string) error { return errors.New("unexpected activation") }}
	requested := false
	client := &http.Client{Transport: reviewOfflineTransport(func(*http.Request) (*http.Response, error) {
		requested = true
		lock, ok, err := state.TryLock(filepath.Join(root, ".install.lock"))
		if err != nil {
			t.Fatal(err)
		}
		if ok {
			time.AfterFunc(200*time.Millisecond, lock.Unlock)
		}
		return nil, errors.New("simulated interrupted transfer")
	})}
	_, err := stageLayerB(context.Background(), client, "https://example.invalid", cfg, &manifest.Manifest{Version: "2.0"}, manifest.PlatformArtifact{Archive: manifest.FileArtifact{URL: "releases/bundle.zip"}}, func(state.UpdateStatus) {}, time.Now())
	if !requested || err == nil {
		t.Fatalf("expected interrupted transfer, requested=%t, err=%v", requested, err)
	}
	time.Sleep(250 * time.Millisecond)
	m, exists, err := installer.ReadMarker(root)
	if err != nil || !exists {
		t.Fatalf("marker missing: %v", err)
	}
	for _, d := range m.OwnedStagingDirs {
		if _, err := os.Stat(filepath.Join(root, d)); errors.Is(err, os.ErrNotExist) {
			t.Fatalf("absent staging directory is still registered: %s", d)
		}
	}
}
