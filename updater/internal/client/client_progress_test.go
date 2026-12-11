package client

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
)

type roundTripFunc func(*http.Request) (*http.Response, error)

func (f roundTripFunc) RoundTrip(r *http.Request) (*http.Response, error) { return f(r) }

type firstReadBody struct {
	io.ReadCloser
	once   *sync.Once
	notify chan<- struct{}
}

func (b *firstReadBody) Read(p []byte) (int, error) {
	b.once.Do(func() { close(b.notify) })
	return b.ReadCloser.Read(p)
}

func TestDownloadVerifiedReportsProgressThroughStatus(t *testing.T) {
	half := make([]byte, 256*1024)
	for i := range half {
		half[i] = byte(i)
	}
	body := append(append([]byte{}, half...), half...)
	sum := sha256.Sum256(body)
	total := int64(len(body))

	firstRead := make(chan struct{})
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		_, _ = w.Write(half)
		w.(http.Flusher).Flush()
		// Wait until downloadVerified starts reading the body (after os.CreateTemp
		// and progressWriter initialization) before sleeping past progressInterval.
		select {
		case <-firstRead:
		case <-r.Context().Done():
			return
		}
		timer := time.NewTimer(2 * progressInterval)
		defer timer.Stop()
		select {
		case <-timer.C:
		case <-r.Context().Done():
			return
		}
		_, _ = w.Write(half)
	}))
	defer srv.Close()

	var seen []state.UpdateStatus
	onProgress := downloadStatus(func(st state.UpdateStatus) { seen = append(seen, st) }, "0.4.0", "delta", total)
	httpClient := *srv.Client()
	baseTransport := httpClient.Transport
	if baseTransport == nil {
		baseTransport = http.DefaultTransport
	}
	var signalOnce sync.Once
	httpClient.Transport = roundTripFunc(func(req *http.Request) (*http.Response, error) {
		resp, err := baseTransport.RoundTrip(req)
		if err != nil {
			return nil, err
		}
		resp.Body = &firstReadBody{ReadCloser: resp.Body, once: &signalOnce, notify: firstRead}
		return resp, nil
	})
	path, err := downloadVerified(context.Background(), &httpClient, srv.URL, "releases/0.4.0/x.zdelta", hex.EncodeToString(sum[:]), total, true, onProgress)
	if err != nil {
		t.Fatal(err)
	}
	defer os.Remove(path)

	if len(seen) < 2 {
		t.Fatalf("want the 0-byte status and at least one progress status, got %d", len(seen))
	}
	if seen[0].DownloadedBytes != 0 {
		t.Fatalf("first status must say 0 bytes, got %d", seen[0].DownloadedBytes)
	}
	last := int64(-1)
	for _, st := range seen {
		if st.State != "downloading" || st.AvailableVersion != "0.4.0" || st.Layer != "delta" || st.TotalBytes != total {
			t.Fatalf("unexpected status %+v", st)
		}
		if st.DownloadedBytes < last || st.DownloadedBytes > total {
			t.Fatalf("progress must be monotonic within [0, %d], got %d after %d", total, st.DownloadedBytes, last)
		}
		last = st.DownloadedBytes
	}
	if last <= 0 {
		t.Fatalf("no progress past 0 bytes was reported: %+v", seen)
	}
}

func TestDownloadVerifiedWithoutProgressCallback(t *testing.T) {
	body := []byte("zan")
	sum := sha256.Sum256(body)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { _, _ = w.Write(body) }))
	defer srv.Close()
	path, err := downloadVerified(context.Background(), srv.Client(), srv.URL, "releases/0.4.0/x", hex.EncodeToString(sum[:]), int64(len(body)), true, nil)
	if err != nil {
		t.Fatal(err)
	}
	_ = os.Remove(path)
}

// A check that fails after it said "installing" (here: the extracted tree is not the one the
// manifest promises) must not leave the status file saying an update is still being prepared.
func TestCheckAndStageEndsWithTerminalStatusAfterInstallFailure(t *testing.T) {
	pub, priv, _ := ed25519.GenerateKey(rand.Reader)
	pinned := []keys.PinnedKey{{ID: "rel-1", Role: keys.RoleRelease, PublicKey: pub}}
	now := time.Date(2026, 12, 10, 12, 0, 0, 0, time.UTC)

	oldApp := t.TempDir()
	newApp := t.TempDir()
	for dir, ver := range map[string]string{oldApp: "0.3.7", newApp: "0.4.0"} {
		_ = os.MkdirAll(filepath.Join(dir, "Contents", "MacOS"), 0o755)
		_ = os.WriteFile(filepath.Join(dir, "Contents", "ver"), []byte(ver), 0o644)
	}
	fullTar := filepath.Join(t.TempDir(), "Zan-0.4.0-darwin-arm64.tar.gz")
	fullSHA, fullSize := makeTarGz(t, newApp, "Zan.app", fullTar)
	fullBytes, _ := os.ReadFile(fullTar)

	build := func(platform string) []byte {
		m := &manifest.Manifest{
			SchemaVersion:    1,
			Channel:          manifest.ChannelStable,
			Version:          "0.4.0",
			EngineVersion:    "0.4.0-m160.0.8195.19",
			MinBinaryVersion: "0.4.0",
			PublishedAt:      now.Format(time.RFC3339),
			ExpiresAt:        now.Add(30 * 24 * time.Hour).Format(time.RFC3339),
			RolloutPercent:   100,
			Platforms: map[string]manifest.PlatformArtifact{
				platform: {
					Installer:  manifest.FileArtifact{URL: "releases/0.4.0/Zan-0.4.0.dmg", SHA256: fullSHA, Size: fullSize},
					Archive:    manifest.FileArtifact{URL: "releases/0.4.0/Zan-0.4.0-darwin-arm64.tar.gz", SHA256: fullSHA, Size: fullSize},
					TreeSHA256: strings.Repeat("0", 64), // not the tree the archive holds
				},
			},
		}
		_, env, err := manifest.BuildEnvelope(m, map[string]ed25519.PrivateKey{"rel-1": priv})
		if err != nil {
			t.Fatal(err)
		}
		return env
	}

	for name, platform := range map[string]string{"tree mismatch after extract": "darwin-arm64", "manifest without this platform": "win32-x64"} {
		env := build(platform)
		srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			switch r.URL.Path {
			case "/latest.json":
				_, _ = w.Write(env)
			case "/releases/0.4.0/Zan-0.4.0-darwin-arm64.tar.gz":
				_, _ = w.Write(fullBytes)
			default:
				http.NotFound(w, r)
			}
		}))
		paths := state.NewPaths(t.TempDir())
		_, err := CheckAndStage(context.Background(), Config{
			Paths:                 paths,
			Bundle:                state.BundleVersion{Version: "0.3.7", EngineVersion: "0.3.5-m159.0.8154.59", Platform: "darwin-arm64"},
			BundleDir:             oldApp,
			InstallRoot:           oldApp,
			BaseURLs:              []string{srv.URL},
			PinnedKeys:            pinned,
			AllowInsecureTestHTTP: true,
			Now:                   func() time.Time { return now.Add(time.Minute) },
		})
		srv.Close()
		if err == nil {
			t.Fatalf("%s: want an error", name)
		}
		var st state.UpdateStatus
		if rerr := state.ReadJSON(paths.StatusFile, &st); rerr != nil {
			t.Fatalf("%s: status file: %v", name, rerr)
		}
		if st.State != "error" || !strings.HasPrefix(st.Message, "Update failed: ") {
			t.Fatalf("%s: status must end as an error to try again, got %+v", name, st)
		}
	}
}
