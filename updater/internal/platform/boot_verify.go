package platform

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

const (
	// MaxShellBootFailures triggers automatic fallback from Layer A shell overlay
	// back to the bundled zan-shell after consecutive early crashes.
	MaxShellBootFailures = 2

	// ChromiumResultProcessNotified is Chromium's exit code when a second launch
	// forwards its URL/arguments to an already-running browser instance (P1-B).
	ChromiumResultProcessNotified = 20
)

// ProcessProbe abstracts OS-specific process checks so boot verification is unit-testable.
type ProcessProbe interface {
	// HasActiveBrowserInstance checks Chromium's SingletonLock / lockfile under userDataDir
	// and verifies the lock-holding PID is alive.
	HasActiveBrowserInstance(userDataDir string) bool
	// WaitOrCheckAlive monitors pid for duration; returns (stillAlive, exitCode, hasExitCode).
	WaitOrCheckAlive(pid int, duration time.Duration) (bool, int, bool)
}

// ResolveShellSelection determines the active shell source directory and whether
// bootFailures should be incremented (ONLY when Layer A is pendingVerify AND
// no existing Chromium instance already owns userDataDir — P1-B).
func ResolveShellSelection(
	p state.Paths,
	bundle state.BundleVersion,
	bundledShellDir string,
	probe ProcessProbe,
) (selectedDir string, selectedVersion string, usedLayerA bool, incrementedFailure bool) {
	selectedDir = bundledShellDir
	selectedVersion = bundle.Version

	var active state.ShellActive
	if err := state.ReadJSON(p.ShellActiveFile, &active); err != nil {
		return selectedDir, selectedVersion, false, false
	}
	if active.EngineVersion != bundle.EngineVersion {
		return selectedDir, selectedVersion, false, false
	}
	cmp, err := manifest.CompareSemver(active.Version, bundle.Version)
	if err != nil || cmp <= 0 {
		// Bundle was upgraded past or equal to Layer A; clean stale active.json.
		_ = os.Remove(p.ShellActiveFile)
		return selectedDir, selectedVersion, false, false
	}
	if active.BootFailures >= MaxShellBootFailures {
		return selectedDir, selectedVersion, false, false
	}
	verDir := filepath.Join(p.ShellVersions, active.Version)
	indexPath := filepath.Join(verDir, "index.html")
	st, err := os.Lstat(indexPath)
	if err != nil || !st.Mode().IsRegular() {
		return selectedDir, selectedVersion, false, false
	}

	// Layer A is eligible!
	selectedDir = verDir
	selectedVersion = active.Version
	usedLayerA = true

	// P1-B: Never increment bootFailures when a live Chromium instance already owns UserData
	// (single-instance rendezvous exits immediately with code 0 or 20).
	if active.PendingVerify {
		alreadyRunning := probe != nil && probe.HasActiveBrowserInstance(p.UserDataDir)
		if !alreadyRunning {
			active.BootFailures++
			_ = state.WriteJSONAtomic(p.ShellActiveFile, active)
			incrementedFailure = true
		}
	}
	return selectedDir, selectedVersion, usedLayerA, incrementedFailure
}

// MaterializeShellRuntime copies the selected shell directory (~150 KB, ~4 files) into
// <UserData>/shell-runtime/ when its content hash changes, preserving update-status.json
// and keeping the signed app bundle 100% immutable (Option A MVP).
func MaterializeShellRuntime(p state.Paths, srcShellDir string) (string, error) {
	snap, err := tree.ScanDir(srcShellDir)
	if err != nil {
		return srcShellDir, fmt.Errorf("scan shell dir: %w", err)
	}
	stampFile := filepath.Join(p.ShellRuntimeDir, ".shell-tree-sha256")
	if curStamp, err := os.ReadFile(stampFile); err == nil && strings.TrimSpace(string(curStamp)) == snap.TreeSHA256 {
		if _, err := os.Stat(filepath.Join(p.ShellRuntimeDir, "index.html")); err == nil {
			// Ensure update-status.json is mirrored if status.json exists.
			mirrorStatusFile(p)
			return p.ShellRuntimeDir, nil
		}
	}

	if err := os.MkdirAll(p.ShellRuntimeDir, 0o700); err != nil {
		return srcShellDir, err
	}
	// Stage into sibling temp dir then copy/swap files cleanly without losing update-status.json.
	expectedFiles := make(map[string]bool, len(snap.Entries)+2)
	expectedFiles[".shell-tree-sha256"] = true
	expectedFiles["update-status.json"] = true

	for _, e := range snap.Entries {
		if e.Type == tree.TypeSymlink {
			return srcShellDir, fmt.Errorf("symlinks disallowed in shell runtime: %s", e.Path)
		}
		dst := filepath.Join(p.ShellRuntimeDir, filepath.FromSlash(e.Path))
		expectedFiles[e.Path] = true
		if e.Type == tree.TypeDir {
			if err := os.MkdirAll(dst, 0o700); err != nil {
				return srcShellDir, err
			}
			continue
		}
		src := filepath.Join(srcShellDir, filepath.FromSlash(e.Path))
		if err := copyVerifiedShellFile(src, dst, e.SHA256); err != nil {
			return srcShellDir, err
		}
	}

	// Remove stale files from prior shell versions (keeping update-status.json and stamp).
	if entries, err := os.ReadDir(p.ShellRuntimeDir); err == nil {
		for _, de := range entries {
			if !expectedFiles[de.Name()] {
				_ = os.RemoveAll(filepath.Join(p.ShellRuntimeDir, de.Name()))
			}
		}
	}

	if err := state.WriteFileAtomic(stampFile, []byte(snap.TreeSHA256+"\n"), 0o600); err != nil {
		return srcShellDir, err
	}
	mirrorStatusFile(p)
	return p.ShellRuntimeDir, nil
}

func mirrorStatusFile(p state.Paths) {
	if raw, err := os.ReadFile(p.StatusFile); err == nil {
		_ = state.WriteFileAtomic(filepath.Join(p.ShellRuntimeDir, "update-status.json"), raw, 0o600)
	}
}

func copyVerifiedShellFile(src, dst, expectedSHA string) error {
	if err := os.MkdirAll(filepath.Dir(dst), 0o700); err != nil {
		return err
	}
	sf, err := os.Open(src)
	if err != nil {
		return err
	}
	defer sf.Close()
	raw, err := io.ReadAll(io.LimitReader(sf, tree.MaxShellArchiveBytes+1))
	if err != nil {
		return err
	}
	sum := sha256.Sum256(raw)
	if hex.EncodeToString(sum[:]) != expectedSHA {
		return fmt.Errorf("shell file hash mismatch for %s", filepath.Base(src))
	}
	return state.WriteFileAtomic(dst, raw, 0o600)
}

// VerifyBoot monitors browserPID for holdDuration and clears pendingVerify/bootFailures
// when the browser survives cleanly OR exits cleanly via single-instance rendezvous (P1-B).
func VerifyBoot(p state.Paths, shellVersion string, browserPID int, holdDuration time.Duration, probe ProcessProbe) error {
	if probe == nil {
		return errors.New("nil ProcessProbe")
	}
	alive, exitCode, hasExitCode := probe.WaitOrCheckAlive(browserPID, holdDuration)

	var active state.ShellActive
	if err := state.ReadJSON(p.ShellActiveFile, &active); err != nil {
		return nil // Layer A not active
	}
	if active.Version != shellVersion || !active.PendingVerify {
		return nil
	}

	if alive {
		var prevStatus state.UpdateStatus
		_ = state.ReadJSON(p.StatusFile, &prevStatus)
		nextStatus := state.UpdateStatus{
			State:          "up_to_date",
			CheckedAt:      time.Now().UTC().Format(time.RFC3339),
			CurrentVersion: active.Version,
			BundleVersion:  prevStatus.BundleVersion,
			Layer:          "shell",
			Message:        fmt.Sprintf("Updated to Zan %s.", active.Version),
		}
		var pending state.PendingAppUpdate
		if err := state.ReadJSON(p.PendingFile, &pending); err == nil && pending.Version != "" {
			if cmp, cerr := manifest.CompareSemver(pending.Version, active.Version); cerr == nil && cmp > 0 {
				// Preserve higher-version staged Layer B pending update in status.json
				// while updating CurrentVersion to the newly verified shell version.
				nextStatus = prevStatus
				nextStatus.State = "staged_app"
				nextStatus.CurrentVersion = active.Version
				nextStatus.AvailableVersion = pending.Version
				if pending.Method != "" {
					nextStatus.Layer = pending.Method
				}
				if pending.DownloadedBytes > 0 {
					nextStatus.DownloadedBytes = pending.DownloadedBytes
				}
				if pending.FullArchiveBytes > 0 {
					nextStatus.FullArchiveBytes = pending.FullArchiveBytes
				}
				if nextStatus.CheckedAt == "" {
					nextStatus.CheckedAt = time.Now().UTC().Format(time.RFC3339)
				}
			}
		}
		// Persist canonical + mirrored status BEFORE clearing pendingVerify so a
		// transient status write failure leaves verification retryable.
		if err := state.WriteStatus(p, nextStatus); err != nil {
			return err
		}
		active.PendingVerify = false
		active.BootFailures = 0
		return state.WriteJSONAtomic(p.ShellActiveFile, active)
	}

	// P1-B: If process exited cleanly (0 or RESULT_CODE_NORMAL_EXIT_PROCESS_NOTIFIED=20),
	// or another Chromium instance is actively holding SingletonLock, do NOT count as a crash.
	rendezvous := (hasExitCode && (exitCode == 0 || exitCode == ChromiumResultProcessNotified)) ||
		probe.HasActiveBrowserInstance(p.UserDataDir)
	if rendezvous {
		if active.BootFailures > 0 {
			active.BootFailures--
			return state.WriteJSONAtomic(p.ShellActiveFile, active)
		}
		return nil
	}

	// Genuine crash within holdDuration: leave bootFailures incremented for rollback after 2 crashes.
	return nil
}

// EffectiveVersion computes max(bundleVersion, verifiedLayerAVersion) per P2.
func EffectiveVersion(p state.Paths, bundle state.BundleVersion) string {
	var active state.ShellActive
	if err := state.ReadJSON(p.ShellActiveFile, &active); err != nil {
		return bundle.Version
	}
	if active.EngineVersion != bundle.EngineVersion || active.BootFailures >= MaxShellBootFailures {
		return bundle.Version
	}
	cmp, err := manifest.CompareSemver(active.Version, bundle.Version)
	if err != nil || cmp <= 0 {
		return bundle.Version
	}
	return active.Version
}

// ParseSingletonLockPID extracts the PID suffix from Chromium's Unix SingletonLock symlink target
// (format: "<hostname>-<pid>").
func ParseSingletonLockPID(target string) (int, bool) {
	idx := strings.LastIndexByte(target, '-')
	if idx < 0 || idx+1 >= len(target) {
		return 0, false
	}
	pid, err := strconv.Atoi(target[idx+1:])
	if err != nil || pid <= 0 {
		return 0, false
	}
	return pid, true
}
