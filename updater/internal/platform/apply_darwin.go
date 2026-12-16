//go:build darwin

package platform

import (
	"errors"
	"fmt"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"
	"unsafe"

	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

const (
	// Verified from MacOSX.sdk <sys/syscall.h>, <sys/fcntl.h>, <sys/stdio.h>.
	darwinSysRenameatxNP = 488
	darwinAtFdcwd        = -2
	darwinRenameSwap     = 0x00000002
)

var (
	ErrReadOnlyInstall    = errors.New("Zan is running from a disk image or read-only location. Move Zan.app to Applications and reopen to update.")
	ErrPermissionRequired = errors.New("parent directory is not writable by current user")
	ErrBundleBusy         = errors.New("other processes are still running inside target app bundle")
)

// OSProbe implements ProcessProbe on macOS.
type OSProbe struct{}

// HasActiveBrowserInstance inspects Chromium's SingletonLock symlink and verifies PID liveness.
func (OSProbe) HasActiveBrowserInstance(userDataDir string) bool {
	target, err := os.Readlink(filepath.Join(userDataDir, "SingletonLock"))
	if err != nil {
		return false
	}
	pid, ok := ParseSingletonLockPID(target)
	if !ok {
		return false
	}
	return isPIDAlive(pid)
}

// WaitOrCheckAlive polls pid every 250ms for holdDuration on macOS.
func (OSProbe) WaitOrCheckAlive(pid int, holdDuration time.Duration) (bool, int, bool) {
	deadline := time.Now().Add(holdDuration)
	for time.Now().Before(deadline) {
		if !isPIDAlive(pid) {
			return false, 0, false
		}
		time.Sleep(250 * time.Millisecond)
	}
	return isPIDAlive(pid), 0, false
}

func isPIDAlive(pid int) bool {
	if pid <= 0 {
		return false
	}
	err := syscall.Kill(pid, 0)
	return err == nil || errors.Is(err, syscall.EPERM)
}

func isReadOnlyOrTranslocatedPath(clean string) bool {
	return clean == "/Volumes" ||
		strings.HasPrefix(clean, "/Volumes/") ||
		strings.Contains(clean, "/AppTranslocation/")
}

// CheckInstallWritable verifies Zan.app is not running from /Volumes, AppTranslocation,
// or an unwritable parent directory.
func CheckInstallWritable(appPath string) error {
	clean, err := filepath.EvalSymlinks(appPath)
	if err != nil {
		clean = filepath.Clean(appPath)
	}
	if isReadOnlyOrTranslocatedPath(clean) {
		return ErrReadOnlyInstall
	}
	parent := filepath.Dir(clean)
	probe, err := os.CreateTemp(parent, ".zan-write-probe-*")
	if err != nil {
		return fmt.Errorf("%w: %s", ErrPermissionRequired, parent)
	}
	name := probe.Name()
	_ = probe.Close()
	_ = os.Remove(name)
	return nil
}

// VerifyStagedApp verifies treeSha256 and macOS Developer ID code signature + TeamID.
// Set requireTeamID=false ONLY in unit tests with ad-hoc or unsigned fixtures.
func VerifyStagedApp(stagedAppPath, expectedTreeSHA string, requireTeamID bool) error {
	if expectedTreeSHA != "" {
		got, err := tree.HashDirForPlatform(stagedAppPath, "darwin-arm64")
		if err != nil {
			return fmt.Errorf("hash staged app: %w", err)
		}
		if got != expectedTreeSHA {
			return fmt.Errorf("staged treeSha256 mismatch: got %s want %s", got, expectedTreeSHA)
		}
	}
	if requireTeamID {
		cmd := exec.Command("/usr/bin/codesign", "--verify", "--deep", "--strict", stagedAppPath)
		if out, err := cmd.CombinedOutput(); err != nil {
			return fmt.Errorf("codesign --verify failed: %w: %s", err, strings.TrimSpace(string(out)))
		}
		dvv := exec.Command("/usr/bin/codesign", "-dvv", stagedAppPath)
		out, err := dvv.CombinedOutput()
		if err != nil {
			return fmt.Errorf("codesign -dvv failed: %w: %s", err, strings.TrimSpace(string(out)))
		}
		text := string(out)
		if !strings.Contains(text, "TeamIdentifier="+keys.MacOSTeamID) {
			return fmt.Errorf("staged app missing TeamIdentifier=%s", keys.MacOSTeamID)
		}
		if !strings.Contains(text, "Identifier="+keys.MacOSBundleID) {
			return fmt.Errorf("staged app missing Identifier=%s", keys.MacOSBundleID)
		}
	}
	return nil
}

// HasProcessesInsideBundle checks whether any process other than excludedPIDs has its
// executable inside appPath (P1-9 + P2 self-exclusion).
func HasProcessesInsideBundle(appPath string, excludePIDs map[int]bool) (bool, []int, error) {
	return HasProcessesInsideBundles([]string{appPath}, excludePIDs)
}

// HasProcessesInsideBundles checks whether any process other than excludedPIDs has its
// executable inside any of appPaths (covering both the real install bundle and an active
// App Translocation mount path).
func HasProcessesInsideBundles(appPaths []string, excludePIDs map[int]bool) (bool, []int, error) {
	seen := make(map[string]bool, len(appPaths))
	roots := make([]string, 0, len(appPaths))
	for _, raw := range appPaths {
		if raw == "" {
			continue
		}
		resolved, err := filepath.EvalSymlinks(raw)
		if err != nil {
			resolved = filepath.Clean(raw)
		}
		resolved = strings.TrimSuffix(resolved, "/")
		if resolved == "" || seen[resolved] {
			continue
		}
		seen[resolved] = true
		roots = append(roots, resolved)
	}
	if len(roots) == 0 {
		return false, nil, nil
	}
	out, err := exec.Command("/bin/ps", "-axo", "pid=,comm=").Output()
	if err != nil {
		return true, nil, fmt.Errorf("ps scan failed: %w", err)
	}
	found := findProcessesInsideRoots(string(out), roots, excludePIDs)
	return len(found) > 0, found, nil
}

func findProcessesInsideRoots(psOutput string, roots []string, excludePIDs map[int]bool) []int {
	var found []int
	for _, line := range strings.Split(psOutput, "\n") {
		line = strings.TrimSpace(line)
		if line == "" {
			continue
		}
		sp := strings.IndexAny(line, " \t")
		if sp <= 0 {
			continue
		}
		pid, err := strconv.Atoi(strings.TrimSpace(line[:sp]))
		if err != nil || excludePIDs[pid] {
			continue
		}
		comm := strings.TrimSpace(line[sp+1:])
		for _, root := range roots {
			if strings.HasPrefix(comm, root+"/") || comm == root {
				found = append(found, pid)
				break
			}
		}
	}
	return found
}

func bundlePathsForPending(pending state.PendingAppUpdate) []string {
	seen := make(map[string]bool, 2+len(pending.ExtraRunningPaths))
	var paths []string
	add := func(p string) {
		if p == "" || seen[p] {
			return
		}
		seen[p] = true
		paths = append(paths, p)
	}
	add(pending.InstallPath)
	add(pending.RunningBundlePath)
	for _, extra := range pending.ExtraRunningPaths {
		add(extra)
	}
	return paths
}

// RenameSwapAtomically executes macOS renameatx_np(AT_FDCWD, a, AT_FDCWD, b, RENAME_SWAP),
// atomically swapping two paths on the same APFS volume in a single kernel syscall (P1-10).
func RenameSwapAtomically(pathA, pathB string) error {
	aPtr, err := syscall.BytePtrFromString(pathA)
	if err != nil {
		return err
	}
	bPtr, err := syscall.BytePtrFromString(pathB)
	if err != nil {
		return err
	}
	fdcwd := int32(darwinAtFdcwd)
	_, _, errno := syscall.Syscall6(
		darwinSysRenameatxNP,
		uintptr(fdcwd),
		uintptr(unsafe.Pointer(aPtr)),
		uintptr(fdcwd),
		uintptr(unsafe.Pointer(bPtr)),
		uintptr(darwinRenameSwap),
		0,
	)
	if errno != 0 {
		return fmt.Errorf("renameatx_np(RENAME_SWAP) failed: %w", errno)
	}
	return nil
}

// ApplyStagedMacApp performs the locked, verified, same-volume RENAME_SWAP on macOS.
// callerPID (if > 0) is the waiting ZanLauncher PID for cold-start fallback apply (P1-4).
func ApplyStagedMacApp(p state.Paths, pending state.PendingAppUpdate, callerPID int, requireTeamID bool) error {
	lock, ok, err := state.TryLock(p.ApplyLockFile)
	if err != nil {
		return err
	}
	if !ok {
		return ErrBundleBusy
	}
	defer lock.Unlock()

	// If a prior invocation already completed the atomic bundle swap and only
	// failed to persist status.json (or even pending.Swapped because updates/
	// was temporarily read-only), detect either the Swapped flag OR the
	// cryptographic proof (staged path gone + InstallPath tree hash == pending
	// TreeSHA256) and finish writing status + cleanup without re-swapping.
	alreadySwapped := pending.Swapped
	if !alreadySwapped && pending.StagedPath != "" && pending.TreeSHA256 != "" {
		if _, statErr := os.Stat(pending.StagedPath); errors.Is(statErr, os.ErrNotExist) {
			if installedHash, hashErr := tree.HashDir(pending.InstallPath); hashErr == nil &&
				strings.EqualFold(installedHash, pending.TreeSHA256) {
				alreadySwapped = true
			}
		}
	}
	if alreadySwapped {
		_ = os.Remove(p.ShellActiveFile)
		if err := state.WriteStatus(p, state.UpdateStatus{
			State:          "up_to_date",
			CurrentVersion: pending.Version,
			BundleVersion:  pending.Version,
			Message:        fmt.Sprintf("Updated to Zan %s.", pending.Version),
		}); err != nil {
			return fmt.Errorf("write updated status: %w", err)
		}
		_ = os.Remove(p.PendingFile)
		return nil
	}

	if err := CheckInstallWritable(pending.InstallPath); err != nil {
		return err
	}
	exclude := map[int]bool{os.Getpid(): true}
	if callerPID > 0 {
		exclude[callerPID] = true
	}
	bundlePaths := bundlePathsForPending(pending)
	busy, pids, err := HasProcessesInsideBundles(bundlePaths, exclude)
	if err != nil {
		return err
	}
	if busy {
		return fmt.Errorf("%w: pids=%v", ErrBundleBusy, pids)
	}

	// P1-3: Ensure root bundle directory has standard 0755 permissions (not MkdirTemp 0700).
	if err := os.Chmod(pending.StagedPath, 0o755); err != nil {
		return fmt.Errorf("chmod staged app 0755: %w", err)
	}

	// Re-verify staged treeSha256 (+ codesign if required) to prevent TOCTOU tampering.
	if err := VerifyStagedApp(pending.StagedPath, pending.TreeSHA256, requireTeamID); err != nil {
		return err
	}

	// Ensure swap candidate lives on the same filesystem/volume (st_dev match) as InstallPath.
	parentDir := filepath.Dir(pending.InstallPath)
	swapCandidate := filepath.Join(parentDir, fmt.Sprintf(".Zan.app.swap-%s-%d", pending.Version, os.Getpid()))
	_ = os.RemoveAll(swapCandidate)

	sameVol, err := isSameDevice(pending.StagedPath, parentDir)
	if err != nil {
		return err
	}
	if sameVol {
		if err := os.Rename(pending.StagedPath, swapCandidate); err != nil {
			return fmt.Errorf("move staged app to sibling: %w", err)
		}
	} else {
		// Cross-volume copy using ditto (preserves symlinks/modes cleanly) then re-verify treeSha256.
		if out, err := exec.Command("/usr/bin/ditto", pending.StagedPath, swapCandidate).CombinedOutput(); err != nil {
			_ = os.RemoveAll(swapCandidate)
			return fmt.Errorf("cross-volume ditto failed: %w: %s", err, strings.TrimSpace(string(out)))
		}
		_ = os.Chmod(swapCandidate, 0o755)
		if err := VerifyStagedApp(swapCandidate, pending.TreeSHA256, requireTeamID); err != nil {
			_ = os.RemoveAll(swapCandidate)
			return err
		}
	}
	_ = os.Chmod(swapCandidate, 0o755)

	// P1-5: Re-check bundle-wide processes RIGHT before atomic RENAME_SWAP after codesign verify
	// (prevents swapping out a bundle if another process started before apply.lock existed).
	if busy2, pids2, err := HasProcessesInsideBundles(bundlePaths, exclude); err != nil || busy2 {
		if sameVol {
			_ = os.Rename(swapCandidate, pending.StagedPath)
		} else {
			_ = os.RemoveAll(swapCandidate)
		}
		if err != nil {
			return err
		}
		return fmt.Errorf("%w (post-verify): pids=%v", ErrBundleBusy, pids2)
	}

	// Atomic kernel swap: InstallPath <-> swapCandidate (old app moves into swapCandidate).
	if err := RenameSwapAtomically(swapCandidate, pending.InstallPath); err != nil {
		// Rollback move if sameVol moved stagedPath away.
		if sameVol {
			_ = os.Rename(swapCandidate, pending.StagedPath)
		} else {
			_ = os.RemoveAll(swapCandidate)
		}
		return err
	}

	// Move swapped-out old bundle to a clean backup name for cleanup on next boot.
	backupPath := filepath.Join(parentDir, fmt.Sprintf(".Zan.app.backup-%s", pending.FromVersion))
	_ = os.RemoveAll(backupPath)
	_ = os.Rename(swapCandidate, backupPath)
	_ = os.RemoveAll(pending.StagedPath)
	// Mark pending as swapped BEFORE writing status.json so that if status.json
	// fails transiently, a retry (`zan-updater apply`) finishes status + cleanup
	// without attempting to swap the already-upgraded bundle again.
	pending.Swapped = true
	_ = state.WriteJSONAtomic(p.PendingFile, pending)
	// Clear obsolete Layer A overlay since bundle was upgraded.
	_ = os.Remove(p.ShellActiveFile)
	if err := state.WriteStatus(p, state.UpdateStatus{
		State:          "up_to_date",
		CurrentVersion: pending.Version,
		BundleVersion:  pending.Version,
		Message:        fmt.Sprintf("Updated to Zan %s.", pending.Version),
	}); err != nil {
		return fmt.Errorf("write updated status: %w", err)
	}
	_ = os.Remove(p.PendingFile)
	return nil
}

func relaunchHolderPID(p state.Paths) (int, bool) {
	if p.RelaunchLockFile == "" {
		return 0, false
	}
	// Primary cross-process path: lock-free kernel F_GETLK query (NEVER acquires
	// any lock, so even a paused/SIGSTOP'd watcher can NEVER contend with a
	// concurrent `zan-updater relaunch` TryLock call!).
	if pid, held := state.QueryLockHolderPID(p.RelaunchLockFile); held {
		return pid, true
	}
	return 0, false
}

// WaitForBundleIdleAndApply implements Sparkle-style exit-time installation (P1-8):
// waits until watchPID and all processes inside pending.InstallPath exit, then swaps atomically.
// While the browser is still alive (e.g. user cancels quit at a beforeunload prompt),
// this watcher stays alive even if `zan-updater relaunch` temporarily holds `relaunch.lock`.
// Once the browser has exited and `relaunch.lock` is still held, the watcher yields
// immediately so `zan-updater relaunch` can complete the swap without ErrBundleBusy.
func WaitForBundleIdleAndApply(p state.Paths, pending state.PendingAppUpdate, watchPID int, maxWait time.Duration, requireTeamID bool) error {
	deadline := time.Now().Add(maxWait)
	for time.Now().Before(deadline) {
		if _, err := os.Stat(p.PendingFile); errors.Is(err, os.ErrNotExist) {
			return nil
		}
		if watchPID > 0 && isPIDAlive(watchPID) {
			time.Sleep(250 * time.Millisecond)
			continue
		}
		relaunchPID, claimed := relaunchHolderPID(p)
		if claimed {
			if watchPID > 0 {
				// Watched browser has exited and relaunch owns the swap; exit now so
				// our own binary inside Zan.app does not block relaunch with ErrBundleBusy.
				return nil
			}
			// Without a watchPID, only yield once no other browser processes remain
			// inside the bundle (excluding ourselves and the active relaunch helper).
			exclude := map[int]bool{os.Getpid(): true}
			if relaunchPID > 0 {
				exclude[relaunchPID] = true
			}
			busy, _, err := HasProcessesInsideBundles(bundlePathsForPending(pending), exclude)
			if err == nil && !busy {
				return nil
			}
			time.Sleep(250 * time.Millisecond)
			continue
		}
		exclude := map[int]bool{os.Getpid(): true}
		busy, _, err := HasProcessesInsideBundles(bundlePathsForPending(pending), exclude)
		if err == nil && !busy {
			if _, stillClaimed := relaunchHolderPID(p); stillClaimed {
				return nil
			}
			return ApplyStagedMacApp(p, pending, 0, requireTeamID)
		}
		time.Sleep(250 * time.Millisecond)
	}
	return ErrBundleBusy
}

// CleanupOldBackups removes leftover .Zan.app.backup-* siblings from prior successful upgrades.
func CleanupOldBackups(installPath string) {
	parent := filepath.Dir(installPath)
	entries, err := os.ReadDir(parent)
	if err != nil {
		return
	}
	for _, de := range entries {
		if strings.HasPrefix(de.Name(), ".Zan.app.backup-") {
			_ = os.RemoveAll(filepath.Join(parent, de.Name()))
		}
	}
}

func isSameDevice(pathA, pathB string) (bool, error) {
	sa, err := os.Stat(pathA)
	if err != nil {
		return false, err
	}
	sb, err := os.Stat(pathB)
	if err != nil {
		return false, err
	}
	ta, okA := sa.Sys().(*syscall.Stat_t)
	tb, okB := sb.Sys().(*syscall.Stat_t)
	if !okA || !okB {
		return false, nil
	}
	return ta.Dev == tb.Dev, nil
}
