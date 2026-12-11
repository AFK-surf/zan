package platform

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
)

const (
	MaxEnvelopeBytes         = 2 * 1024 * 1024
	MaxMachineInstallerBytes = 512 * 1024 * 1024
)

var (
	ErrUACCancelled       = errors.New("administrator approval was cancelled")
	ErrNotElevated        = errors.New("machine-apply requires administrator privileges")
	ErrMachineUpdateBusy  = errors.New("another Zan machine update is already in progress")
	ErrInvalidCandidate   = errors.New("invalid or unsafe candidate installer")
	ErrWatermarkDowngrade = errors.New("candidate version is not newer than installed version")
	ErrCorruptWatermark   = errors.New("machine watermark is corrupt (refusing to reset)")
)

// MachineWatermark stores the admin-protected anti-rollback high-water mark and
// root-authorized key revocations under %ProgramData%\Zan\Updater\watermark.json.
type MachineWatermark struct {
	HighWaterVersion     string   `json:"highWaterVersion,omitempty"`
	HighWaterPublishedAt string   `json:"highWaterPublishedAt,omitempty"`
	RevokedKeyIds        []string `json:"revokedKeyIds,omitempty"`
}

// MachineApplyConfig configures an elevated machine-apply transaction.
type MachineApplyConfig struct {
	InstallRoot            string
	WatermarkPath          string
	EnvelopePath           string
	CandidateInstallerPath string
	PinnedKeys             []keys.PinnedKey
	Now                    func() time.Time
	IsAdmin                func() bool
	AcquireMachineLock     func() (func(), error)
	CreatePrivateDir       func() (string, error)
	VerifySignedExe        func(exePath string) error
	ExecSetup              func(exePath string, args []string) (int, error)
}

func isHexSHA256(s string) bool {
	if len(s) != 64 {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return false
		}
	}
	return true
}

func loadMachineWatermark(path string) (MachineWatermark, error) {
	var zero MachineWatermark
	if path == "" {
		return zero, nil
	}
	raw, err := os.ReadFile(path)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return zero, nil
		}
		return zero, fmt.Errorf("%w: %v", ErrCorruptWatermark, err)
	}
	trimmed := bytes.TrimSpace(raw)
	if len(trimmed) == 0 || bytes.Equal(trimmed, []byte("null")) || bytes.Equal(trimmed, []byte("{}")) {
		return zero, fmt.Errorf("%w: empty or null watermark", ErrCorruptWatermark)
	}
	var wm MachineWatermark
	dec := json.NewDecoder(bytes.NewReader(trimmed))
	dec.DisallowUnknownFields()
	if err := dec.Decode(&wm); err != nil {
		return zero, fmt.Errorf("%w: %v", ErrCorruptWatermark, err)
	}
	var trailing any
	if err := dec.Decode(&trailing); err != io.EOF {
		return zero, fmt.Errorf("%w: trailing data after JSON object", ErrCorruptWatermark)
	}
	if wm.HighWaterVersion == "" && len(wm.RevokedKeyIds) == 0 {
		return zero, fmt.Errorf("%w: missing required highWaterVersion and revokedKeyIds", ErrCorruptWatermark)
	}
	if wm.HighWaterVersion != "" {
		if _, err := manifest.ParseSemver(wm.HighWaterVersion); err != nil {
			return zero, fmt.Errorf("%w: invalid highWaterVersion %q: %v", ErrCorruptWatermark, wm.HighWaterVersion, err)
		}
		if _, err := time.Parse(time.RFC3339, wm.HighWaterPublishedAt); err != nil {
			return zero, fmt.Errorf("%w: invalid highWaterPublishedAt %q: %v", ErrCorruptWatermark, wm.HighWaterPublishedAt, err)
		}
	} else if wm.HighWaterPublishedAt != "" {
		return zero, fmt.Errorf("%w: highWaterPublishedAt set without highWaterVersion", ErrCorruptWatermark)
	}
	for _, id := range wm.RevokedKeyIds {
		if strings.TrimSpace(id) == "" {
			return zero, fmt.Errorf("%w: empty entry in revokedKeyIds", ErrCorruptWatermark)
		}
	}
	return wm, nil
}

// ValidateStagedInstallerCandidate verifies that installerPath is a regular,
// local-disk, non-reparse file strictly contained within stagedDir whose exact
// byte length and SHA-256 match expectedSize and expectedSHA.
func ValidateStagedInstallerCandidate(stagedDir, installerPath, expectedSHA string, expectedSize int64) error {
	if stagedDir == "" || installerPath == "" {
		return fmt.Errorf("%w: empty path", ErrInvalidCandidate)
	}
	if expectedSize <= 0 || expectedSize > MaxMachineInstallerBytes {
		return fmt.Errorf("%w: size %d out of bounds", ErrInvalidCandidate, expectedSize)
	}
	if !isHexSHA256(expectedSHA) {
		return fmt.Errorf("%w: invalid sha256", ErrInvalidCandidate)
	}
	cleanBase := filepath.Clean(stagedDir)
	cleanPath := filepath.Clean(installerPath)
	rel, err := filepath.Rel(cleanBase, cleanPath)
	if err != nil || rel == "." || rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)) || filepath.IsAbs(rel) {
		return fmt.Errorf("%w: %q escapes staged directory", ErrInvalidCandidate, installerPath)
	}
	f, err := openLocalRegularFile(cleanPath)
	if err != nil {
		return err
	}
	defer f.Close()

	h := sha256.New()
	n, err := io.Copy(h, io.LimitReader(f, expectedSize+1))
	if err != nil {
		return fmt.Errorf("%w: read candidate: %v", ErrInvalidCandidate, err)
	}
	if n != expectedSize {
		return fmt.Errorf("%w: size mismatch got %d want %d", ErrInvalidCandidate, n, expectedSize)
	}
	if got := hex.EncodeToString(h.Sum(nil)); got != expectedSHA {
		return fmt.Errorf("%w: sha256 mismatch got %s want %s", ErrInvalidCandidate, got, expectedSHA)
	}
	return nil
}

// RunMachineApply performs the elevated, serialized, TOCTOU-safe machine update:
// checks admin & lock, handle-opens inputs, re-verifies Ed25519/expiry/revocations/
// watermark, copies into an admin-only private dir, and executes Setup with ["/S"].
func RunMachineApply(cfg MachineApplyConfig) (int, error) {
	if cfg.IsAdmin == nil || !cfg.IsAdmin() {
		return 5, ErrNotElevated
	}
	if cfg.AcquireMachineLock != nil {
		unlock, err := cfg.AcquireMachineLock()
		if err != nil {
			if errors.Is(err, ErrMachineUpdateBusy) {
				return 4, err
			}
			return 1, err
		}
		defer unlock()
	}

	// Open and validate both untrusted input handles BEFORE any machine-side writes.
	envFile, err := openLocalRegularFile(cfg.EnvelopePath)
	if err != nil {
		return 1, fmt.Errorf("envelope: %w", err)
	}
	rawEnv, readErr := io.ReadAll(io.LimitReader(envFile, MaxEnvelopeBytes+1))
	_ = envFile.Close()
	if readErr != nil {
		return 1, fmt.Errorf("read envelope: %w", readErr)
	}
	if len(rawEnv) > MaxEnvelopeBytes {
		return 1, fmt.Errorf("%w: envelope exceeds %d bytes", ErrInvalidCandidate, MaxEnvelopeBytes)
	}

	candFile, err := openLocalRegularFile(cfg.CandidateInstallerPath)
	if err != nil {
		return 1, fmt.Errorf("candidate installer: %w", err)
	}
	defer candFile.Close()

	// Inside the machine lock, read installed version and validate machine watermark.
	appDir, err := ValidateMachineAppDir(cfg.InstallRoot)
	if err != nil {
		return 1, err
	}
	var installedBV state.BundleVersion
	if err := state.ReadJSON(filepath.Join(appDir, "zan-version.json"), &installedBV); err != nil {
		return 1, fmt.Errorf("read installed zan-version.json: %w", err)
	}

	mwm, err := loadMachineWatermark(cfg.WatermarkPath)
	if err != nil {
		return 1, err
	}

	pinned := cfg.PinnedKeys
	if len(pinned) == 0 {
		pinned, err = keys.DefaultKeys()
		if err != nil {
			return 1, err
		}
	}
	nowFn := cfg.Now
	if nowFn == nil {
		nowFn = time.Now
	}
	now := nowFn().UTC()

	wm := manifest.Watermark{
		HighWaterVersion: mwm.HighWaterVersion,
		RevokedKeyIds:    make(map[string]bool, len(mwm.RevokedKeyIds)),
	}
	if mwm.HighWaterPublishedAt != "" {
		t, parseErr := time.Parse(time.RFC3339, mwm.HighWaterPublishedAt)
		if parseErr != nil {
			return 1, fmt.Errorf("%w: %v", ErrCorruptWatermark, parseErr)
		}
		wm.HighWaterPublishedAt = t
	}
	for _, id := range mwm.RevokedKeyIds {
		wm.RevokedKeyIds[id] = true
	}

	vr, err := manifest.VerifyEnvelope(rawEnv, pinned, wm, now)
	if err != nil {
		return 1, fmt.Errorf("verify signed manifest: %w", err)
	}

	// Persist any newly root-authorized revocations immediately, independent of
	// manifest pause state or Setup success.
	mergedRevoked := make([]string, 0, len(vr.MergedRevoked))
	for id := range vr.MergedRevoked {
		mergedRevoked = append(mergedRevoked, id)
	}
	slices.Sort(mergedRevoked)
	if cfg.WatermarkPath != "" && !slices.Equal(mergedRevoked, sortedCopy(mwm.RevokedKeyIds)) {
		revWM := MachineWatermark{
			HighWaterVersion:     mwm.HighWaterVersion,
			HighWaterPublishedAt: mwm.HighWaterPublishedAt,
			RevokedKeyIds:        mergedRevoked,
		}
		if err := state.WriteJSONAtomic(cfg.WatermarkPath, revWM); err != nil {
			return 1, fmt.Errorf("persist root key revocations: %w", err)
		}
	}

	m := vr.Manifest
	if m.Paused {
		return 1, errors.New("manifest is paused")
	}

	// Enforce strict forward progress against the installed PF64 version.
	cmp, err := manifest.CompareSemver(m.Version, installedBV.Version)
	if err != nil {
		return 1, err
	}
	if cmp <= 0 {
		return 1, fmt.Errorf("%w: candidate %s <= installed %s", ErrWatermarkDowngrade, m.Version, installedBV.Version)
	}

	plat, ok := m.Platforms["win32-x64"]
	if !ok {
		return 1, errors.New("manifest missing win32-x64 platform")
	}
	if plat.Installer.Size <= 0 || plat.Installer.Size > MaxMachineInstallerBytes {
		return 1, fmt.Errorf("%w: manifest installer size %d out of bounds", ErrInvalidCandidate, plat.Installer.Size)
	}
	if !isHexSHA256(plat.Installer.SHA256) {
		return 1, fmt.Errorf("%w: manifest installer invalid sha256", ErrInvalidCandidate)
	}

	if cfg.CreatePrivateDir == nil {
		return 1, errors.New("CreatePrivateDir hook is required")
	}
	privDir, err := cfg.CreatePrivateDir()
	if err != nil {
		return 1, fmt.Errorf("create private staging dir: %w", err)
	}
	defer os.RemoveAll(privDir)

	// Copy from the already-opened, handle-verified candFile into admin-private privExe.
	privExe := filepath.Join(privDir, "Zan-Setup.exe")
	if err := copyVerifiedReader(candFile, privExe, plat.Installer.SHA256, plat.Installer.Size); err != nil {
		return 1, err
	}
	_ = candFile.Close()

	// Reserved Authenticode / OS signature verification hook (populated once Certum cert lands).
	if cfg.VerifySignedExe != nil {
		if err := cfg.VerifySignedExe(privExe); err != nil {
			return 1, fmt.Errorf("verify installer signature: %w", err)
		}
	}

	if cfg.ExecSetup == nil {
		return 1, errors.New("ExecSetup hook is required")
	}
	// Fixed controlled arguments ONLY: never pass /D= or any caller-supplied arguments.
	exitCode, execErr := cfg.ExecSetup(privExe, []string{"/S"})
	if execErr != nil {
		return exitCode, execErr
	}
	if exitCode == 0 && cfg.WatermarkPath != "" {
		nextWM := MachineWatermark{
			HighWaterVersion:     m.Version,
			HighWaterPublishedAt: vr.PublishedAt.Format(time.RFC3339),
			RevokedKeyIds:        mergedRevoked,
		}
		if err := state.WriteJSONAtomic(cfg.WatermarkPath, nextWM); err != nil {
			return 1, fmt.Errorf("persist machine watermark: %w", err)
		}
	}
	return exitCode, nil
}

func sortedCopy(in []string) []string {
	out := append([]string(nil), in...)
	slices.Sort(out)
	return out
}

func copyVerifiedReader(src io.Reader, dstPath, expectedSHA string, expectedSize int64) error {
	dst, err := os.OpenFile(dstPath, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o700)
	if err != nil {
		return fmt.Errorf("create private installer copy: %w", err)
	}
	ok := false
	defer func() {
		if !ok {
			_ = dst.Close()
			_ = os.Remove(dstPath)
		}
	}()
	h := sha256.New()
	n, err := io.Copy(io.MultiWriter(dst, h), io.LimitReader(src, expectedSize+1))
	if err != nil {
		return fmt.Errorf("%w: copy candidate: %v", ErrInvalidCandidate, err)
	}
	if n != expectedSize {
		return fmt.Errorf("%w: size mismatch got %d want %d", ErrInvalidCandidate, n, expectedSize)
	}
	if got := hex.EncodeToString(h.Sum(nil)); got != expectedSHA {
		return fmt.Errorf("%w: sha256 mismatch got %s want %s", ErrInvalidCandidate, got, expectedSHA)
	}
	if err := dst.Sync(); err != nil {
		return fmt.Errorf("sync private installer copy: %w", err)
	}
	if err := dst.Close(); err != nil {
		return fmt.Errorf("close private installer copy: %w", err)
	}
	ok = true
	return nil
}
