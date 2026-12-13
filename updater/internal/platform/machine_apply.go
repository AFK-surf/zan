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

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
)

const (
	MaxEnvelopeBytes         = 2 * 1024 * 1024
	MaxWatermarkBytes        = 64 * 1024
	MaxMachineInstallerBytes = 512 * 1024 * 1024
)

var (
	ErrUACCancelled      = errors.New("administrator approval was cancelled")
	ErrNotElevated       = errors.New("machine-apply requires administrator privileges")
	ErrMachineUpdateBusy = errors.New("another Zan machine update is already in progress")
	ErrInvalidCandidate  = errors.New("invalid or unsafe candidate installer")
	ErrCorruptWatermark  = errors.New("machine watermark is corrupt (refusing to reset)")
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
	CandidateDeltaPath     string
	PinnedKeys             []keys.PinnedKey
	Now                    func() time.Time
	IsAdmin                func() bool
	PrepareMachineDir      func() error
	AcquireMachineLock     func() (func(), error)
	ReadWatermarkFile      func(path string, maxBytes int64) ([]byte, error)
	WriteWatermarkFile     func(path string, data []byte) error
	CreatePrivateDir       func() (string, error)
	VerifySignedExe        func(exePath string) error
	ExecSetup              func(exePath string, args []string) (int, error)
	ApplyMachineDelta      func(req MachineDeltaRequest) error
	// TryInstallLock takes, without waiting, the lock Setup itself holds while it
	// installs (Global\ZanMachineInstallerLock). machine-apply holds it only to
	// read the root, never while Setup runs; nil means no other installer exists.
	TryInstallLock func() (release func(), ok bool, err error)
	// Sleep waits between the tries of the post-Setup record (time.Sleep when nil).
	Sleep func(time.Duration)
}

// postSetupRecordTries spread the post-Setup record over about two seconds: a
// Setup or uninstall started by hand holds the installer lock for its whole run,
// but a brief hold (another updater reading the root) should not cost the record.
var postSetupRecordTries = []time.Duration{50, 100, 150, 200, 250, 300, 400, 550}

// ErrMachineInstallConflict is a candidate whose Setup could overwrite a newer
// or a different installation; Setup refuses the same case with this code.
var ErrMachineInstallConflict = errors.New("installed state conflicts with candidate")

const MachineConflictExitCode = 17

// withInstallLock runs fn while holding the installer lock, taken without
// waiting; a busy lock is ErrMachineUpdateBusy and fn does not run.
func withInstallLock(cfg MachineApplyConfig, fn func() error) error {
	if cfg.TryInstallLock != nil {
		release, ok, err := cfg.TryInstallLock()
		if err != nil {
			return err
		}
		if !ok {
			return fmt.Errorf("%w: Zan Setup is running", ErrMachineUpdateBusy)
		}
		defer release()
	}
	return fn()
}

func lockedExitCode(err error) int {
	switch {
	case err == nil:
		return 0
	case errors.Is(err, ErrMachineUpdateBusy):
		return 4
	case errors.Is(err, ErrMachineInstallConflict):
		return MachineConflictExitCode
	}
	return 1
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

func parseMachineWatermark(raw []byte) (MachineWatermark, error) {
	var zero, wm MachineWatermark
	trimmed := bytes.TrimSpace(raw)
	if len(trimmed) == 0 || bytes.Equal(trimmed, []byte("null")) || bytes.Equal(trimmed, []byte("{}")) {
		return zero, fmt.Errorf("%w: empty or null watermark", ErrCorruptWatermark)
	}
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

func loadMachineWatermark(path string, reader func(string, int64) ([]byte, error)) (MachineWatermark, error) {
	var zero MachineWatermark
	if path == "" {
		return zero, nil
	}
	if reader == nil {
		reader = readAdminProtectedFile
	}
	raw, err := reader(path, MaxWatermarkBytes)
	if err != nil {
		if errors.Is(err, os.ErrNotExist) {
			return zero, nil
		}
		return zero, fmt.Errorf("%w: %v", ErrCorruptWatermark, err)
	}
	return parseMachineWatermark(raw)
}

func saveMachineWatermark(path string, wm MachineWatermark, writer func(string, []byte) error) error {
	if path == "" {
		return nil
	}
	data, err := json.MarshalIndent(wm, "", "  ")
	if err != nil {
		return err
	}
	if writer == nil {
		writer = writeAdminProtectedFileAtomic
	}
	return writer(path, append(data, '\n'))
}

// ValidateStagedInstallerCandidate verifies that installerPath is a regular,
// local-disk, non-reparse file strictly contained within stagedDir whose exact
// byte length and SHA-256 match expectedSize and expectedSHA.
func ValidateStagedInstallerCandidate(stagedDir, installerPath, expectedSHA string, expectedSize int64) error {
	if stagedDir == "" || installerPath == "" {
		return fmt.Errorf("%w: empty path", ErrInvalidCandidate)
	}
	if expectedSize <= 0 || expectedSize > MaxMachineInstallerBytes || !isHexSHA256(expectedSHA) {
		return fmt.Errorf("%w: invalid size (%d) or sha256", ErrInvalidCandidate, expectedSize)
	}
	cleanPath := filepath.Clean(installerPath)
	rel, err := filepath.Rel(filepath.Clean(stagedDir), cleanPath)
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
// 1) checks admin, 2) pre-validates & handle-opens local inputs and verifies Ed25519
// signature BEFORE creating any machine directory, 3) prepares admin-only ProgramData
// dir & acquires exclusive file lock, 4) re-verifies against handle-checked watermark,
// 5) copies into an admin-only private dir verifying exact size+SHA-256, and runs Setup /S.
func RunMachineApply(cfg MachineApplyConfig) (int, error) {
	if cfg.IsAdmin == nil || !cfg.IsAdmin() {
		return 5, ErrNotElevated
	}
	pinned := cfg.PinnedKeys
	if len(pinned) == 0 {
		var err error
		if pinned, err = keys.DefaultKeys(); err != nil {
			return 1, err
		}
	}
	nowFn := cfg.Now
	if nowFn == nil {
		nowFn = time.Now
	}
	now := nowFn().UTC()

	isDelta := cfg.CandidateDeltaPath != ""
	if (cfg.CandidateInstallerPath == "") == (cfg.CandidateDeltaPath == "") {
		return 1, fmt.Errorf("%w: must specify exactly one of installer or delta candidate", ErrInvalidCandidate)
	}
	candPath := cfg.CandidateInstallerPath
	if isDelta {
		candPath = cfg.CandidateDeltaPath
	}

	// Validate & handle-open both untrusted inputs BEFORE creating any machine directory or lock.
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
	if _, err := manifest.VerifyEnvelope(rawEnv, pinned, manifest.Watermark{}, now); err != nil {
		return 1, fmt.Errorf("verify signed manifest: %w", err)
	}

	candFile, err := openLocalRegularFile(candPath)
	if err != nil {
		return 1, fmt.Errorf("candidate payload: %w", err)
	}
	defer candFile.Close()

	if cfg.PrepareMachineDir != nil {
		if err := cfg.PrepareMachineDir(); err != nil {
			return 1, fmt.Errorf("prepare machine updater directory: %w", err)
		}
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

	mwm, err := loadMachineWatermark(cfg.WatermarkPath, cfg.ReadWatermarkFile)
	if err != nil {
		return 1, err
	}

	wm := manifest.Watermark{HighWaterVersion: mwm.HighWaterVersion, RevokedKeyIds: make(map[string]bool, len(mwm.RevokedKeyIds))}
	if mwm.HighWaterPublishedAt != "" {
		if wm.HighWaterPublishedAt, err = time.Parse(time.RFC3339, mwm.HighWaterPublishedAt); err != nil {
			return 1, fmt.Errorf("%w: %v", ErrCorruptWatermark, err)
		}
	}
	for _, id := range mwm.RevokedKeyIds {
		wm.RevokedKeyIds[id] = true
	}
	vr, err := manifest.VerifyEnvelope(rawEnv, pinned, wm, now)
	if err != nil {
		return 1, fmt.Errorf("verify signed manifest: %w", err)
	}

	// Persist any newly root-authorized revocations immediately, independent of pause or Setup outcome.
	mergedRevoked := make([]string, 0, len(vr.MergedRevoked))
	for id := range vr.MergedRevoked {
		mergedRevoked = append(mergedRevoked, id)
	}
	slices.Sort(mergedRevoked)
	if cfg.WatermarkPath != "" && !slices.Equal(mergedRevoked, sortedCopy(mwm.RevokedKeyIds)) {
		revWM := MachineWatermark{HighWaterVersion: mwm.HighWaterVersion, HighWaterPublishedAt: mwm.HighWaterPublishedAt, RevokedKeyIds: mergedRevoked}
		if err := saveMachineWatermark(cfg.WatermarkPath, revWM, cfg.WriteWatermarkFile); err != nil {
			return 1, fmt.Errorf("persist root key revocations: %w", err)
		}
	}

	m := vr.Manifest
	if m.Paused {
		return 1, errors.New("manifest is paused")
	}
	plat, ok := m.Platforms["win32-x64"]
	if !ok {
		return 1, errors.New("manifest missing win32-x64 platform")
	}

	recordWatermark := func() error {
		if cfg.WatermarkPath == "" {
			return nil
		}
		nextWM := MachineWatermark{HighWaterVersion: m.Version, HighWaterPublishedAt: vr.PublishedAt.Format(time.RFC3339), RevokedKeyIds: mergedRevoked}
		if err := saveMachineWatermark(cfg.WatermarkPath, nextWM, cfg.WriteWatermarkFile); err != nil {
			return fmt.Errorf("persist machine watermark: %w", err)
		}
		return nil
	}
	// recordIfComplete is the last check, and the watermark write, in one hold of
	// the installer lock: nothing can change the root between the two.
	recordIfComplete := func() error {
		return withInstallLock(cfg, func() error { return recordIfCompleteLocked(cfg, m.Version, recordWatermark) })
	}

	if isDelta {
		return runMachineDeltaApply(cfg, candFile, m, plat, mwm.HighWaterVersion, recordWatermark)
	}

	if plat.Installer.Size <= 0 || plat.Installer.Size > MaxMachineInstallerBytes || !isHexSHA256(plat.Installer.SHA256) {
		return 1, fmt.Errorf("%w: manifest installer size/sha256 invalid", ErrInvalidCandidate)
	}

	// check: what the root holds, read under the installer lock.
	var action MachineApplyAction
	var row string
	var classifyErr error
	err = withInstallLock(cfg, func() error {
		action, row, classifyErr = ClassifyMachineApply(ReadMachineInstallState(cfg.InstallRoot), m.Version, plat.Installer.SHA256, mwm.HighWaterVersion)
		if action == MachineApplyReceipt {
			// Installed already (a Setup that finished after its caller gave up, or run by hand).
			return recordIfCompleteLocked(cfg, m.Version, recordWatermark)
		}
		return nil
	})
	if err != nil {
		return lockedExitCode(err), err
	}
	switch action {
	case MachineApplyRefuse:
		return MachineConflictExitCode, fmt.Errorf("%w (%s): %v", ErrMachineInstallConflict, row, classifyErr)
	case MachineApplyReceipt:
		return 0, nil
	}
	if cfg.CreatePrivateDir == nil || cfg.ExecSetup == nil {
		return 1, errors.New("CreatePrivateDir and ExecSetup hooks are required")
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
	if cfg.VerifySignedExe != nil {
		if err := cfg.VerifySignedExe(privExe); err != nil {
			return 1, fmt.Errorf("verify installer signature: %w", err)
		}
	}
	// Fixed controlled arguments ONLY: never pass /D= or any caller-supplied arguments.
	// apply: Setup takes the installer lock itself and checks the root again
	// under it; this process holds only the update lock while it waits.
	exitCode, execErr := cfg.ExecSetup(privExe, []string{"/S"})
	if execErr != nil {
		return exitCode, execErr
	}
	if exitCode != 0 {
		return exitCode, nil
	}
	// check: a Setup or uninstall started by hand after ours exited must not be
	// recorded as ours. Still busy after the retries: exit 4 with the pending
	// update kept; the next elevated machine-apply finds the install finished
	// and records it as a receipt (an ordinary check never writes the watermark).
	sleep := cfg.Sleep
	if sleep == nil {
		sleep = time.Sleep
	}
	err = recordIfComplete()
	for _, wait := range postSetupRecordTries {
		if !errors.Is(err, ErrMachineUpdateBusy) {
			break
		}
		sleep(wait * time.Millisecond)
		err = recordIfComplete()
	}
	if err != nil {
		return lockedExitCode(err), err
	}
	return 0, nil
}

// recordIfCompleteLocked is recordIfComplete for a caller already holding the installer lock.
func recordIfCompleteLocked(cfg MachineApplyConfig, version string, record func() error) error {
	if err := CheckMachineInstallComplete(cfg.InstallRoot, version); err != nil {
		return err
	}
	return record()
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

func runMachineDeltaApply(
	cfg MachineApplyConfig,
	candFile *os.File,
	m *manifest.Manifest,
	plat manifest.PlatformArtifact,
	highWater string,
	recordWatermark func() error,
) (int, error) {
	if !isHexSHA256(plat.TreeSHA256) || len(plat.Deltas) == 0 {
		return 1, fmt.Errorf("%w: manifest missing win32-x64 delta metadata", ErrInvalidCandidate)
	}
	// Record the official installer SHA-256 in .zan-staging so an interrupted
	// delta swap can be resumed seamlessly by full Zan-Setup.exe.
	stagingSHA := ""
	if isHexSHA256(plat.Installer.SHA256) {
		stagingSHA = plat.Installer.SHA256
	}

	var action MachineApplyAction
	var row string
	var classifyErr error
	err := withInstallLock(cfg, func() error {
		action, row, classifyErr = ClassifyMachineApply(ReadMachineInstallState(cfg.InstallRoot), m.Version, stagingSHA, highWater)
		if action == MachineApplyReceipt {
			return recordIfCompleteLocked(cfg, m.Version, recordWatermark)
		}
		return nil
	})
	if err != nil {
		return lockedExitCode(err), err
	}
	switch action {
	case MachineApplyRefuse:
		return MachineConflictExitCode, fmt.Errorf("%w (%s): %v", ErrMachineInstallConflict, row, classifyErr)
	case MachineApplyReceipt:
		return 0, nil
	}
	if row != "candidate" {
		return 1, fmt.Errorf("machine delta apply requires a complete older installation (state=%s); run full Zan Setup", row)
	}

	if cfg.CreatePrivateDir == nil || cfg.ApplyMachineDelta == nil {
		return 1, errors.New("CreatePrivateDir and ApplyMachineDelta hooks are required")
	}
	privDir, err := cfg.CreatePrivateDir()
	if err != nil {
		return 1, fmt.Errorf("create private staging dir: %w", err)
	}
	defer os.RemoveAll(privDir)

	privDelta := filepath.Join(privDir, "update.zdelta")
	chosen, err := copyVerifiedDeltaReader(candFile, privDelta, plat.Deltas)
	if err != nil {
		return 1, err
	}
	_ = candFile.Close()
	if stagingSHA == "" {
		stagingSHA = chosen.SHA256
	}

	err = withInstallLock(cfg, func() error {
		st := ReadMachineInstallState(cfg.InstallRoot)
		act, r, cerr := ClassifyMachineApply(st, m.Version, stagingSHA, highWater)
		switch act {
		case MachineApplyReceipt:
			return recordIfCompleteLocked(cfg, m.Version, recordWatermark)
		case MachineApplyRefuse:
			return fmt.Errorf("%w (%s): %v", ErrMachineInstallConflict, r, cerr)
		}
		if r != "candidate" {
			return fmt.Errorf("machine delta apply requires a complete older installation (state=%s); run full Zan Setup", r)
		}
		if err := cfg.ApplyMachineDelta(MachineDeltaRequest{
			InstallRoot:    cfg.InstallRoot,
			DeltaPath:      privDelta,
			TempBaseDir:    privDir,
			TargetVersion:  m.Version,
			StagingSHA256:  stagingSHA,
			FromTreeSHA256: chosen.FromTreeSHA256,
			ToTreeSHA256:   plat.TreeSHA256,
		}); err != nil {
			return err
		}
		return recordIfCompleteLocked(cfg, m.Version, recordWatermark)
	})
	if err != nil {
		if code := machineExitCodeOf(err); code != 1 {
			return code, err
		}
		return lockedExitCode(err), err
	}
	return 0, nil
}

func copyVerifiedDeltaReader(src io.Reader, dstPath string, deltas []manifest.DeltaArtifact) (*manifest.DeltaArtifact, error) {
	var maxAllowed int64
	for _, d := range deltas {
		if d.Format == delta.DeltaFormatV1 && d.Size > 0 && d.Size <= MaxMachineInstallerBytes &&
			isHexSHA256(d.SHA256) && isHexSHA256(d.FromTreeSHA256) {
			if d.Size > maxAllowed {
				maxAllowed = d.Size
			}
		}
	}
	if maxAllowed <= 0 {
		return nil, fmt.Errorf("%w: manifest contains no valid zdelta-v1 artifact", ErrInvalidCandidate)
	}
	dst, err := os.OpenFile(dstPath, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0o600)
	if err != nil {
		return nil, fmt.Errorf("create private delta copy: %w", err)
	}
	ok := false
	defer func() {
		if !ok {
			_ = dst.Close()
			_ = os.Remove(dstPath)
		}
	}()
	h := sha256.New()
	n, err := io.Copy(io.MultiWriter(dst, h), io.LimitReader(src, maxAllowed+1))
	if err != nil {
		return nil, fmt.Errorf("%w: copy delta candidate: %v", ErrInvalidCandidate, err)
	}
	if n <= 0 || n > maxAllowed {
		return nil, fmt.Errorf("%w: delta candidate size %d outside signed manifest bounds", ErrInvalidCandidate, n)
	}
	gotSHA := hex.EncodeToString(h.Sum(nil))
	var matched *manifest.DeltaArtifact
	for i := range deltas {
		d := &deltas[i]
		if d.Format == delta.DeltaFormatV1 && d.Size == n &&
			isHexSHA256(d.SHA256) && isHexSHA256(d.FromTreeSHA256) &&
			strings.EqualFold(d.SHA256, gotSHA) {
			matched = d
			break
		}
	}
	if matched == nil {
		return nil, fmt.Errorf("%w: delta candidate sha256 %s (size %d) not signed in manifest", ErrInvalidCandidate, gotSHA, n)
	}
	if err := dst.Sync(); err != nil {
		return nil, fmt.Errorf("sync private delta copy: %w", err)
	}
	if err := dst.Close(); err != nil {
		return nil, fmt.Errorf("close private delta copy: %w", err)
	}
	ok = true
	return matched, nil
}
