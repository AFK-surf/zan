package manifest

import (
	"crypto/ed25519"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
)

const (
	SchemaVersion      = 1
	ChannelStable      = "stable"
	SignatureDomainSep = "zan-update-manifest-v1\n"
)

var (
	ErrInvalidEnvelope   = errors.New("invalid manifest envelope")
	ErrUntrustedManifest = errors.New("manifest signature verification failed")
	ErrRevocationDenied  = errors.New("revocation requires root key signature")
	ErrManifestExpired   = errors.New("manifest has expired")
	ErrRollbackRejected  = errors.New("manifest violates monotonic watermark")
	ErrInvalidManifest   = errors.New("manifest failed schema validation")

	sha256HexRe = regexp.MustCompile(`^[0-9a-f]{64}$`)
	relURLRe    = regexp.MustCompile(`^releases/[A-Za-z0-9._/-]+$`)
)

// Envelope is the single-object atomic latest.json stored on R2.
type Envelope struct {
	SchemaVersion int         `json:"schemaVersion"`
	Signed        string      `json:"signed"` // base64 of raw UTF-8 Manifest JSON bytes
	Sigs          []Signature `json:"sigs"`
}

// Signature attaches a key-identified Ed25519 signature to an Envelope.
type Signature struct {
	KeyID string `json:"keyId"`
	Sig   string `json:"sig"` // base64 raw 64-byte Ed25519 signature
}

// Manifest is the signed release metadata payload.
type Manifest struct {
	SchemaVersion      int                         `json:"schemaVersion"`
	Channel            string                      `json:"channel"`
	Version            string                      `json:"version"`
	EngineVersion      string                      `json:"engineVersion"`
	MinBinaryVersion   string                      `json:"minBinaryVersion"`
	PublishedAt        string                      `json:"publishedAt"`
	ExpiresAt          string                      `json:"expiresAt"`
	Paused             bool                        `json:"paused,omitempty"`
	RolloutPercent     int                         `json:"rolloutPercent"`
	ShellUpdatesPaused bool                        `json:"shellUpdatesPaused,omitempty"`
	ShellDenylist      []string                    `json:"shellDenylist,omitempty"`
	RevokedKeyIds      []string                    `json:"revokedKeyIds,omitempty"`
	Shell              *ShellArtifact              `json:"shell,omitempty"`
	Platforms          map[string]PlatformArtifact `json:"platforms"`
}

// ShellArtifact describes the Layer A (~150 KB) shell-only incremental payload.
type ShellArtifact struct {
	URL           string `json:"url"`
	SHA256        string `json:"sha256"`
	Size          int64  `json:"size"`
	EngineVersion string `json:"engineVersion"`
}

// FileArtifact describes a downloadable file pinned by SHA-256 and byte length.
type FileArtifact struct {
	URL    string `json:"url"`
	SHA256 string `json:"sha256"`
	Size   int64  `json:"size"`
	Label  string `json:"label,omitempty"`
}

// DeltaArtifact describes a Layer B (.zdelta) binary patch from a specific base version.
type DeltaArtifact struct {
	FromVersion    string `json:"fromVersion"`
	FromTreeSHA256 string `json:"fromTreeSha256"`
	URL            string `json:"url"`
	SHA256         string `json:"sha256"`
	Size           int64  `json:"size"`
	Format         string `json:"format"` // "zdelta-v1"
}

// PlatformArtifact describes all update artifacts for one OS/arch target.
type PlatformArtifact struct {
	Installer  FileArtifact    `json:"installer"`
	Archive    FileArtifact    `json:"archive"`
	TreeSHA256 string          `json:"treeSha256"`
	Deltas     []DeltaArtifact `json:"deltas,omitempty"`
}

// Watermark holds the client's persisted anti-rollback and revocation state.
type Watermark struct {
	HighWaterVersion     string
	HighWaterPublishedAt time.Time
	RevokedKeyIds        map[string]bool
}

// VerifyResult contains the verified manifest and updated revocation metadata.
type VerifyResult struct {
	Manifest      *Manifest
	RawBytes      []byte
	PublishedAt   time.Time
	ExpiresAt     time.Time
	VerifiedKeyID string
	VerifiedRole  keys.Role
	MergedRevoked map[string]bool
}

// SignPayload produces the domain-separated Ed25519 signature over rawManifestBytes.
func SignPayload(priv ed25519.PrivateKey, rawManifestBytes []byte) string {
	msg := make([]byte, 0, len(SignatureDomainSep)+len(rawManifestBytes))
	msg = append(msg, SignatureDomainSep...)
	msg = append(msg, rawManifestBytes...)
	sig := ed25519.Sign(priv, msg)
	return base64.StdEncoding.EncodeToString(sig)
}

// BuildEnvelope marshals a Manifest and signs it with one or more key/private-key pairs.
func BuildEnvelope(m *Manifest, signers map[string]ed25519.PrivateKey) (*Envelope, []byte, error) {
	if err := ValidateSchema(m); err != nil {
		return nil, nil, err
	}
	raw, err := json.Marshal(m)
	if err != nil {
		return nil, nil, err
	}
	sigs := make([]Signature, 0, len(signers))
	for keyID, priv := range signers {
		sigs = append(sigs, Signature{
			KeyID: keyID,
			Sig:   SignPayload(priv, raw),
		})
	}
	env := &Envelope{
		SchemaVersion: SchemaVersion,
		Signed:        base64.StdEncoding.EncodeToString(raw),
		Sigs:          sigs,
	}
	out, err := json.MarshalIndent(env, "", "  ")
	if err != nil {
		return nil, nil, err
	}
	return env, append(out, '\n'), nil
}

// VerifyOptions controls optional checks during envelope verification.
type VerifyOptions struct {
	// AllowExpired skips the expiresAt check (used ONLY by offline/CI manifest TTL renewal
	// to verify the existing signed manifest before re-signing a fresh TTL).
	AllowExpired bool
}

// VerifyEnvelope validates envelope signatures, two-tier revocation rules, schema,
// expiration (anti-freeze), and monotonic watermark (anti-metadata-rollback).
func VerifyEnvelope(rawEnvelope []byte, pinned []keys.PinnedKey, wm Watermark, now time.Time) (*VerifyResult, error) {
	return VerifyEnvelopeWithOptions(rawEnvelope, pinned, wm, now, VerifyOptions{})
}

// VerifyEnvelopeWithOptions performs full cryptographic, schema, revocation, and watermark checks.
func VerifyEnvelopeWithOptions(rawEnvelope []byte, pinned []keys.PinnedKey, wm Watermark, now time.Time, opts VerifyOptions) (*VerifyResult, error) {
	var env Envelope
	if err := json.Unmarshal(rawEnvelope, &env); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidEnvelope, err)
	}
	if env.SchemaVersion != SchemaVersion || env.Signed == "" || len(env.Sigs) == 0 {
		return nil, fmt.Errorf("%w: missing schemaVersion, signed payload, or signatures", ErrInvalidEnvelope)
	}

	rawManifest, err := base64.StdEncoding.DecodeString(env.Signed)
	if err != nil || len(rawManifest) == 0 {
		return nil, fmt.Errorf("%w: invalid base64 payload", ErrInvalidEnvelope)
	}

	var m Manifest
	if err := json.Unmarshal(rawManifest, &m); err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidManifest, err)
	}
	if err := ValidateSchema(&m); err != nil {
		return nil, err
	}

	// Build active key map excluding locally persisted revoked keys.
	keyByID := make(map[string]keys.PinnedKey, len(pinned))
	for _, k := range pinned {
		if wm.RevokedKeyIds[k.ID] {
			continue
		}
		keyByID[k.ID] = k
	}

	// Also ensure a signature cannot be trusted if the manifest itself revokes that same key.
	manifestRevoked := make(map[string]bool, len(m.RevokedKeyIds))
	for _, id := range m.RevokedKeyIds {
		manifestRevoked[id] = true
	}

	domainMsg := make([]byte, 0, len(SignatureDomainSep)+len(rawManifest))
	domainMsg = append(domainMsg, SignatureDomainSep...)
	domainMsg = append(domainMsg, rawManifest...)

	var (
		validAny  bool
		validRoot bool
		usedKeyID string
		usedRole  keys.Role
	)
	for _, s := range env.Sigs {
		pk, ok := keyByID[s.KeyID]
		if !ok || manifestRevoked[s.KeyID] {
			continue
		}
		sigBytes, err := base64.StdEncoding.DecodeString(s.Sig)
		if err != nil || len(sigBytes) != ed25519.SignatureSize {
			continue
		}
		if ed25519.Verify(pk.PublicKey, domainMsg, sigBytes) {
			if !validAny || pk.Role == keys.RoleRoot {
				usedKeyID = pk.ID
				usedRole = pk.Role
			}
			validAny = true
			if pk.Role == keys.RoleRoot {
				validRoot = true
			}
		}
	}
	if !validAny {
		return nil, ErrUntrustedManifest
	}
	// P1-A: Only offline root keys may carry revokedKeyIds; release keys cannot revoke peers.
	if len(m.RevokedKeyIds) > 0 && !validRoot {
		return nil, ErrRevocationDenied
	}

	pubAt, err := time.Parse(time.RFC3339, m.PublishedAt)
	if err != nil {
		return nil, fmt.Errorf("%w: invalid publishedAt", ErrInvalidManifest)
	}
	expAt, err := time.Parse(time.RFC3339, m.ExpiresAt)
	if err != nil {
		return nil, fmt.Errorf("%w: invalid expiresAt", ErrInvalidManifest)
	}
	if !expAt.After(pubAt) {
		return nil, fmt.Errorf("%w: expiresAt must be after publishedAt", ErrInvalidManifest)
	}
	if expAt.Sub(pubAt) > 60*24*time.Hour {
		return nil, fmt.Errorf("%w: manifest TTL exceeds 60 days", ErrInvalidManifest)
	}
	if pubAt.After(now.Add(10 * time.Minute)) {
		return nil, fmt.Errorf("%w: publishedAt is in the future", ErrInvalidManifest)
	}
	if !opts.AllowExpired && now.After(expAt) {
		return nil, fmt.Errorf("%w: expired at %s", ErrManifestExpired, expAt.Format(time.RFC3339))
	}

	// P0-2: Anti-metadata-rollback check against persisted high watermark.
	if wm.HighWaterVersion != "" {
		cmp, err := CompareSemver(m.Version, wm.HighWaterVersion)
		if err != nil {
			return nil, fmt.Errorf("%w: %v", ErrInvalidManifest, err)
		}
		if cmp < 0 {
			return nil, fmt.Errorf("%w: manifest version %s < watermark %s", ErrRollbackRejected, m.Version, wm.HighWaterVersion)
		}
	}
	if !wm.HighWaterPublishedAt.IsZero() && pubAt.Before(wm.HighWaterPublishedAt) {
		return nil, fmt.Errorf("%w: publishedAt %s < watermark %s", ErrRollbackRejected, pubAt.Format(time.RFC3339), wm.HighWaterPublishedAt.Format(time.RFC3339))
	}

	mergedRevoked := make(map[string]bool, len(wm.RevokedKeyIds)+len(m.RevokedKeyIds))
	for id := range wm.RevokedKeyIds {
		mergedRevoked[id] = true
	}
	if validRoot {
		for _, id := range m.RevokedKeyIds {
			mergedRevoked[id] = true
		}
	}

	return &VerifyResult{
		Manifest:      &m,
		RawBytes:      rawManifest,
		PublishedAt:   pubAt,
		ExpiresAt:     expAt,
		VerifiedKeyID: usedKeyID,
		VerifiedRole:  usedRole,
		MergedRevoked: mergedRevoked,
	}, nil
}

// ValidateSchema enforces strict field, URL, hash, and semver invariants on a Manifest.
func ValidateSchema(m *Manifest) error {
	if m == nil {
		return ErrInvalidManifest
	}
	if m.SchemaVersion != SchemaVersion {
		return fmt.Errorf("%w: unsupported schemaVersion %d", ErrInvalidManifest, m.SchemaVersion)
	}
	if m.Channel != ChannelStable {
		return fmt.Errorf("%w: unsupported channel %q", ErrInvalidManifest, m.Channel)
	}
	if _, err := ParseSemver(m.Version); err != nil {
		return fmt.Errorf("%w: version: %v", ErrInvalidManifest, err)
	}
	if _, err := ParseSemver(m.MinBinaryVersion); err != nil {
		return fmt.Errorf("%w: minBinaryVersion: %v", ErrInvalidManifest, err)
	}
	if m.EngineVersion == "" {
		return fmt.Errorf("%w: empty engineVersion", ErrInvalidManifest)
	}
	if m.RolloutPercent < 0 || m.RolloutPercent > 100 {
		return fmt.Errorf("%w: rolloutPercent out of range: %d", ErrInvalidManifest, m.RolloutPercent)
	}
	if _, err := time.Parse(time.RFC3339, m.PublishedAt); err != nil {
		return fmt.Errorf("%w: publishedAt: %v", ErrInvalidManifest, err)
	}
	if _, err := time.Parse(time.RFC3339, m.ExpiresAt); err != nil {
		return fmt.Errorf("%w: expiresAt: %v", ErrInvalidManifest, err)
	}
	if m.Shell != nil {
		if err := ValidateRelativeURL(m.Shell.URL); err != nil {
			return fmt.Errorf("%w: shell.url: %v", ErrInvalidManifest, err)
		}
		if err := ValidateSHA256(m.Shell.SHA256); err != nil {
			return fmt.Errorf("%w: shell.sha256: %v", ErrInvalidManifest, err)
		}
		if m.Shell.Size <= 0 {
			return fmt.Errorf("%w: shell.size must be positive", ErrInvalidManifest)
		}
		if m.Shell.EngineVersion == "" {
			return fmt.Errorf("%w: shell.engineVersion empty", ErrInvalidManifest)
		}
	}
	if len(m.Platforms) == 0 {
		return fmt.Errorf("%w: no platforms defined", ErrInvalidManifest)
	}
	for plat, pa := range m.Platforms {
		if err := ValidateRelativeURL(pa.Installer.URL); err != nil {
			return fmt.Errorf("%w: %s installer.url: %v", ErrInvalidManifest, plat, err)
		}
		if err := ValidateSHA256(pa.Installer.SHA256); err != nil {
			return fmt.Errorf("%w: %s installer.sha256: %v", ErrInvalidManifest, plat, err)
		}
		if err := ValidateRelativeURL(pa.Archive.URL); err != nil {
			return fmt.Errorf("%w: %s archive.url: %v", ErrInvalidManifest, plat, err)
		}
		if err := ValidateSHA256(pa.Archive.SHA256); err != nil {
			return fmt.Errorf("%w: %s archive.sha256: %v", ErrInvalidManifest, plat, err)
		}
		if pa.Archive.Size <= 0 {
			return fmt.Errorf("%w: %s archive.size must be positive", ErrInvalidManifest, plat)
		}
		if err := ValidateSHA256(pa.TreeSHA256); err != nil {
			return fmt.Errorf("%w: %s treeSha256: %v", ErrInvalidManifest, plat, err)
		}
		for i, d := range pa.Deltas {
			if _, err := ParseSemver(d.FromVersion); err != nil {
				return fmt.Errorf("%w: %s deltas[%d].fromVersion: %v", ErrInvalidManifest, plat, i, err)
			}
			if err := ValidateSHA256(d.FromTreeSHA256); err != nil {
				return fmt.Errorf("%w: %s deltas[%d].fromTreeSha256: %v", ErrInvalidManifest, plat, i, err)
			}
			if err := ValidateRelativeURL(d.URL); err != nil {
				return fmt.Errorf("%w: %s deltas[%d].url: %v", ErrInvalidManifest, plat, i, err)
			}
			if err := ValidateSHA256(d.SHA256); err != nil {
				return fmt.Errorf("%w: %s deltas[%d].sha256: %v", ErrInvalidManifest, plat, i, err)
			}
			if d.Size <= 0 {
				return fmt.Errorf("%w: %s deltas[%d].size must be positive", ErrInvalidManifest, plat, i)
			}
			if d.Format != "zdelta-v1" {
				return fmt.Errorf("%w: %s deltas[%d].format unsupported: %q", ErrInvalidManifest, plat, i, d.Format)
			}
		}
	}
	return nil
}

// ValidateRelativeURL ensures a manifest asset path is strictly relative under releases/
// with no path traversal, scheme, or backslash.
func ValidateRelativeURL(u string) error {
	if !relURLRe.MatchString(u) || strings.Contains(u, "..") || strings.Contains(u, "//") {
		return fmt.Errorf("unsafe relative release path %q", u)
	}
	for _, seg := range strings.Split(u, "/") {
		if seg == "" || seg == "." || seg == ".." {
			return fmt.Errorf("unsafe path segment in %q", u)
		}
	}
	return nil
}

// ValidateSHA256 verifies a lowercase 64-char hex digest.
func ValidateSHA256(h string) error {
	if !sha256HexRe.MatchString(h) {
		return fmt.Errorf("invalid sha256 %q", h)
	}
	if _, err := hex.DecodeString(h); err != nil {
		return err
	}
	return nil
}

// Semver represents a parsed semantic version.
type Semver struct {
	Major      int
	Minor      int
	Patch      int
	Prerelease string
}

// ParseSemver parses MAJOR.MINOR.PATCH[-PRERELEASE] (optional leading "v").
func ParseSemver(raw string) (Semver, error) {
	s := strings.TrimPrefix(strings.TrimSpace(raw), "v")
	if s == "" {
		return Semver{}, fmt.Errorf("empty semver")
	}
	// Strip optional build metadata.
	if plus := strings.IndexByte(s, '+'); plus >= 0 {
		s = s[:plus]
	}
	var pre string
	if dash := strings.IndexByte(s, '-'); dash >= 0 {
		pre = s[dash+1:]
		s = s[:dash]
		if pre == "" {
			return Semver{}, fmt.Errorf("empty prerelease in %q", raw)
		}
	}
	parts := strings.Split(s, ".")
	if len(parts) != 3 {
		return Semver{}, fmt.Errorf("invalid semver %q", raw)
	}
	maj, err := strconv.Atoi(parts[0])
	if err != nil || maj < 0 {
		return Semver{}, fmt.Errorf("invalid major in %q", raw)
	}
	min, err := strconv.Atoi(parts[1])
	if err != nil || min < 0 {
		return Semver{}, fmt.Errorf("invalid minor in %q", raw)
	}
	pat, err := strconv.Atoi(parts[2])
	if err != nil || pat < 0 {
		return Semver{}, fmt.Errorf("invalid patch in %q", raw)
	}
	return Semver{Major: maj, Minor: min, Patch: pat, Prerelease: pre}, nil
}

// CompareSemver returns -1 if a < b, 0 if a == b, +1 if a > b.
func CompareSemver(a, b string) (int, error) {
	sa, err := ParseSemver(a)
	if err != nil {
		return 0, err
	}
	sb, err := ParseSemver(b)
	if err != nil {
		return 0, err
	}
	if sa.Major != sb.Major {
		return cmpInt(sa.Major, sb.Major), nil
	}
	if sa.Minor != sb.Minor {
		return cmpInt(sa.Minor, sb.Minor), nil
	}
	if sa.Patch != sb.Patch {
		return cmpInt(sa.Patch, sb.Patch), nil
	}
	if sa.Prerelease == sb.Prerelease {
		return 0, nil
	}
	if sa.Prerelease == "" {
		return 1, nil
	}
	if sb.Prerelease == "" {
		return -1, nil
	}
	ap := strings.Split(sa.Prerelease, ".")
	bp := strings.Split(sb.Prerelease, ".")
	for i := 0; i < len(ap) && i < len(bp); i++ {
		if ap[i] == bp[i] {
			continue
		}
		ai, aErr := strconv.Atoi(ap[i])
		bi, bErr := strconv.Atoi(bp[i])
		if aErr == nil && bErr == nil {
			return cmpInt(ai, bi), nil
		}
		if aErr == nil {
			return -1, nil
		}
		if bErr == nil {
			return 1, nil
		}
		if ap[i] < bp[i] {
			return -1, nil
		}
		return 1, nil
	}
	return cmpInt(len(ap), len(bp)), nil
}

func cmpInt(a, b int) int {
	if a < b {
		return -1
	}
	if a > b {
		return 1
	}
	return 0
}
