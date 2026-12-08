package installer

import (
	"errors"
	"os"
	"path/filepath"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/state"
)

// OwnedSet is the single authoritative ownership resolution derived exclusively
// from `.zan-installed` (never from `current.json`).
type OwnedSet struct {
	Strict      bool
	AppDirs     map[string]bool
	StagingDirs map[string]bool
}

// ResolveOwned computes the exact directories owned by Zan from `.zan-installed`.
//   - Modern `zan-manifest-v1`: ONLY `AppDir`, `OwnedAppDirs`, and `OwnedStagingDirs`.
//   - Legacy `zan=<version>`: ONLY exact `app-<Version>`.
//
// `current.json` NEVER grants deletion or overwrite ownership.
func ResolveOwned(m InstallManifest, hasMarker bool) OwnedSet {
	out := OwnedSet{
		AppDirs:     map[string]bool{},
		StagingDirs: map[string]bool{},
	}
	if !hasMarker {
		return out
	}
	if m.Format == "zan-manifest-v1" {
		out.Strict = true
		for _, d := range m.OwnedAppDirs {
			if isValidOwnedAppDir(d) {
				out.AppDirs[d] = true
			}
		}
		if isValidOwnedAppDir(m.AppDir) {
			out.AppDirs[m.AppDir] = true
		}
		for _, d := range m.OwnedStagingDirs {
			if isValidStagingDirName(d) {
				out.StagingDirs[d] = true
			}
		}
		return out
	}
	if m.Version != "" && ValidateVersion(m.Version) == nil {
		out.AppDirs["app-"+m.Version] = true
	}
	return out
}

func isValidOwnedAppDir(name string) bool {
	if !strings.HasPrefix(name, "app-") || strings.ContainsAny(name, `/\`) {
		return false
	}
	return ValidateVersion(strings.TrimPrefix(name, "app-")) == nil
}

// HasActiveStagingLock checks whether any Zan-owned `.staging-app-*` directory
// (recorded in `.zan-installed`, or on legacy `!owned.Strict` installs any
// regular `.staging-app-*.lock` file in `instDir`) currently has an active lock
// held by another updater. Directories (e.g. user `.staging-app-notes.lock/`)
// and symlinks are ignored; missing lock files are never created.
func HasActiveStagingLock(instDir string, owned OwnedSet) (string, error) {
	candidates := map[string]bool{}
	for d := range owned.StagingDirs {
		candidates[d] = true
	}
	if !owned.Strict {
		if entries, err := os.ReadDir(instDir); err == nil {
			for _, de := range entries {
				name := de.Name()
				if strings.HasPrefix(name, ".staging-app-") && strings.HasSuffix(name, ".lock") {
					base := strings.TrimSuffix(name, ".lock")
					if isValidStagingDirName(base) {
						candidates[base] = true
					}
				}
			}
		}
	}
	for d := range candidates {
		lockPath := filepath.Join(instDir, d) + ".lock"
		fi, err := os.Lstat(lockPath)
		if err != nil {
			if errors.Is(err, os.ErrNotExist) {
				continue
			}
			return "", err
		}
		if !fi.Mode().IsRegular() {
			continue
		}
		lk, ok, err := state.TryLock(lockPath)
		if err != nil {
			return "", err
		}
		if !ok {
			return d, nil
		}
		lk.Unlock()
	}
	return "", nil
}
