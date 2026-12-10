package keys

import (
	"crypto/ed25519"
	"encoding/base64"
	"fmt"
)

// Role defines the authority level of a pinned update signing key.
// Only "root" keys (stored offline, never in CI) may authorize key revocations.
type Role string

const (
	RoleRoot    Role = "root"
	RoleRelease Role = "release"
)

// PinnedKey represents a compile-time trusted Ed25519 public key.
type PinnedKey struct {
	ID        string
	Role      Role
	PublicKey ed25519.PublicKey
}

const (
	// PrimaryBaseURL serves releases through Cloudflare Pages Function bound to R2
	// (production edge streaming, Range/ETag, zero r2.dev rate limits).
	PrimaryBaseURL = "https://zan-surf.pages.dev/r"
	// FallbackBaseURL is reserved for an optional secondary R2 mirror (empty until configured).
	FallbackBaseURL = ""

	// MacOSTeamID and MacOSBundleID are enforced during codesign verification before swap.
	MacOSTeamID   = "D9AAN3VJK8"
	MacOSBundleID = "surf.afk.zan"
)

// DefaultBaseURLs returns the ordered pinned release feed endpoints (omitting empty entries).
func DefaultBaseURLs() []string {
	out := make([]string, 0, 2)
	if PrimaryBaseURL != "" {
		out = append(out, PrimaryBaseURL)
	}
	if FallbackBaseURL != "" {
		out = append(out, FallbackBaseURL)
	}
	return out
}

// Production public keys (base64-encoded raw 32-byte Ed25519 public keys).
// Populated during release key provisioning; private keys are never committed.
var pinnedKeySpecs = []struct {
	id   string
	role Role
	b64  string
}{
	// Offline root key: sole authority permitted to sign key revocations (P1-A).
	{id: "zan-root-2026-01", role: RoleRoot, b64: "+WsawuAKGyjyIAi22pHlgaAgkyjwtI9jyKKQ4qOjcFg="},
	// Online CI release key (isolated to GitHub Actions 'release' environment).
	{id: "zan-rel-2026-01", role: RoleRelease, b64: "o6hPDijkm7mSGV66tzlhU9YUBg/4IRhuTTVKQM8Fjlw="},
}

// DefaultKeys decodes and returns all configured compile-time public keys.
func DefaultKeys() ([]PinnedKey, error) {
	out := make([]PinnedKey, 0, len(pinnedKeySpecs))
	for _, spec := range pinnedKeySpecs {
		if spec.b64 == "" {
			continue
		}
		raw, err := base64.StdEncoding.DecodeString(spec.b64)
		if err != nil {
			return nil, fmt.Errorf("decode pinned key %s: %w", spec.id, err)
		}
		if len(raw) != ed25519.PublicKeySize {
			return nil, fmt.Errorf("pinned key %s has invalid length %d", spec.id, len(raw))
		}
		out = append(out, PinnedKey{
			ID:        spec.id,
			Role:      spec.role,
			PublicKey: ed25519.PublicKey(raw),
		})
	}
	return out, nil
}
