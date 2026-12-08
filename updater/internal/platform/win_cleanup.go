package platform

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/installer"
	manifestpkg "github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

const stagingOrphanMinAge = 10 * time.Minute

var (
	// ErrPortableInstall indicates a portable zip directory without `.zan-installed`.
	ErrPortableInstall = errors.New("portable zip installation does not support Layer B binary self-update")
)

// WindowsCurrentPointer is stored atomically in INSTDIR\current.json (P1-12).
type WindowsCurrentPointer struct {
	Version   string `json:"version"`
	AppDir    string `json:"appDir"` // e.g. "app-0.3.1"
	UpdatedAt string `json:"updatedAt"`
}

type winActivateHooks struct {
	grantACL       func(dir string) error
	swapLauncher   func(newExe, dstExe string) (func(), error)
	recordOwned    func(instDir, version, appDir string) error
	updateRegistry func(instDir, targetDir, version string)
}

func isSymlinkPath(p string) (bool, error) {
	fi, err := os.Lstat(p)
	if err != nil {
		return false, err
	}
	return fi.Mode()&os.ModeSymlink != 0, nil
}

// swapRunningWindowsExe replaces dstExe with newExe using rename-to-.old so a
// running executable can be swapped on Windows. It returns a transaction-scoped
// undo callback ONLY when dstExe was actually modified (so a no-op identical
// swap never restores a stale `.old` from an earlier upgrade — P1).
func swapRunningWindowsExe(newExe, dstExe string) (func(), error) {
	oldHash, _, err1 := tree.HashFile(dstExe)
	newHash, _, err2 := tree.HashFile(newExe)
	if err1 == nil && err2 == nil && oldHash == newHash {
		return nil, nil
	}
	oldBackup := dstExe + ".old"
	_ = os.Remove(oldBackup)
	hadOld := false
	if _, err := os.Lstat(dstExe); err == nil {
		if err := os.Rename(dstExe, oldBackup); err != nil {
			return nil, err
		}
		hadOld = true
	}
	raw, err := os.ReadFile(newExe)
	if err != nil {
		if hadOld {
			_ = os.Rename(oldBackup, dstExe)
		}
		return nil, err
	}
	if err := state.WriteFileAtomic(dstExe, raw, 0o755); err != nil {
		if hadOld {
			_ = os.Rename(oldBackup, dstExe)
		}
		return nil, err
	}
	if hadOld {
		return func() {
			if _, err := os.Lstat(oldBackup); err == nil {
				_ = os.Remove(dstExe)
				_ = os.Rename(oldBackup, dstExe)
			}
		}, nil
	}
	return func() {
		_ = os.Remove(dstExe)
	}, nil
}

// promoteWindowsVersionedApp performs the OS-independent ownership checks,
// launcher swap, atomic directory promotion, manifest ownership update, and
// current.json pointer flip with rollback on any failure.
func promoteWindowsVersionedApp(instDir, stagedDir, version, expectedTreeSHA string, hooks winActivateHooks) error {
	if err := installer.ValidateVersion(version); err != nil {
		return fmt.Errorf("invalid target version %q: %w", version, err)
	}
	manifest, hasMarker, err := installer.ReadMarker(instDir)
	if err != nil {
		return fmt.Errorf("read install marker: %w", err)
	}
	if !hasMarker {
		return ErrPortableInstall
	}

	// 1. Grant AppContainer RX ACL inside stagedDir BEFORE renaming to app-<ver>\ (P1-13).
	if hooks.grantACL != nil {
		if err := hooks.grantACL(stagedDir); err != nil {
			return err
		}
	}

	// 2. Verify canonical treeSha256 (platform-aware win32-x64 — P0-2).
	if expectedTreeSHA != "" {
		got, err := tree.HashDirForPlatform(stagedDir, "win32-x64")
		if err != nil {
			return err
		}
		if got != expectedTreeSHA {
			return fmt.Errorf("staged Windows treeSha256 mismatch: got %s want %s", got, expectedTreeSHA)
		}
	}

	// 3. Verify monotonic version & target directory ownership BEFORE mutating
	// anything under the install-root lock (U04/R2).
	// Ownership comes strictly from `.zan-installed` via installer.ResolveOwned
	// (never from `current.json`). Also refuse downgrading a newer active version.
	appDirName := "app-" + version
	targetDir := filepath.Join(instDir, appDirName)
	owned := installer.ResolveOwned(manifest, hasMarker)
	var prevPtr WindowsCurrentPointer
	_ = state.ReadJSON(filepath.Join(instDir, "current.json"), &prevPtr)

	for _, existingVer := range []string{prevPtr.Version, manifest.Version} {
		if existingVer == "" {
			continue
		}
		if cmp, cmpErr := manifestpkg.CompareSemver(version, existingVer); cmpErr == nil && cmp < 0 {
			return fmt.Errorf("refusing to downgrade active version %s to older %s", existingVer, version)
		}
	}

	// Duplicate same-version activation: ONLY when targetDir is ALREADY owned by
	// `.zan-installed`, matches manifest & pointer active version, and is verified
	// on disk, skip rotating it out from under concurrent launches.
	if owned.AppDirs[appDirName] && manifest.AppDir == appDirName && manifest.Version == version &&
		prevPtr.Version == version && prevPtr.AppDir == appDirName {
		if fi, statErr := os.Lstat(targetDir); statErr == nil && fi.IsDir() && fi.Mode()&os.ModeSymlink == 0 {
			alreadyVerified := false
			if expectedTreeSHA != "" {
				if curSHA, hashErr := tree.HashDirForPlatform(targetDir, "win32-x64"); hashErr == nil && curSHA == expectedTreeSHA {
					alreadyVerified = true
				}
			} else if _, exeErr := os.Stat(filepath.Join(targetDir, "chrome.exe")); exeErr == nil {
				alreadyVerified = true
			}
			if alreadyVerified {
				newLauncher := filepath.Join(stagedDir, "ZanLauncher.exe")
				rootLauncher := filepath.Join(instDir, "ZanLauncher.exe")
				if _, lerr := os.Stat(newLauncher); lerr == nil {
					swapFn := hooks.swapLauncher
					if swapFn == nil {
						swapFn = swapRunningWindowsExe
					}
					if _, err := swapFn(newLauncher, rootLauncher); err != nil {
						return fmt.Errorf("update root ZanLauncher.exe: %w", err)
					}
				}
				base := filepath.Base(stagedDir)
				if err := installer.UnrecordOwnedStagingDir(instDir, base); err == nil {
					if remErr := os.RemoveAll(stagedDir); remErr != nil {
						_ = installer.RecordOwnedStagingDir(instDir, base)
					}
				}
				return nil
			}
		}
	}

	var backupTargetDir string
	if fi, statErr := os.Lstat(targetDir); statErr == nil {
		if fi.Mode()&os.ModeSymlink != 0 {
			return fmt.Errorf("refusing to overwrite symlink %s", appDirName)
		}
		if !owned.AppDirs[appDirName] {
			return fmt.Errorf("refusing to overwrite unowned directory %s", appDirName)
		}
		tmpBak, err := os.MkdirTemp(instDir, ".zan-upgrade-bak-*")
		if err != nil {
			return fmt.Errorf("prepare target backup dir: %w", err)
		}
		_ = os.Remove(tmpBak)
		if err := os.Rename(targetDir, tmpBak); err != nil {
			return fmt.Errorf("rotate existing %s: %w", appDirName, err)
		}
		backupTargetDir = tmpBak
	} else if !errors.Is(statErr, os.ErrNotExist) {
		return fmt.Errorf("inspect target %s: %w", appDirName, statErr)
	}

	prevMarkerBytes, prevMarkerErr := os.ReadFile(filepath.Join(instDir, installer.MarkerFile))
	hadPrevMarkerBytes := prevMarkerErr == nil

	var undoLauncher func()
	promotedTarget := false
	wroteManifest := false
	rootLauncher := filepath.Join(instDir, "ZanLauncher.exe")

	rollback := func() {
		if wroteManifest && hadPrevMarkerBytes {
			_ = state.WriteFileAtomic(filepath.Join(instDir, installer.MarkerFile), prevMarkerBytes, 0o644)
		}
		if promotedTarget {
			_ = os.Rename(targetDir, stagedDir)
		}
		if backupTargetDir != "" {
			_ = os.Rename(backupTargetDir, targetDir)
		}
		if undoLauncher != nil {
			undoLauncher()
		}
	}

	// 4. Self-update root ZanLauncher.exe from stagedDir BEFORE flipping current.json (U05).
	// Propagate any swap error so we never flip current.json onto a broken/stale launcher.
	newLauncher := filepath.Join(stagedDir, "ZanLauncher.exe")
	if _, err := os.Stat(newLauncher); err == nil {
		swapFn := hooks.swapLauncher
		if swapFn == nil {
			swapFn = swapRunningWindowsExe
		}
		undo, err := swapFn(newLauncher, rootLauncher)
		if err != nil {
			rollback()
			return fmt.Errorf("update root ZanLauncher.exe: %w", err)
		}
		undoLauncher = undo
	}

	// 5. Promote stagedDir into INSTDIR\app-<ver>\.
	if err := os.Rename(stagedDir, targetDir); err != nil {
		rollback()
		return fmt.Errorf("promote %s -> %s: %w", stagedDir, targetDir, err)
	}
	promotedTarget = true

	// 5b. Refresh stable INSTDIR\zan.ico if present in the new version (P1-6).
	newIco := filepath.Join(targetDir, "zan.ico")
	if rawIco, err := os.ReadFile(newIco); err == nil {
		_ = state.WriteFileAtomic(filepath.Join(instDir, "zan.ico"), rawIco, 0o644)
	}

	// 6. Atomically record version ownership AND retire stagedDir from
	// `.zan-installed` in ONE manifest commit BEFORE flipping `current.json`.
	stagedBase := filepath.Base(stagedDir)
	if hooks.recordOwned == nil {
		if err := installer.RecordOwnedVersionAndDropStaging(instDir, version, appDirName, stagedBase); err != nil {
			rollback()
			return fmt.Errorf("record owned version %s: %w", version, err)
		}
		wroteManifest = true
	} else {
		if err := hooks.recordOwned(instDir, version, appDirName); err != nil {
			rollback()
			return fmt.Errorf("record owned version %s: %w", version, err)
		}
		wroteManifest = true
		if err := installer.UnrecordOwnedStagingDir(instDir, stagedBase); err != nil {
			rollback()
			return fmt.Errorf("retire staging ownership %s: %w", stagedBase, err)
		}
	}

	// 7. Atomically update INSTDIR\current.json so next launch boots app-<ver>\chrome.exe.
	ptr := WindowsCurrentPointer{
		Version:   version,
		AppDir:    appDirName,
		UpdatedAt: time.Now().UTC().Format(time.RFC3339),
	}
	if err := state.WriteJSONAtomic(filepath.Join(instDir, "current.json"), ptr); err != nil {
		rollback()
		return err
	}

	if backupTargetDir != "" {
		_ = os.RemoveAll(backupTargetDir)
	}

	// 8. Best-effort update HKCU DisplayVersion and stable icon paths.
	if hooks.updateRegistry != nil {
		hooks.updateRegistry(instDir, targetDir, version)
	}
	return nil
}

// isStagingDirCleanable returns true ONLY when a recorded staging directory is
// not actively locked by an updater process AND has exceeded the orphan grace
// window so concurrent cross-profile staging is never evicted mid-download.
func isStagingDirCleanable(full string, fi os.FileInfo) (bool, *state.FileLock) {
	lockPath := full + ".lock"
	if _, err := os.Lstat(lockPath); err == nil {
		lk, ok, err := state.TryLock(lockPath)
		if err != nil || !ok {
			return false, nil
		}
		if time.Since(fi.ModTime()) < stagingOrphanMinAge {
			lk.Unlock()
			return false, nil
		}
		return true, lk
	}
	if time.Since(fi.ModTime()) < stagingOrphanMinAge {
		return false, nil
	}
	return true, nil
}

// cleanupOwnedWindowsDirs deletes ONLY Zan-owned old `app-*` and orphaned
// recorded `.staging-app-*` directories in instDir. Caller must hold the
// install-root lock. Re-reads `current.json` and `.zan-installed` under lock
// so a newly promoted version is never evicted by a launcher that read an older
// activeAppDir before taking the lock.
func cleanupOwnedWindowsDirs(instDir, activeAppDir string, isDirInUse func(string) bool) {
	manifest, hasMarker, err := installer.ReadMarker(instDir)
	if err != nil || !hasMarker {
		return
	}
	var curPtr WindowsCurrentPointer
	_ = state.ReadJSON(filepath.Join(instDir, "current.json"), &curPtr)

	protected := map[string]bool{}
	if activeAppDir != "" {
		protected[activeAppDir] = true
	}
	if curPtr.AppDir != "" {
		protected[curPtr.AppDir] = true
	}
	if manifest.AppDir != "" {
		protected[manifest.AppDir] = true
	}
	if manifest.Version != "" && installer.ValidateVersion(manifest.Version) == nil {
		protected["app-"+manifest.Version] = true
	}

	owned := installer.ResolveOwned(manifest, hasMarker)
	allowedOwned := owned.AppDirs
	allowedStaging := owned.StagingDirs
	strictManifest := owned.Strict

	entries, err := os.ReadDir(instDir)
	if err != nil {
		return
	}
	for _, de := range entries {
		name := de.Name()
		if !de.IsDir() || de.Type()&os.ModeSymlink != 0 || protected[name] {
			continue
		}
		full := filepath.Join(instDir, name)
		fi, lerr := os.Lstat(full)
		if lerr != nil || fi.Mode()&os.ModeSymlink != 0 || !fi.IsDir() {
			continue
		}
		if strings.HasPrefix(name, ".staging-app-") {
			// U04/P1: Only remove explicitly recorded, unlocked, orphaned staging dirs.
			if strictManifest && allowedStaging[name] {
				cleanable, stageLock := isStagingDirCleanable(full, fi)
				if !cleanable {
					continue
				}
				if isDirInUse != nil && isDirInUse(full) {
					if stageLock != nil {
						stageLock.Unlock()
					}
					continue
				}
				// Unrecord BEFORE deleting so an I/O failure updating `.zan-installed`
				// leaves the directory present & registered (retryable, never dangling).
				if unrecErr := installer.UnrecordOwnedStagingDir(instDir, name); unrecErr == nil {
					remErr := os.RemoveAll(full)
					if stageLock != nil {
						stageLock.Unlock()
					}
					if remErr == nil {
						_ = os.Remove(full + ".lock")
					} else {
						_ = installer.RecordOwnedStagingDir(instDir, name)
					}
				} else if stageLock != nil {
					stageLock.Unlock()
				}
			}
			continue
		}
		if !strings.HasPrefix(name, "app-") {
			continue
		}
		if !allowedOwned[name] {
			continue
		}
		if isDirInUse != nil && isDirInUse(full) {
			continue
		}
		if strictManifest {
			if unrecErr := installer.UnrecordOwnedAppDir(instDir, name); unrecErr == nil {
				if remErr := os.RemoveAll(full); remErr != nil {
					_ = installer.ReaddOwnedAppDir(instDir, name)
				}
			}
		} else {
			_ = os.RemoveAll(full)
		}
	}
}
