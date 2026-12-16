package client

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"math"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

const (
	// DeltaFallbackRatioPct switches to full archive download if delta is >= 80% of full archive.
	DeltaFallbackRatioPct = 80
	maxManifestHTTPBytes  = 2 * 1024 * 1024
)

// Config configures an update check + staging run.
type Config struct {
	Paths                 state.Paths
	Bundle                state.BundleVersion
	BundleDir             string // macOS: .../Zan.app; Windows: INSTDIR\app-<ver>
	InstallRoot           string // macOS: .../Zan.app; Windows: INSTDIR
	RunningBundleDir      string // macOS: active running .app (may be AppTranslocation path)
	BaseURLs              []string
	PinnedKeys            []keys.PinnedKey
	AllowInsecureTestHTTP bool // unit tests only (httptest.NewServer)
	Now                   func() time.Time
	HTTPClient            *http.Client

	// VerifyStagedApp is called after Layer B reconstruction to validate OS-specific
	// code signatures (e.g., macOS codesign --verify --deep --strict + TeamID) or
	// promote Windows versioned directories.
	VerifyStagedApp func(stagedDir, expectedTreeSHA string) error
	// ActivateWindowsApp optionally promotes a staged Windows app-<ver>\ directory immediately.
	ActivateWindowsApp func(stagedDir, version, expectedTreeSHA string) error
	// CheckInstallWritable checks read-only / permission constraints before Layer B staging.
	CheckInstallWritable func() error
	// MachineInstallerMode enables low-privilege staging of the full Windows Setup
	// installer + signed envelope under user-profile StagedDir for PF64 installs.
	MachineInstallerMode bool
	// MachineState is what the machine root holds (platform.ReadMachineInstallState).
	// The feed's candidate is judged against it by machine-apply's own rows
	// (platform.ClassifyMachineApply, with the candidate's SHA-256): only a resume
	// of this very installer's half install stages the installed version again,
	// and a conflict is never staged, so About never offers an elevated restart
	// that machine-apply would refuse.
	MachineState *platform.MachineInstallState
}

// CheckResult summarizes the outcome of a single CheckAndStage call.
type CheckResult struct {
	Status  state.UpdateStatus
	Pending *state.PendingAppUpdate
}

// CheckAndStage fetches the signed latest.json envelope, enforces anti-freeze/anti-rollback/
// two-tier revocation rules, handles signed shell kill-switches, and stages either:
//   - Layer A (~150 KB shell-only incremental update), or
//   - Layer B (.zdelta binary incremental update with automatic full-archive fallback).
func CheckAndStage(ctx context.Context, cfg Config) (res *CheckResult, err error) {
	nowFn := cfg.Now
	if nowFn == nil {
		nowFn = time.Now
	}
	now := nowFn().UTC()

	baseURLs := cfg.BaseURLs
	if len(baseURLs) == 0 {
		baseURLs = keys.DefaultBaseURLs()
	}
	pinned := cfg.PinnedKeys
	if len(pinned) == 0 {
		var err error
		pinned, err = keys.DefaultKeys()
		if err != nil {
			return nil, err
		}
	}

	httpClient := cfg.HTTPClient
	if httpClient == nil {
		httpClient = newSafeHTTPClient(cfg.AllowInsecureTestHTTP)
		defer httpClient.CloseIdleConnections()
	}

	clientSt, err := state.LoadClientState(cfg.Paths)
	if err != nil {
		return nil, err
	}

	effectiveVer := platform.EffectiveVersion(cfg.Paths, cfg.Bundle)
	lastState := ""
	writeStat := func(st state.UpdateStatus) {
		lastState = st.State
		st.CurrentVersion = effectiveVer
		st.BundleVersion = cfg.Bundle.Version
		st.CheckedAt = now.Format(time.RFC3339)
		_ = state.WriteStatus(cfg.Paths, st)
	}

	// What an earlier run left in the status file is no longer what is happening.
	writeStat(state.UpdateStatus{State: "checking"})
	// However this check ends, the status file never keeps saying it is still under way: a
	// failure after "checking", "downloading" or "installing" that wrote no status of its own
	// (a failed extract, a tree or signature mismatch, a panic) ends as an error to try again.
	defer func() {
		rec := recover()
		if isProgressState(lastState) {
			msg := "Update did not finish. Check again."
			if err != nil {
				msg = fmt.Sprintf("Update failed: %v", err)
			}
			writeStat(state.UpdateStatus{State: "error", Message: msg})
		}
		if rec != nil {
			panic(rec)
		}
	}()

	// 1. Fetch latest.json envelope from pinned base URLs with automatic failover.
	rawEnv, activeBaseURL, err := fetchLatestEnvelope(ctx, httpClient, baseURLs, cfg.AllowInsecureTestHTTP)
	if err != nil {
		st := state.UpdateStatus{State: "error", Message: fmt.Sprintf("check failed: %v", err)}
		writeStat(st)
		return &CheckResult{Status: st}, err
	}

	// 2. Verify Ed25519 signature, domain separation, two-tier revocation, expiry, and watermark.
	wm := manifest.Watermark{
		HighWaterVersion: clientSt.HighWaterVersion,
		RevokedKeyIds:    make(map[string]bool, len(clientSt.RevokedKeyIds)),
	}
	if clientSt.HighWaterPublishedAt != "" {
		if t, parseErr := time.Parse(time.RFC3339, clientSt.HighWaterPublishedAt); parseErr == nil {
			wm.HighWaterPublishedAt = t
		}
	}
	for _, id := range clientSt.RevokedKeyIds {
		wm.RevokedKeyIds[id] = true
	}

	vr, err := manifest.VerifyEnvelope(rawEnv, pinned, wm, now)
	if err != nil {
		if errors.Is(err, manifest.ErrManifestExpired) {
			// P2: Expired manifest sets status cleanly without clearing already-staged updates.
			st := state.UpdateStatus{
				State:   "manifest_expired",
				Message: "Update feed metadata expired; unable to verify updates.",
			}
			writeStat(st)
			return &CheckResult{Status: st}, err
		}
		st := state.UpdateStatus{State: "error", Message: fmt.Sprintf("manifest rejected: %v", err)}
		writeStat(st)
		return &CheckResult{Status: st}, err
	}

	// Persist monotonic high watermark and merged root-authorized revocations.
	clientSt.HighWaterVersion = vr.Manifest.Version
	clientSt.HighWaterPublishedAt = vr.PublishedAt.Format(time.RFC3339)
	clientSt.LastCheckAt = now.Format(time.RFC3339)
	revokedSlice := make([]string, 0, len(vr.MergedRevoked))
	for id := range vr.MergedRevoked {
		revokedSlice = append(revokedSlice, id)
	}
	slices.Sort(revokedSlice)
	clientSt.RevokedKeyIds = revokedSlice
	if err := state.WriteJSONAtomic(cfg.Paths.StateFile, clientSt); err != nil {
		return nil, err
	}

	m := vr.Manifest

	// 3. P0-4 Remote Kill-Switch for Layer A: enforce shellUpdatesPaused / shellDenylist
	// even if no newer release exists.
	enforceShellKillSwitch(cfg.Paths, m)
	// Recompute effective version after any kill-switch eviction.
	effectiveVer = platform.EffectiveVersion(cfg.Paths, cfg.Bundle)

	// 4. Global pause or rollout bucketing check.
	if m.Paused || (m.RolloutPercent < 100 && clientSt.DeviceBucket >= m.RolloutPercent) {
		st := state.UpdateStatus{
			State:   "up_to_date",
			Message: "No update active for this channel.",
		}
		writeStat(st)
		return &CheckResult{Status: st}, nil
	}

	// 5. Strict semver comparison against effective version (P2).
	cmp, err := manifest.CompareSemver(m.Version, effectiveVer)
	if err != nil {
		return nil, err
	}
	resume := false
	if cfg.MachineInstallerMode && cfg.MachineState != nil && cmp >= 0 {
		if plat, ok := m.Platforms[cfg.Bundle.Platform]; ok {
			_, row, cerr := platform.ClassifyMachineApply(*cfg.MachineState, m.Version, plat.Installer.SHA256, "")
			switch row {
			case "conflict":
				dropPendingOf(cfg.Paths, m.Version)
				st := state.UpdateStatus{
					State: "error", CurrentVersion: effectiveVer, AvailableVersion: m.Version,
					Message: fmt.Sprintf("Zan's installation cannot take update %s on its own (%v). Download and run Zan Setup to repair it.", m.Version, cerr),
				}
				writeStat(st)
				return &CheckResult{Status: st}, nil
			case "resume":
				// Flagged whatever the committed version says: About compares with
				// the tree, which already holds this version.
				resume = true
			}
		}
	}
	if cmp <= 0 && !resume {
		st := state.UpdateStatus{State: "up_to_date", Message: fmt.Sprintf("Zan %s is up to date.", effectiveVer)}
		writeStat(st)
		return &CheckResult{Status: st}, nil
	}

	plat, hasPlatform := m.Platforms[cfg.Bundle.Platform]
	if !hasPlatform {
		return nil, fmt.Errorf("manifest missing platform %q", cfg.Bundle.Platform)
	}

	// Machine installations never stage Layer A/B into Program Files:
	// - When MachineInstallerMode is enabled, stage the verified full Setup installer +
	//   signed envelope inside the user profile's StagedDir for elevated apply.
	// - Otherwise report permission_required immediately with availableVersion.
	if cfg.MachineInstallerMode {
		return stageMachineUpdate(ctx, httpClient, activeBaseURL, cfg, m, plat, rawEnv, writeStat, now, resume)
	}
	if cfg.CheckInstallWritable != nil {
		if wErr := cfg.CheckInstallWritable(); errors.Is(wErr, platform.ErrMachineInstallUpdate) {
			st := state.UpdateStatus{
				State:            "permission_required",
				AvailableVersion: m.Version,
				Message:          wErr.Error(),
			}
			writeStat(st)
			return &CheckResult{Status: st}, wErr
		}
	}

	// 6. Decide Layer A (Shell-only ~150 KB) vs Layer B (Binary delta / full app).
	bundleVsMinBin, err := manifest.CompareSemver(cfg.Bundle.Version, m.MinBinaryVersion)
	if err != nil {
		return nil, err
	}
	shellDenied := slices.Contains(m.ShellDenylist, m.Version)
	canLayerA := m.Shell != nil &&
		!m.ShellUpdatesPaused &&
		!shellDenied &&
		m.Shell.EngineVersion == cfg.Bundle.EngineVersion &&
		bundleVsMinBin >= 0

	if canLayerA {
		return stageLayerA(ctx, httpClient, activeBaseURL, cfg, m, plat, writeStat, now)
	}

	return stageLayerB(ctx, httpClient, activeBaseURL, cfg, m, plat, writeStat, now)
}

func enforceShellKillSwitch(p state.Paths, m *manifest.Manifest) {
	var active state.ShellActive
	if err := state.ReadJSON(p.ShellActiveFile, &active); err != nil {
		return
	}
	if m.ShellUpdatesPaused || slices.Contains(m.ShellDenylist, active.Version) {
		_ = os.Remove(p.ShellActiveFile)
		_ = os.RemoveAll(filepath.Join(p.ShellVersions, active.Version))
	}
}

func verifyStagedRegularFile(stagedDir, targetPath, expectedSHA string, expectedSize int64) error {
	if stagedDir == "" || targetPath == "" || expectedSize <= 0 || len(expectedSHA) != 64 {
		return errors.New("invalid staged file expectations")
	}
	cleanBase := filepath.Clean(stagedDir)
	cleanPath := filepath.Clean(targetPath)
	rel, err := filepath.Rel(cleanBase, cleanPath)
	if err != nil || rel == "." || rel == ".." || strings.HasPrefix(rel, ".."+string(filepath.Separator)) || filepath.IsAbs(rel) {
		return fmt.Errorf("staged path %q escapes %q", targetPath, stagedDir)
	}
	fi, err := os.Lstat(cleanPath)
	if err != nil {
		return err
	}
	if !fi.Mode().IsRegular() || fi.Size() != expectedSize {
		return fmt.Errorf("staged file %q is not a regular file of size %d", cleanPath, expectedSize)
	}
	f, err := os.Open(cleanPath)
	if err != nil {
		return err
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, io.LimitReader(f, expectedSize+1))
	if err != nil || n != expectedSize {
		return fmt.Errorf("read staged file %q: n=%d err=%v", cleanPath, n, err)
	}
	if got := hex.EncodeToString(h.Sum(nil)); got != expectedSHA {
		return fmt.Errorf("staged file sha256 mismatch: got %s want %s", got, expectedSHA)
	}
	return nil
}

func recordDeltaFallback(cfg Config, targetVersion string, now time.Time, fallback error) {
	// Detached launcher checks discard stderr. Retain the latest decision across checks.
	line := fmt.Sprintf("%s %s %s -> %s: %v\n", now.Format(time.RFC3339), cfg.Bundle.Platform, cfg.Bundle.Version, targetVersion, fallback)
	if err := state.WriteFileAtomic(filepath.Join(cfg.Paths.UpdatesDir, "last-delta-fallback.log"), []byte(line), 0o600); err != nil {
		fmt.Fprintf(os.Stderr, "record delta fallback: %v; %s", err, line)
	}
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

func pruneMachineStagedFiles(stagedDir, keepPayload, keepEnv string) {
	entries, err := os.ReadDir(stagedDir)
	if err != nil {
		return
	}
	for _, de := range entries {
		name := de.Name()
		if (strings.HasPrefix(name, "Zan-Setup-") || strings.HasPrefix(name, "Zan-Delta-")) &&
			name != keepPayload && name != keepEnv {
			_ = os.Remove(filepath.Join(stagedDir, name))
		}
	}
}

func stageMachineUpdate(
	ctx context.Context,
	httpClient *http.Client,
	baseURL string,
	cfg Config,
	m *manifest.Manifest,
	plat manifest.PlatformArtifact,
	rawEnv []byte,
	writeStat func(state.UpdateStatus),
	now time.Time,
	resume bool,
) (*CheckResult, error) {
	var fallback error
	switch {
	case resume:
		fallback = errors.New("resuming interrupted machine installation")
	case cfg.MachineState != nil && !cfg.MachineState.Complete(cfg.Bundle.Version):
		fallback = errors.New("machine installation is incomplete or staging is pending")
	default:
		res, err := stageMachineDelta(ctx, httpClient, baseURL, cfg, m, plat, rawEnv, writeStat, now)
		if err == nil {
			return res, nil
		}
		if ctx.Err() != nil {
			return nil, ctx.Err()
		}
		fallback = err
	}
	recordDeltaFallback(cfg, m.Version, now, fallback)
	return stageMachineInstaller(ctx, httpClient, baseURL, cfg, m, plat, rawEnv, writeStat, now, resume)
}

func stageMachineDelta(
	ctx context.Context,
	httpClient *http.Client,
	baseURL string,
	cfg Config,
	m *manifest.Manifest,
	plat manifest.PlatformArtifact,
	rawEnv []byte,
	writeStat func(state.UpdateStatus),
	now time.Time,
) (*CheckResult, error) {
	fullSize := plat.Installer.Size
	if fullSize <= 0 {
		fullSize = plat.Archive.Size
	}
	chosen, err := findEligibleDeltaForSize(plat, cfg.Bundle.Version, fullSize)
	if err != nil {
		return nil, err
	}
	if chosen.URL == "" || chosen.Size <= 0 || chosen.Size > platform.MaxMachineInstallerBytes {
		return nil, fmt.Errorf("invalid delta artifact metadata (size=%d)", chosen.Size)
	}
	if !isHexSHA256(plat.TreeSHA256) || !isHexSHA256(chosen.SHA256) || !isHexSHA256(chosen.FromTreeSHA256) {
		return nil, errors.New("delta metadata missing valid sha256")
	}
	if err := installer.ValidateVersion(m.Version); err != nil {
		return nil, fmt.Errorf("target version %q: %w", m.Version, err)
	}
	if err := installer.ValidateVersion(chosen.FromVersion); err != nil {
		return nil, fmt.Errorf("delta fromVersion %q: %w", chosen.FromVersion, err)
	}
	baseSHA, err := tree.HashInstalledDeltaBase(cfg.BundleDir, cfg.Bundle.Platform)
	if err != nil {
		return nil, fmt.Errorf("scan installed delta base: %w", err)
	}
	if baseSHA != chosen.FromTreeSHA256 {
		return nil, fmt.Errorf("installed delta base hash mismatch: got %s want %s", baseSHA, chosen.FromTreeSHA256)
	}
	if err := os.MkdirAll(cfg.Paths.StagedDir, 0o700); err != nil {
		return nil, err
	}
	finalDelta := filepath.Join(cfg.Paths.StagedDir, fmt.Sprintf("Zan-Delta-%s-from-%s-win32-x64.zdelta", m.Version, chosen.FromVersion))
	finalEnv := filepath.Join(cfg.Paths.StagedDir, fmt.Sprintf("Zan-Delta-%s-latest.json", m.Version))

	var existing state.PendingAppUpdate
	if err := state.ReadJSON(cfg.Paths.PendingFile, &existing); err == nil &&
		existing.Method == "installer" &&
		existing.Version == m.Version &&
		existing.DeltaFromVersion == chosen.FromVersion &&
		existing.InstallerSHA256 == chosen.SHA256 &&
		filepath.Clean(existing.StagedPath) == filepath.Clean(finalDelta) {
		if vErr := verifyStagedRegularFile(cfg.Paths.StagedDir, finalDelta, chosen.SHA256, chosen.Size); vErr == nil {
			if err := state.WriteFileAtomic(finalEnv, rawEnv, 0o600); err != nil {
				return nil, err
			}
			if filepath.Clean(existing.EnvelopePath) != filepath.Clean(finalEnv) || existing.Resume {
				existing.EnvelopePath = finalEnv
				existing.Resume = false
				if err := state.WriteJSONAtomic(cfg.Paths.PendingFile, existing); err != nil {
					return nil, err
				}
			}
			st := state.UpdateStatus{
				State:            "staged_app",
				AvailableVersion: m.Version,
				Layer:            "delta",
				DownloadedBytes:  chosen.Size,
				FullArchiveBytes: fullSize,
				Message:          fmt.Sprintf("Update %s ready · Click Update to install", m.Version),
			}
			writeStat(st)
			return &CheckResult{Status: st, Pending: &existing}, nil
		}
	}

	tmpDelta, err := downloadVerified(ctx, httpClient, baseURL, chosen.URL, chosen.SHA256, chosen.Size, cfg.AllowInsecureTestHTTP,
		downloadStatus(writeStat, m.Version, "delta", chosen.Size))
	if err != nil {
		return nil, fmt.Errorf("download delta: %w", err)
	}
	defer os.Remove(tmpDelta)

	if err := moveOrCopyFileAtomic(tmpDelta, finalDelta, 0o600); err != nil {
		return nil, err
	}
	if err := state.WriteFileAtomic(finalEnv, rawEnv, 0o600); err != nil {
		_ = os.Remove(finalDelta)
		return nil, err
	}
	pruneMachineStagedFiles(cfg.Paths.StagedDir, filepath.Base(finalDelta), filepath.Base(finalEnv))

	// Method stays "installer" so already-shipped Zan host binaries validate pending.json
	// without requiring an engine rebuild; DeltaFromVersion signals --delta to machine-apply.
	pending := state.PendingAppUpdate{
		Version:          m.Version,
		FromVersion:      cfg.Bundle.Version,
		DeltaFromVersion: chosen.FromVersion,
		EngineVersion:    m.EngineVersion,
		TreeSHA256:       plat.TreeSHA256,
		StagedPath:       finalDelta,
		InstallPath:      cfg.InstallRoot,
		Method:           "installer",
		InstallerSHA256:  chosen.SHA256,
		EnvelopePath:     finalEnv,
		DownloadedBytes:  chosen.Size,
		FullArchiveBytes: fullSize,
		ReadyAt:          now.Format(time.RFC3339),
	}
	if err := state.WriteJSONAtomic(cfg.Paths.PendingFile, pending); err != nil {
		return nil, err
	}
	st := state.UpdateStatus{
		State:            "staged_app",
		AvailableVersion: m.Version,
		Layer:            "delta",
		DownloadedBytes:  chosen.Size,
		FullArchiveBytes: fullSize,
		Message:          fmt.Sprintf("Update %s ready · Click Update to install", m.Version),
	}
	writeStat(st)
	return &CheckResult{Status: st, Pending: &pending}, nil
}

func stageMachineInstaller(
	ctx context.Context,
	httpClient *http.Client,
	baseURL string,
	cfg Config,
	m *manifest.Manifest,
	plat manifest.PlatformArtifact,
	rawEnv []byte,
	writeStat func(state.UpdateStatus),
	now time.Time,
	resume bool,
) (*CheckResult, error) {
	if plat.Installer.URL == "" || plat.Installer.SHA256 == "" || plat.Installer.Size <= 0 {
		return nil, errors.New("manifest missing win32-x64 installer artifact")
	}
	if err := os.MkdirAll(cfg.Paths.StagedDir, 0o700); err != nil {
		return nil, err
	}
	// Derive deterministic target paths strictly from StagedDir + verified m.Version
	// so neither fresh staging nor cache reuse ever writes to an arbitrary path from pending.json.
	finalExe := filepath.Join(cfg.Paths.StagedDir, fmt.Sprintf("Zan-Setup-%s-win32-x64.exe", m.Version))
	finalEnv := filepath.Join(cfg.Paths.StagedDir, fmt.Sprintf("Zan-Setup-%s-latest.json", m.Version))

	var existing state.PendingAppUpdate
	if err := state.ReadJSON(cfg.Paths.PendingFile, &existing); err == nil &&
		existing.Method == "installer" &&
		existing.Version == m.Version &&
		existing.InstallerSHA256 == plat.Installer.SHA256 &&
		filepath.Clean(existing.StagedPath) == filepath.Clean(finalExe) {
		if vErr := verifyStagedRegularFile(cfg.Paths.StagedDir, finalExe, plat.Installer.SHA256, plat.Installer.Size); vErr == nil {
			if err := state.WriteFileAtomic(finalEnv, rawEnv, 0o600); err != nil {
				return nil, err
			}
			if filepath.Clean(existing.EnvelopePath) != filepath.Clean(finalEnv) || existing.Resume != resume {
				existing.EnvelopePath = finalEnv
				existing.Resume = resume
				if err := state.WriteJSONAtomic(cfg.Paths.PendingFile, existing); err != nil {
					return nil, err
				}
			}
			st := state.UpdateStatus{
				State:            "staged_app",
				AvailableVersion: m.Version,
				Layer:            "full",
				DownloadedBytes:  plat.Installer.Size,
				FullArchiveBytes: plat.Installer.Size,
				Message:          fmt.Sprintf("Update %s ready · Click Update to install", m.Version),
			}
			writeStat(st)
			return &CheckResult{Status: st, Pending: &existing}, nil
		}
	}

	tmpExe, err := downloadVerified(ctx, httpClient, baseURL, plat.Installer.URL, plat.Installer.SHA256, plat.Installer.Size, cfg.AllowInsecureTestHTTP,
		downloadStatus(writeStat, m.Version, "full", plat.Installer.Size))
	if err != nil {
		return nil, err
	}
	defer os.Remove(tmpExe)

	if err := moveOrCopyFileAtomic(tmpExe, finalExe, 0o600); err != nil {
		return nil, err
	}
	if err := state.WriteFileAtomic(finalEnv, rawEnv, 0o600); err != nil {
		_ = os.Remove(finalExe)
		return nil, err
	}
	pruneMachineStagedFiles(cfg.Paths.StagedDir, filepath.Base(finalExe), filepath.Base(finalEnv))

	pending := state.PendingAppUpdate{
		Resume:           resume,
		Version:          m.Version,
		FromVersion:      cfg.Bundle.Version,
		EngineVersion:    m.EngineVersion,
		TreeSHA256:       plat.TreeSHA256,
		StagedPath:       finalExe,
		InstallPath:      cfg.InstallRoot,
		Method:           "installer",
		InstallerSHA256:  plat.Installer.SHA256,
		EnvelopePath:     finalEnv,
		DownloadedBytes:  plat.Installer.Size,
		FullArchiveBytes: plat.Installer.Size,
		ReadyAt:          now.Format(time.RFC3339),
	}
	if err := state.WriteJSONAtomic(cfg.Paths.PendingFile, pending); err != nil {
		return nil, err
	}
	st := state.UpdateStatus{
		State:            "staged_app",
		AvailableVersion: m.Version,
		Layer:            "full",
		DownloadedBytes:  plat.Installer.Size,
		FullArchiveBytes: plat.Installer.Size,
		Message:          fmt.Sprintf("Update %s ready · Click Update to install", m.Version),
	}
	writeStat(st)
	return &CheckResult{Status: st, Pending: &pending}, nil
}

func moveOrCopyFileAtomic(src, dst string, perm os.FileMode) error {
	if err := os.Rename(src, dst); err == nil {
		_ = os.Chmod(dst, perm)
		return nil
	}
	in, err := os.Open(src)
	if err != nil {
		return err
	}
	defer in.Close()
	tmp, err := os.CreateTemp(filepath.Dir(dst), ".tmp-setup-*")
	if err != nil {
		return err
	}
	tmpName, ok := tmp.Name(), false
	defer func() {
		if !ok {
			_ = tmp.Close()
			_ = os.Remove(tmpName)
		}
	}()
	if _, err := io.Copy(tmp, in); err != nil {
		return err
	}
	if err := tmp.Chmod(perm); err != nil {
		return err
	}
	if err := tmp.Sync(); err != nil {
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, dst); err != nil {
		return err
	}
	ok = true
	return nil
}

func stageLayerA(
	ctx context.Context,
	httpClient *http.Client,
	baseURL string,
	cfg Config,
	m *manifest.Manifest,
	plat manifest.PlatformArtifact,
	writeStat func(state.UpdateStatus),
	now time.Time,
) (*CheckResult, error) {
	tmpFile, err := downloadVerified(ctx, httpClient, baseURL, m.Shell.URL, m.Shell.SHA256, m.Shell.Size, cfg.AllowInsecureTestHTTP,
		downloadStatus(writeStat, m.Version, "shell", m.Shell.Size))
	if err != nil {
		st := state.UpdateStatus{State: "error", AvailableVersion: m.Version, Message: fmt.Sprintf("shell download failed: %v", err)}
		writeStat(st)
		return &CheckResult{Status: st}, err
	}
	defer os.Remove(tmpFile)

	if err := os.MkdirAll(cfg.Paths.ShellVersions, 0o700); err != nil {
		return nil, err
	}
	stageDir, err := os.MkdirTemp(cfg.Paths.ShellVersions, ".stage-"+m.Version+"-")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(stageDir)

	if err := tree.ExtractShellTarGz(tmpFile, stageDir); err != nil {
		return nil, fmt.Errorf("extract shell update: %w", err)
	}

	finalDir := filepath.Join(cfg.Paths.ShellVersions, m.Version)
	_ = os.RemoveAll(finalDir)
	if err := os.Rename(stageDir, finalDir); err != nil {
		return nil, err
	}

	active := state.ShellActive{
		Version:       m.Version,
		EngineVersion: m.Shell.EngineVersion,
		SHA256:        m.Shell.SHA256,
		PendingVerify: true,
		BootFailures:  0,
		InstalledAt:   now.Format(time.RFC3339),
	}
	if err := state.WriteJSONAtomic(cfg.Paths.ShellActiveFile, active); err != nil {
		return nil, err
	}

	st := state.UpdateStatus{
		State:            "staged_shell",
		AvailableVersion: m.Version,
		Layer:            "shell",
		DownloadedBytes:  m.Shell.Size,
		FullArchiveBytes: plat.Archive.Size,
		Message:          fmt.Sprintf("Update %s ready (shell delta %d KB) · Quit and reopen Zan", m.Version, (m.Shell.Size+1023)/1024),
	}
	writeStat(st)
	return &CheckResult{Status: st}, nil
}

func stageLayerB(
	ctx context.Context,
	httpClient *http.Client,
	baseURL string,
	cfg Config,
	m *manifest.Manifest,
	plat manifest.PlatformArtifact,
	writeStat func(state.UpdateStatus),
	now time.Time,
) (*CheckResult, error) {
	runningBundlePath := ""
	if cfg.RunningBundleDir != "" && !state.SamePath(cfg.RunningBundleDir, cfg.InstallRoot) {
		runningBundlePath = cfg.RunningBundleDir
	}

	// Skip if already staged for this exact version, treeSha256, and installation root.
	var existing state.PendingAppUpdate
	if err := state.ReadJSON(cfg.Paths.PendingFile, &existing); err == nil &&
		existing.Version == m.Version &&
		existing.TreeSHA256 == plat.TreeSHA256 &&
		state.SamePath(existing.InstallPath, cfg.InstallRoot) {
		if _, err := os.Stat(existing.StagedPath); err == nil {
			if existing.RunningBundlePath != runningBundlePath {
				if existing.RunningBundlePath != "" && !state.SamePath(existing.RunningBundlePath, runningBundlePath) {
					existing.ExtraRunningPaths = append(existing.ExtraRunningPaths, existing.RunningBundlePath)
				}
				existing.RunningBundlePath = runningBundlePath
				if err := state.WriteJSONAtomic(cfg.Paths.PendingFile, existing); err != nil {
					return nil, err
				}
			}
			st := state.UpdateStatus{
				State:            "staged_app",
				AvailableVersion: m.Version,
				Layer:            existing.Method,
				DownloadedBytes:  existing.DownloadedBytes,
				FullArchiveBytes: existing.FullArchiveBytes,
				Message:          fmt.Sprintf("Update %s ready · Quit and reopen Zan", m.Version),
			}
			writeStat(st)
			return &CheckResult{Status: st, Pending: &existing}, nil
		}
	}

	if cfg.CheckInstallWritable != nil {
		if err := cfg.CheckInstallWritable(); err != nil {
			stState := "permission_required"
			if strings.Contains(err.Error(), "read-only") || strings.Contains(err.Error(), "translocated") {
				stState = "readonly_install"
			}
			st := state.UpdateStatus{
				State:            stState,
				AvailableVersion: m.Version,
				Message:          err.Error(),
			}
			writeStat(st)
			return &CheckResult{Status: st}, err
		}
	}

	// Determine staging root (Windows installed mode stages inside INSTDIR\.staging-app-<ver>\
	// so ACL + atomic rename stay on the same NTFS volume).
	var stageParent string
	stageInInstallRoot := cfg.Bundle.Platform == "win32-x64" && cfg.ActivateWindowsApp != nil && cfg.InstallRoot != ""
	if stageInInstallRoot {
		stageParent = cfg.InstallRoot
	} else {
		stageParent = cfg.Paths.StagedDir
	}
	if err := os.MkdirAll(stageParent, 0o700); err != nil {
		return nil, err
	}
	stagedDir, err := os.MkdirTemp(stageParent, ".staging-app-"+m.Version+"-")
	if err != nil {
		return nil, err
	}
	// P1-3: MkdirTemp creates 0700; set 0755 so swapped /Applications/Zan.app is readable by all local users.
	if err := os.Chmod(stagedDir, 0o755); err != nil {
		_ = os.RemoveAll(stagedDir)
		return nil, err
	}
	var stageLock *state.FileLock
	stageLockPath := stagedDir + ".lock"
	if stageInInstallRoot {
		var ok bool
		stageLock, ok, err = state.TryLock(stageLockPath)
		if err != nil || !ok {
			_ = os.RemoveAll(stagedDir)
			return nil, fmt.Errorf("lock staging dir: %w", err)
		}
		rootLock, okRoot, errRoot := state.TryLock(filepath.Join(cfg.InstallRoot, ".install.lock"))
		if errRoot != nil || !okRoot {
			stageLock.Unlock()
			_ = os.Remove(stageLockPath)
			_ = os.RemoveAll(stagedDir)
			if errRoot != nil {
				return nil, fmt.Errorf("acquire install root lock: %w", errRoot)
			}
			return nil, errors.New("another Zan installation or update is in progress")
		}
		recErr := installer.RecordOwnedStagingDir(cfg.InstallRoot, filepath.Base(stagedDir))
		rootLock.Unlock()
		if recErr != nil {
			stageLock.Unlock()
			_ = os.Remove(stageLockPath)
			_ = os.RemoveAll(stagedDir)
			return nil, fmt.Errorf("record staging ownership: %w", recErr)
		}
	}
	keepStaged := false
	defer func() {
		if !keepStaged {
			if stageInInstallRoot {
				// Only remove stagedDir while holding the install-root lock so
				// directory removal and manifest unregistration stay consistent.
				// If root lock remains contended past the bounded wait, keep
				// stagedDir on disk (still registered) for subsequent cleanup.
				var rootLock *state.FileLock
				deadline := time.Now().Add(600 * time.Millisecond)
				for {
					lk, ok, err := state.TryLock(filepath.Join(cfg.InstallRoot, ".install.lock"))
					if err == nil && ok {
						rootLock = lk
						break
					}
					if time.Now().After(deadline) {
						break
					}
					time.Sleep(25 * time.Millisecond)
				}
				if rootLock != nil {
					base := filepath.Base(stagedDir)
					// Unrecord ownership BEFORE deleting stagedDir so a disk-full
					// marker write failure keeps stagedDir on disk & retryable
					// instead of leaving a dangling ownership entry.
					if unrecErr := installer.UnrecordOwnedStagingDir(cfg.InstallRoot, base); unrecErr == nil {
						if remErr := os.RemoveAll(stagedDir); remErr != nil {
							_ = installer.RecordOwnedStagingDir(cfg.InstallRoot, base)
						}
					}
					rootLock.Unlock()
				}
			} else {
				_ = os.RemoveAll(stagedDir)
			}
		}
		if stageLock != nil {
			stageLock.Unlock()
			_ = os.Remove(stageLockPath)
		}
	}()

	usedMethod := "delta"
	downloadedBytes, fallback := stageDelta(ctx, httpClient, baseURL, cfg, m.Version, plat, stagedDir, writeStat)
	if fallback != nil {
		recordDeltaFallback(cfg, m.Version, now, fallback)
		// A failed apply may have left a partial target.
		if err := os.RemoveAll(stagedDir); err != nil {
			return nil, err
		}
		if err := os.Mkdir(stagedDir, 0o755); err != nil {
			return nil, err
		}
		archTmp, dlErr := downloadVerified(ctx, httpClient, baseURL, plat.Archive.URL, plat.Archive.SHA256, plat.Archive.Size, cfg.AllowInsecureTestHTTP,
			downloadStatus(writeStat, m.Version, "full", plat.Archive.Size))
		if dlErr != nil {
			st := state.UpdateStatus{State: "error", AvailableVersion: m.Version, Message: fmt.Sprintf("archive download failed: %v", dlErr)}
			writeStat(st)
			return &CheckResult{Status: st}, dlErr
		}
		writeStat(state.UpdateStatus{State: "installing", AvailableVersion: m.Version, Layer: "full"})
		var extErr error
		if strings.HasSuffix(plat.Archive.URL, ".tar.gz") {
			extErr = ExtractTarGzBundle(archTmp, stagedDir)
		} else if strings.HasSuffix(plat.Archive.URL, ".zip") {
			extErr = ExtractZipBundle(archTmp, stagedDir)
		} else {
			extErr = fmt.Errorf("unsupported archive format: %s", plat.Archive.URL)
		}
		_ = os.Remove(archTmp)
		if extErr != nil {
			return nil, fmt.Errorf("extract full archive: %w", extErr)
		}
		if plat.TreeSHA256 != "" {
			gotTree, err := tree.HashDirForPlatform(stagedDir, cfg.Bundle.Platform)
			if err != nil {
				return nil, err
			}
			if gotTree != plat.TreeSHA256 {
				return nil, fmt.Errorf("full archive treeSha256 mismatch: got %s want %s", gotTree, plat.TreeSHA256)
			}
		}
		usedMethod = "full"
		downloadedBytes = plat.Archive.Size
	}
	_ = os.Chmod(stagedDir, 0o755)

	// Platform-specific verification (macOS codesign --verify --deep --strict + TeamID).
	if cfg.VerifyStagedApp != nil {
		if err := cfg.VerifyStagedApp(stagedDir, plat.TreeSHA256); err != nil {
			return nil, err
		}
	}

	// Windows versioned directory mode: promote INSTDIR\app-<ver>\ + current.json immediately!
	if cfg.ActivateWindowsApp != nil {
		if err := cfg.ActivateWindowsApp(stagedDir, m.Version, plat.TreeSHA256); err != nil {
			return nil, err
		}
		keepStaged = true
		st := state.UpdateStatus{
			State:            "staged_app",
			AvailableVersion: m.Version,
			Layer:            usedMethod,
			DownloadedBytes:  downloadedBytes,
			FullArchiveBytes: plat.Archive.Size,
			Message:          fmt.Sprintf("Update %s ready · Quit and reopen Zan", m.Version),
		}
		writeStat(st)
		return &CheckResult{Status: st}, nil
	}

	// macOS: move stagedDir to deterministic path under UserData/updates/staged/<ver>/Zan.app
	// and write pending.json for exit-time RENAME_SWAP.
	finalStage := filepath.Join(cfg.Paths.StagedDir, m.Version, "Zan.app")
	if err := os.MkdirAll(filepath.Dir(finalStage), 0o700); err != nil {
		return nil, err
	}
	_ = os.RemoveAll(finalStage)
	if err := os.Rename(stagedDir, finalStage); err != nil {
		return nil, err
	}
	keepStaged = true

	pending := state.PendingAppUpdate{
		Version:           m.Version,
		FromVersion:       cfg.Bundle.Version,
		EngineVersion:     m.EngineVersion,
		TreeSHA256:        plat.TreeSHA256,
		StagedPath:        finalStage,
		InstallPath:       cfg.InstallRoot,
		RunningBundlePath: runningBundlePath,
		Method:            usedMethod,
		DownloadedBytes:   downloadedBytes,
		FullArchiveBytes:  plat.Archive.Size,
		ReadyAt:           now.Format(time.RFC3339),
	}
	if err := state.WriteJSONAtomic(cfg.Paths.PendingFile, pending); err != nil {
		return nil, err
	}

	st := state.UpdateStatus{
		State:            "staged_app",
		AvailableVersion: m.Version,
		Layer:            usedMethod,
		DownloadedBytes:  downloadedBytes,
		FullArchiveBytes: plat.Archive.Size,
		Message:          fmt.Sprintf("Update %s ready · Quit and reopen Zan", m.Version),
	}
	writeStat(st)
	return &CheckResult{Status: st, Pending: &pending}, nil
}

func stageDelta(ctx context.Context, httpClient *http.Client, baseURL string, cfg Config, version string,
	plat manifest.PlatformArtifact, stagedDir string, writeStat func(state.UpdateStatus)) (int64, error) {
	chosen, err := findEligibleDelta(plat, cfg.Bundle.Version)
	if err != nil {
		return 0, err
	}
	baseSHA, err := tree.HashInstalledDeltaBase(cfg.BundleDir, cfg.Bundle.Platform)
	if err != nil {
		return 0, fmt.Errorf("scan installed delta base: %w", err)
	}
	if baseSHA != chosen.FromTreeSHA256 {
		return 0, fmt.Errorf("installed delta base hash mismatch: got %s want %s", baseSHA, chosen.FromTreeSHA256)
	}
	tmp, err := downloadVerified(ctx, httpClient, baseURL, chosen.URL, chosen.SHA256, chosen.Size, cfg.AllowInsecureTestHTTP,
		downloadStatus(writeStat, version, "delta", chosen.Size))
	if err != nil {
		return 0, fmt.Errorf("download delta: %w", err)
	}
	defer os.Remove(tmp)
	writeStat(state.UpdateStatus{State: "installing", AvailableVersion: version, Layer: "delta"})
	if _, err := delta.ApplyDelta(cfg.BundleDir, tmp, stagedDir, plat.TreeSHA256); err != nil {
		return 0, fmt.Errorf("apply delta: %w", err)
	}
	return chosen.Size, nil
}

func findEligibleDelta(plat manifest.PlatformArtifact, fromBundleVersion string) (*manifest.DeltaArtifact, error) {
	return findEligibleDeltaForSize(plat, fromBundleVersion, plat.Archive.Size)
}

func findEligibleDeltaForSize(plat manifest.PlatformArtifact, fromBundleVersion string, fullSize int64) (*manifest.DeltaArtifact, error) {
	if fullSize <= 0 {
		return nil, errors.New("missing full artifact size")
	}
	maxDeltaBytes := (fullSize * DeltaFallbackRatioPct) / 100
	reason := fmt.Errorf("no delta from %s", fromBundleVersion)
	for i := range plat.Deltas {
		d := &plat.Deltas[i]
		if !platform.SameVersion(d.FromVersion, fromBundleVersion) {
			continue
		}
		if d.Format != delta.DeltaFormatV1 {
			reason = fmt.Errorf("unsupported delta format %q", d.Format)
			continue
		}
		if d.Size <= 0 {
			reason = fmt.Errorf("invalid delta size %d", d.Size)
			continue
		}
		if d.Size >= maxDeltaBytes {
			reason = fmt.Errorf("delta size %d reaches fallback threshold %d", d.Size, maxDeltaBytes)
			continue
		}
		return d, nil
	}
	return nil, reason
}

func newSafeHTTPClient(allowInsecureTestHTTP bool) *http.Client {
	return &http.Client{
		Transport: updateTransport(),
		CheckRedirect: func(req *http.Request, via []*http.Request) error {
			if len(via) >= 3 {
				return errors.New("too many redirects")
			}
			orig := via[0].URL
			if !allowInsecureTestHTTP && req.URL.Scheme != "https" {
				return errors.New("refusing redirect to non-HTTPS URL")
			}
			if req.URL.Host != orig.Host {
				return fmt.Errorf("refusing cross-host redirect %s -> %s", orig.Host, req.URL.Host)
			}
			return nil
		},
	}
}

func fetchLatestEnvelope(ctx context.Context, httpClient *http.Client, baseURLs []string, allowInsecure bool) ([]byte, string, error) {
	var lastErr error
	for _, rawBase := range baseURLs {
		base := strings.TrimRight(rawBase, "/")
		var body []byte
		lastErr = retryTransfer(ctx, func() error {
			resp, err := getReleaseFile(ctx, httpClient, base, "latest.json", allowInsecure, 0, "")
			if err != nil {
				return err
			}
			defer resp.Body.Close()
			body, err = io.ReadAll(io.LimitReader(resp.Body, maxManifestHTTPBytes+1))
			if err != nil {
				return transferError("read", "latest.json", err)
			}
			if len(body) > maxManifestHTTPBytes {
				return errors.New("latest.json exceeds maximum allowed size")
			}
			return nil
		})
		if lastErr != nil {
			if ctx.Err() != nil {
				break
			}
			continue
		}
		return body, base, nil
	}
	if lastErr == nil {
		lastErr = errors.New("no release base URLs configured")
	}
	return nil, "", lastErr
}

// isProgressState reports whether a status state says the updater is still working.
func isProgressState(s string) bool {
	return s == "checking" || s == "downloading" || s == "installing"
}

// progressInterval bounds how often a download rewrites the status file.
const progressInterval = 250 * time.Millisecond

// progressWriter counts bytes as they are written and reports the running total, at most once
// per progressInterval.
type progressWriter struct {
	done, reported, total int64
	last                  time.Time
	report                func(done int64)
}

func (p *progressWriter) Write(b []byte) (int, error) {
	p.done += int64(len(b))
	if p.report == nil || p.done <= p.reported || p.done > p.total {
		return len(b), nil
	}
	if now := time.Now(); now.Sub(p.last) >= progressInterval {
		p.reported = p.done
		p.last = now
		p.report(p.done)
	}
	return len(b), nil
}

// downloadStatus tells the status file that `total` bytes of `layer` ("shell", "delta", "full")
// for version `ver` are being downloaded: once at 0 bytes now, then as onProgress is called.
func downloadStatus(writeStat func(state.UpdateStatus), ver, layer string, total int64) func(done int64) {
	report := func(done int64) {
		writeStat(state.UpdateStatus{State: "downloading", AvailableVersion: ver, Layer: layer, DownloadedBytes: done, TotalBytes: total})
	}
	report(0)
	return report
}

// RFC 9110 entity-tag without the weak prefix, as required by If-Range.
var strongETag = regexp.MustCompile(`^"[!#-~\x80-\xff]*"$`)

func downloadVerified(ctx context.Context, httpClient *http.Client, baseURL, relPath, expectedSHA string, expectedSize int64, allowInsecure bool, onProgress func(done int64)) (string, error) {
	if err := manifest.ValidateRelativeURL(relPath); err != nil {
		return "", errors.New("invalid release path")
	}
	if expectedSize < 0 || expectedSize == math.MaxInt64 {
		return "", errors.New("invalid download size")
	}

	tmp, err := os.CreateTemp("", "zan-dl-*")
	if err != nil {
		return "", err
	}
	tmpPath := tmp.Name()
	cleanup := true
	defer func() {
		tmp.Close()
		if cleanup {
			_ = os.Remove(tmpPath)
		}
	}()

	h := sha256.New()
	progress := &progressWriter{last: time.Now(), report: onProgress, total: expectedSize}
	var etag string
	err = retryTransfer(ctx, func() error {
		resp, err := getReleaseFile(ctx, httpClient, baseURL, relPath, allowInsecure, progress.done, etag)
		if err != nil {
			return err
		}
		defer resp.Body.Close()
		if resp.StatusCode == http.StatusPartialContent {
			// We always request the entire remaining suffix. Reject ambiguous,
			// shifted or wrong-sized responses before appending a single byte.
			want := fmt.Sprintf("bytes %d-%d/%d", progress.done, expectedSize-1, expectedSize)
			if ranges := resp.Header.Values("Content-Range"); len(ranges) != 1 || ranges[0] != want {
				return fmt.Errorf("invalid Content-Range for %s", relPath)
			}
		} else {
			if progress.done != 0 {
				// Range ignored or If-Range no longer matches. Keep the last
				// reported high-water mark while replaying the prefix.
				if err := tmp.Truncate(0); err != nil {
					return err
				}
				if _, err := tmp.Seek(0, io.SeekStart); err != nil {
					return err
				}
				h.Reset()
				progress.done = 0
			}
			etag = resp.Header.Get("ETag")
			if !strongETag.MatchString(etag) {
				etag = ""
			}
		}

		remaining := expectedSize - progress.done
		_, err = io.Copy(io.MultiWriter(tmp, h, progress), io.LimitReader(resp.Body, remaining+1))
		if progress.done > expectedSize {
			return fmt.Errorf("download size mismatch for %s: got %d want %d", relPath, progress.done, expectedSize)
		}
		if err != nil {
			var disk *os.PathError
			if errors.As(err, &disk) || errors.Is(err, io.ErrShortWrite) {
				return fmt.Errorf("write %s failed", relPath)
			}
			if progress.done == expectedSize {
				return fmt.Errorf("transfer %s: %s", relPath, classifyTransportError(err))
			}
			return transferError("transfer", relPath, err)
		}
		if progress.done != expectedSize {
			return transient{fmt.Errorf("download size mismatch for %s: got %d want %d", relPath, progress.done, expectedSize)}
		}
		return nil
	})
	if err != nil {
		return "", err
	}
	gotSHA := hex.EncodeToString(h.Sum(nil))
	if gotSHA != expectedSHA {
		return "", fmt.Errorf("download sha256 mismatch for %s: got %s want %s", relPath, gotSHA, expectedSHA)
	}
	if err := tmp.Close(); err != nil {
		return "", err
	}
	cleanup = false
	return tmpPath, nil
}

func validateBaseURL(raw string, allowInsecure bool) error {
	u, err := url.Parse(raw)
	if err != nil || u.Host == "" {
		return errors.New("invalid base URL")
	}
	if !allowInsecure && u.Scheme != "https" {
		return errors.New("refusing non-HTTPS base URL")
	}
	return nil
}

// dropPendingOf removes a staged installer of version, which a conflict turned
// into an offer machine-apply would refuse. The caller holds the check lock.
func dropPendingOf(p state.Paths, version string) {
	var pending state.PendingAppUpdate
	if err := state.ReadJSON(p.PendingFile, &pending); err != nil || pending.Method != "installer" || pending.Version != version {
		return
	}
	_ = os.Remove(p.PendingFile)
}
