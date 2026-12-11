package client

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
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
