package platform

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/state"
)

// MachineAppDirName is the fixed subdirectory inside a per-machine install root
// (e.g. %ProgramFiles%\Zan\Application) containing chrome.exe and zan-version.json.
const (
	MachineAppDirName        = "Application"
	MachineOldDirName        = "Application.old"
	MachineStagingDirName    = "Application.staging"
	MachineLayoutMarkerLine  = "layout=machine-application-v1"
	MachineStagingMarkerFile = ".zan-staging"
)

// ErrMachineInstallUpdate is returned by CheckInstallWritable when running from
// a per-machine Program Files installation where unprivileged background updates
// must not write to the install root.
var ErrMachineInstallUpdate = errors.New("a newer version of Zan is available; download and run the official Zan Setup installer to upgrade")

// IsTempMachineAppDir reports whether dir is one of the temporary swap
// subdirectories (Application.old or Application.staging) that must never be
// launched as a browser or treated as a portable installation.
func IsTempMachineAppDir(dir string) bool {
	if dir == "" {
		return false
	}
	base := filepath.Base(filepath.Clean(dir))
	return strings.EqualFold(base, MachineOldDirName) || strings.EqualFold(base, MachineStagingDirName)
}

func hasMachineMarkerFile(path string) bool {
	f, err := os.Open(path)
	if err != nil {
		return false
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		if strings.TrimSpace(sc.Text()) == MachineLayoutMarkerLine {
			return true
		}
	}
	return false
}

// MachineAppLayoutRoot reports whether dir belongs to a fixed-path machine
// installation. It accepts either `<root>` (from ZanLauncher.exe) or
// `<root>\Application` (from chrome.exe / zan-updater.exe), and recognizes
// protected machine markers (`.zan-installed` / `.zan-staging` with
// `layout=machine-application-v1`) as well as `<root>\Application\zan-version.json`.
// Both zan-launcher and zan-updater use this single check.
func MachineAppLayoutRoot(dir string) (string, bool) {
	if dir == "" {
		return "", false
	}
	clean := filepath.Clean(dir)
	root := clean
	if strings.EqualFold(filepath.Base(clean), MachineAppDirName) || IsTempMachineAppDir(clean) {
		root = filepath.Dir(clean)
	}
	if hasMachineMarkerFile(filepath.Join(root, installer.MarkerFile)) ||
		hasMachineMarkerFile(filepath.Join(root, MachineStagingMarkerFile)) {
		return root, true
	}
	info, err := os.Stat(filepath.Join(root, MachineAppDirName, "zan-version.json"))
	if err != nil || info.IsDir() {
		return "", false
	}
	return root, true
}

// ReadBundleVersionFile decodes a zan-version.json file, tolerating a leading
// UTF-8 BOM, and verifies that it carries a non-empty version string. Unlike
// ReadBundleVersion (used by Windows machine-install / SFX paths), it does not
// impose the 32-byte ZANSFX02 trailer ceiling so longer preview versions on
// macOS and user-mode installs are accepted.
func ReadBundleVersionFile(path string) (state.BundleVersion, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return state.BundleVersion{}, err
	}
	var bv state.BundleVersion
	if err := json.Unmarshal(bytes.TrimPrefix(raw, []byte("\xef\xbb\xbf")), &bv); err != nil {
		return state.BundleVersion{}, err
	}
	if strings.TrimSpace(bv.Version) == "" {
		return state.BundleVersion{}, fmt.Errorf("empty version in %s", path)
	}
	return bv, nil
}

// ReadBundleVersion reads and validates a Windows machine/SFX zan-version.json
// file, tolerating a leading UTF-8 BOM and enforcing installer.ValidateVersion
// (including the 32-byte ZANSFX02 trailer ceiling) so state inspection,
// validation and Setup agree.
func ReadBundleVersion(path string) (state.BundleVersion, error) {
	bv, err := ReadBundleVersionFile(path)
	if err != nil {
		return state.BundleVersion{}, err
	}
	if err := installer.ValidateVersion(bv.Version); err != nil {
		return state.BundleVersion{}, err
	}
	return bv, nil
}

// ValidateMachineAppDir verifies that `<root>\Application` contains a valid
// `zan-version.json` (with a valid version) and a regular `chrome.exe`.
func ValidateMachineAppDir(root string) (string, error) {
	appDir := filepath.Join(root, MachineAppDirName)
	if _, err := ReadBundleVersion(filepath.Join(appDir, "zan-version.json")); err != nil {
		return "", fmt.Errorf("machine install %s/zan-version.json invalid (re-run Zan Setup): %w", MachineAppDirName, err)
	}
	info, err := os.Stat(filepath.Join(appDir, "chrome.exe"))
	if err != nil || info.IsDir() {
		return "", fmt.Errorf("machine install %s/chrome.exe missing (re-run Zan Setup)", MachineAppDirName)
	}
	return appDir, nil
}
