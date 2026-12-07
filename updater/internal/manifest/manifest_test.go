package manifest

import (
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"encoding/json"
	"errors"
	"strings"
	"testing"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
)

func genKeypair(t *testing.T, id string, role keys.Role) (keys.PinnedKey, ed25519.PrivateKey) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	return keys.PinnedKey{ID: id, Role: role, PublicKey: pub}, priv
}

func sampleManifest(ver string, pubAt, expAt time.Time) *Manifest {
	sha := strings.Repeat("a", 64)
	return &Manifest{
		SchemaVersion:    SchemaVersion,
		Channel:          ChannelStable,
		Version:          ver,
		EngineVersion:    "0.3.0-m159.0.8154.59",
		MinBinaryVersion: "0.3.0",
		PublishedAt:      pubAt.UTC().Format(time.RFC3339),
		ExpiresAt:        expAt.UTC().Format(time.RFC3339),
		RolloutPercent:   100,
		Shell: &ShellArtifact{
			URL:           "releases/" + ver + "/zan-shell-" + ver + ".tar.gz",
			SHA256:        sha,
			Size:          150000,
			EngineVersion: "0.3.0-m159.0.8154.59",
		},
		Platforms: map[string]PlatformArtifact{
			"darwin-arm64": {
				Installer:  FileArtifact{URL: "releases/" + ver + "/Zan-" + ver + "-darwin-arm64.dmg", SHA256: sha, Size: 200000000},
				Archive:    FileArtifact{URL: "releases/" + ver + "/Zan-" + ver + "-darwin-arm64.tar.gz", SHA256: sha, Size: 190000000},
				TreeSHA256: sha,
			},
		},
	}
}

func TestVerifyEnvelope_TwoTierRevocationAndSecurity(t *testing.T) {
	rootPub, rootPriv := genKeypair(t, "zan-root-1", keys.RoleRoot)
	relPub, relPriv := genKeypair(t, "zan-rel-1", keys.RoleRelease)
	pinned := []keys.PinnedKey{rootPub, relPub}
	now := time.Date(2026, 12, 7, 12, 0, 0, 0, time.UTC)

	// 1. Valid release-key signature passes.
	m1 := sampleManifest("0.3.1", now, now.Add(30*24*time.Hour))
	_, envBytes, err := BuildEnvelope(m1, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if err != nil {
		t.Fatal(err)
	}
	vr, err := VerifyEnvelope(envBytes, pinned, Watermark{}, now.Add(time.Hour))
	if err != nil {
		t.Fatalf("expected valid release manifest, got %v", err)
	}
	if vr.VerifiedKeyID != "zan-rel-1" || vr.VerifiedRole != keys.RoleRelease {
		t.Fatalf("unexpected signer info: %+v", vr)
	}

	// 2. P1-A: Release key attempting to revoke root (or any key) MUST be rejected.
	mEvilRevoke := sampleManifest("0.3.2", now.Add(time.Hour), now.Add(30*24*time.Hour))
	mEvilRevoke.RevokedKeyIds = []string{"zan-root-1"}
	_, evilBytes, err := BuildEnvelope(mEvilRevoke, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := VerifyEnvelope(evilBytes, pinned, Watermark{}, now.Add(2*time.Hour)); !errors.Is(err, ErrRevocationDenied) {
		t.Fatalf("expected ErrRevocationDenied for release-signed revocation, got %v", err)
	}

	// 3. P1-A: Root key revoking compromised release key MUST succeed and persist revocation.
	mRootRevoke := sampleManifest("0.3.2", now.Add(2*time.Hour), now.Add(30*24*time.Hour))
	mRootRevoke.RevokedKeyIds = []string{"zan-rel-1"}
	_, rootBytes, err := BuildEnvelope(mRootRevoke, map[string]ed25519.PrivateKey{"zan-root-1": rootPriv})
	if err != nil {
		t.Fatal(err)
	}
	vr2, err := VerifyEnvelope(rootBytes, pinned, Watermark{}, now.Add(3*time.Hour))
	if err != nil {
		t.Fatalf("expected root revocation to succeed, got %v", err)
	}
	if !vr2.MergedRevoked["zan-rel-1"] {
		t.Fatalf("expected zan-rel-1 to be merged into revoked set")
	}

	// 4. Subsequent manifest signed by revoked release key MUST be rejected.
	mAfterRevoke := sampleManifest("0.3.3", now.Add(4*time.Hour), now.Add(30*24*time.Hour))
	_, afterBytes, err := BuildEnvelope(mAfterRevoke, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if err != nil {
		t.Fatal(err)
	}
	wmRevoked := Watermark{
		HighWaterVersion:     vr2.Manifest.Version,
		HighWaterPublishedAt: vr2.PublishedAt,
		RevokedKeyIds:        vr2.MergedRevoked,
	}
	if _, err := VerifyEnvelope(afterBytes, pinned, wmRevoked, now.Add(5*time.Hour)); !errors.Is(err, ErrUntrustedManifest) {
		t.Fatalf("expected revoked release key to fail verification, got %v", err)
	}
}

func TestVerifyEnvelope_AntiFreezeAndRollback(t *testing.T) {
	relPub, relPriv := genKeypair(t, "zan-rel-1", keys.RoleRelease)
	pinned := []keys.PinnedKey{relPub}
	now := time.Date(2026, 12, 7, 12, 0, 0, 0, time.UTC)

	// Expired manifest rejected with ErrManifestExpired (P0-2).
	mExp := sampleManifest("0.3.1", now.Add(-15*24*time.Hour), now.Add(-time.Minute))
	_, expBytes, err := BuildEnvelope(mExp, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := VerifyEnvelope(expBytes, pinned, Watermark{}, now); !errors.Is(err, ErrManifestExpired) {
		t.Fatalf("expected ErrManifestExpired, got %v", err)
	}

	// Rollback version rejected with ErrRollbackRejected (P0-2).
	wm := Watermark{HighWaterVersion: "0.3.2", HighWaterPublishedAt: now}
	mOldVer := sampleManifest("0.3.1", now.Add(time.Hour), now.Add(30*24*time.Hour))
	_, oldVerBytes, _ := BuildEnvelope(mOldVer, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if _, err := VerifyEnvelope(oldVerBytes, pinned, wm, now.Add(2*time.Hour)); !errors.Is(err, ErrRollbackRejected) {
		t.Fatalf("expected ErrRollbackRejected for older version, got %v", err)
	}

	// Rollback publishedAt rejected with ErrRollbackRejected (P0-2).
	mOldTime := sampleManifest("0.3.2", now.Add(-time.Hour), now.Add(30*24*time.Hour))
	_, oldTimeBytes, _ := BuildEnvelope(mOldTime, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if _, err := VerifyEnvelope(oldTimeBytes, pinned, wm, now.Add(2*time.Hour)); !errors.Is(err, ErrRollbackRejected) {
		t.Fatalf("expected ErrRollbackRejected for older publishedAt, got %v", err)
	}

	// Re-signed same version with newer publishedAt (TTL refresh / kill-switch) is allowed.
	mRefresh := sampleManifest("0.3.2", now.Add(time.Hour), now.Add(30*24*time.Hour))
	_, refreshBytes, _ := BuildEnvelope(mRefresh, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if _, err := VerifyEnvelope(refreshBytes, pinned, wm, now.Add(2*time.Hour)); err != nil {
		t.Fatalf("expected TTL refresh same-version manifest to pass, got %v", err)
	}

	// Signature without domain separation MUST be rejected.
	rawPayload, _ := base64.StdEncoding.DecodeString(func() string {
		env, _, _ := BuildEnvelope(mRefresh, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
		return env.Signed
	}())
	rawSigWithoutDomain := base64.StdEncoding.EncodeToString(ed25519.Sign(relPriv, rawPayload))
	badEnv := `{"schemaVersion":1,"signed":"` + base64.StdEncoding.EncodeToString(rawPayload) + `","sigs":[{"keyId":"zan-rel-1","sig":"` + rawSigWithoutDomain + `"}]}`
	if _, err := VerifyEnvelope([]byte(badEnv), pinned, Watermark{}, now.Add(2*time.Hour)); !errors.Is(err, ErrUntrustedManifest) {
		t.Fatalf("expected missing domain separation to fail, got %v", err)
	}

	// P2: Future publishedAt (> now + 10m) and excessive TTL (> 60d) MUST be rejected.
	mFuture := sampleManifest("0.3.3", now.Add(24*time.Hour), now.Add(10*24*time.Hour))
	_, futBytes, _ := BuildEnvelope(mFuture, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if _, err := VerifyEnvelope(futBytes, pinned, Watermark{}, now); !errors.Is(err, ErrInvalidManifest) {
		t.Fatalf("expected future publishedAt to fail, got %v", err)
	}
	mLongTTL := sampleManifest("0.3.3", now, now.Add(90*24*time.Hour))
	_, longBytes, _ := BuildEnvelope(mLongTTL, map[string]ed25519.PrivateKey{"zan-rel-1": relPriv})
	if _, err := VerifyEnvelope(longBytes, pinned, Watermark{}, now); !errors.Is(err, ErrInvalidManifest) {
		t.Fatalf("expected >60d TTL to fail, got %v", err)
	}

	// Renewal verification: AllowExpired accepts a validly signed expired manifest,
	// but MUST reject a tampered latest.json payload (prevents R2 signing oracle).
	if _, err := VerifyEnvelopeWithOptions(expBytes, pinned, Watermark{}, now, VerifyOptions{AllowExpired: true}); err != nil {
		t.Fatalf("expected AllowExpired on validly signed expired manifest to succeed, got %v", err)
	}
	tamperedManifest := sampleManifest("0.3.1", now.Add(-15*24*time.Hour), now.Add(-time.Minute))
	tamperedManifest.Shell.SHA256 = strings.Repeat("f", 64)
	tamperedRaw, _ := json.Marshal(tamperedManifest)
	var origEnv Envelope
	_ = json.Unmarshal(expBytes, &origEnv)
	origEnv.Signed = base64.StdEncoding.EncodeToString(tamperedRaw)
	tamperedEnvBytes, _ := json.Marshal(origEnv)
	if _, err := VerifyEnvelopeWithOptions(tamperedEnvBytes, pinned, Watermark{}, now, VerifyOptions{AllowExpired: true}); !errors.Is(err, ErrUntrustedManifest) {
		t.Fatalf("expected tampered latest.json to fail renewal verification with ErrUntrustedManifest, got %v", err)
	}
}

func TestValidateRelativeURLAndSemver(t *testing.T) {
	badURLs := []string{
		"https://evil.example/releases/0.3.1/a.dmg",
		"releases/../secret.txt",
		"releases\\0.3.1\\a.exe",
		"/releases/0.3.1/a.dmg",
		"latest.json",
	}
	for _, u := range badURLs {
		if err := ValidateRelativeURL(u); err == nil {
			t.Errorf("expected ValidateRelativeURL(%q) to fail", u)
		}
	}
	if err := ValidateRelativeURL("releases/0.3.1/deltas/darwin-arm64-from-0.3.0.zdelta"); err != nil {
		t.Errorf("valid relative URL failed: %v", err)
	}

	cases := []struct {
		a, b string
		want int
	}{
		{"0.3.1", "0.3.0", 1},
		{"0.3.0", "0.3.0", 0},
		{"0.3.1-rc.1", "0.3.1", -1},
		{"0.3.1-rc.2", "0.3.1-rc.1", 1},
		{"0.10.0", "0.3.9", 1},
	}
	for _, tc := range cases {
		got, err := CompareSemver(tc.a, tc.b)
		if err != nil || got != tc.want {
			t.Errorf("CompareSemver(%q, %q) = (%d, %v), want %d", tc.a, tc.b, got, err, tc.want)
		}
	}
}
